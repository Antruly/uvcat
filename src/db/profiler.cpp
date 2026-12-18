/**
 * 数据剖析实现 —— 见 include/uvcat/db/profiler.h。
 *
 * 每个 SQL 后端都用同一套聚合 SQL：
 *
 *   基础子查询（可选 sample）： (SELECT * FROM <schema>.<table> [WHERE ...] [LIMIT n]) uv_prof
 *
 *   counts    : SELECT COUNT(*), COUNT(col),
 *                      COUNT(DISTINCT col),
 *                      SUM(CASE WHEN col = '' THEN 1 ELSE 0 END)
 *                 FROM <base>
 *   minmax    : SELECT MIN(col), MAX(col) FROM <base>       （失败则本列退化）
 *   uniques   : SELECT COUNT(*) FROM (SELECT col FROM <base>
 *                                     GROUP BY col HAVING COUNT(*) = 1) uv_u
 *   top       : SELECT col, COUNT(*) c FROM <base>
 *                 WHERE col IS NOT NULL GROUP BY col
 *                 ORDER BY c DESC LIMIT n
 *
 * 方言差异只在「取前 N 行」的写法（LIMIT / TOP / ROWNUM）与派生表别名
 * （Oracle 不允许 AS 关键字）上。标识符一律走 MetadataProvider::quote_ident。
 */
#include "uvcat/db/profiler.h"

#include <algorithm>
#include <cctype>
#include <chrono>

namespace uvcat {

namespace {

std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

bool is_null_cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return true;
  return rs.rows[r][c] == "\\N";
}

uint64_t to_u64(const std::string& s) {
  if (s.empty()) return 0;
  uint64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') break;
    v = v * 10 + static_cast<uint64_t>(c - '0');
  }
  return v;
}

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

/// 把表名（schema.table）包成派生表；别名不带 AS（Oracle 语法）。
std::string base_table(DbKind kind, MetadataProvider& meta,
                       const std::string& schema, const std::string& table,
                       const std::string& where, uint64_t sample_limit) {
  const std::string qtable =
      meta.quote_ident(schema) + "." + meta.quote_ident(table);
  std::string sel = "SELECT * FROM " + qtable;
  if (!where.empty()) sel += " WHERE (" + where + ")";

  if (sample_limit == 0) return "(" + sel + ") uv_prof";

  switch (kind) {
    case DbKind::SQLServer:
      return "(SELECT TOP " + std::to_string(sample_limit) + " * FROM " +
             qtable +
             (where.empty() ? std::string() : " WHERE (" + where + ")") +
             ") uv_prof";
    case DbKind::Oracle:
      return "(SELECT * FROM (SELECT * FROM " + qtable +
             (where.empty() ? std::string() : " WHERE (" + where + ")") +
             ") WHERE ROWNUM <= " + std::to_string(sample_limit) +
             ") uv_prof";
    default:
      // MySQL / MariaDB / PostgreSQL / SQLite：LIMIT 在子查询里合法。
      return "(" + sel + " LIMIT " + std::to_string(sample_limit) + ") uv_prof";
  }
}

/// 给 `SELECT col, COUNT(*) AS c ...` 加 top-N 限制。
std::string apply_top(DbKind kind, const std::string& select_sql, size_t n) {
  switch (kind) {
    case DbKind::SQLServer:
      // SQL Server 的 TOP 必须紧跟 SELECT：把 "SELECT " 换成 "SELECT TOP n "
      if (select_sql.rfind("SELECT ", 0) == 0) {
        return "SELECT TOP " + std::to_string(n) + " " +
               select_sql.substr(7);
      }
      return select_sql;
    case DbKind::Oracle:
      return "SELECT * FROM (" + select_sql + ") WHERE ROWNUM <= " +
             std::to_string(n);
    default:
      return select_sql + " LIMIT " + std::to_string(n);
  }
}

/// 单个 min/max/top 值的最大长度（字节）。超大 BLOB/TEXT 值会把响应撑到
/// 几十 MB（实测 LONGBLOB 列 33 MB / 5 s），截断后前端也不会被大 JSON 卡住。
const size_t kMaxProfileValueBytes = 256;

std::string clamp_value(const std::string& s) {
  if (s.size() <= kMaxProfileValueBytes) return s;
  size_t n = 0;
  while (n < s.size() && n < kMaxProfileValueBytes) {
    const unsigned char c = static_cast<unsigned char>(s[n]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (n + len > kMaxProfileValueBytes) break;
    n += len;
  }
  if (n == 0) n = 1;
  std::string out = s.substr(0, n);
  out += "…";
  return out;
}

}  // namespace

bool profile_is_text_type(const std::string& data_type) {
  const std::string t = lower_ascii(data_type);
  if (t.empty()) return false;
  // char / varchar / text / clob / nvarchar / nchar / character …；不算 binary。
  return t.find("char") != std::string::npos ||
         t.find("text") != std::string::npos ||
         t.find("clob") != std::string::npos ||
         t.find("string") != std::string::npos;
}

bool profile_is_binary_type(const std::string& data_type) {
  const std::string t = lower_ascii(data_type);
  if (t.empty()) return false;
  return t.find("blob") != std::string::npos ||
         t.find("binary") != std::string::npos ||
         t.find("bytea") != std::string::npos ||
         t.find("image") != std::string::npos ||
         t.find("raw") != std::string::npos ||
         t.find("geometry") != std::string::npos;
}

bool backend_supports_profile(DbKind kind) {
  switch (kind) {
    case DbKind::MySQL:
    case DbKind::MariaDB:
    case DbKind::PostgreSQL:
    case DbKind::SQLite:
    case DbKind::SQLServer:
    case DbKind::Oracle:
      return true;
    default:
      return false;
  }
}

ProfileResult profile_table(DbKind kind, DbSession& sess,
                            MetadataProvider& meta, const std::string& schema,
                            const std::string& table,
                            const ProfileOptions& opt) {
  const auto t0 = std::chrono::steady_clock::now();
  ProfileResult out;
  out.schema = schema;
  out.table = table;
  const auto elapsed = [&t0]() -> uint64_t {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
  };
  const auto failed = [&](const std::string& code, const std::string& msg) {
    out.ok = false;
    out.code = code;
    out.error = msg;
    out.elapsed_ms = elapsed();
    return out;
  };

  if (!backend_supports_profile(kind)) {
    return failed("unsupported",
                  "该后端没有可供剖析的关系表（不是 SQL 服务器）");
  }

  std::vector<ColumnInfo> table_cols;
  std::string merr;
  if (!meta.list_columns(schema, table, &table_cols, &merr)) {
    return failed("failed", "读取表结构失败：" + merr);
  }
  if (table_cols.empty()) {
    return failed("failed", "表不存在或没有列：" + schema + "." + table);
  }
  std::stable_sort(table_cols.begin(), table_cols.end(),
                   [](const ColumnInfo& a, const ColumnInfo& b) {
                     return a.ordinal < b.ordinal;
                   });

  // 选择要剖析的列；指定的列必须存在（不静默忽略）。
  std::vector<ColumnInfo> chosen;
  if (opt.columns.empty()) {
    chosen = table_cols;
  } else {
    for (const auto& want : opt.columns) {
      const ColumnInfo* hit = nullptr;
      for (const auto& c : table_cols) {
        if (c.name == want || lower_ascii(c.name) == lower_ascii(want)) {
          hit = &c;
          break;
        }
      }
      if (!hit) return failed("failed", "列不存在：" + want);
      chosen.push_back(*hit);
    }
  }

  const std::string base = base_table(kind, meta, schema, table, opt.where,
                                      opt.sample_limit);

  // 总行数（范围内的）。
  ResultSet total_rs = sess.query("SELECT COUNT(*) FROM " + base);
  if (!total_rs.ok) {
    return failed("failed", total_rs.error.empty()
                                ? "统计总行数失败"
                                : ("统计总行数失败：" + total_rs.error));
  }
  out.rows = to_u64(cell(total_rs, 0, 0));

  const size_t top_n = opt.top_n > 100 ? 100 : opt.top_n;
  for (const auto& col : chosen) {
    ColumnProfile cp;
    cp.name = col.name;
    cp.data_type = col.data_type;
    cp.is_text = profile_is_text_type(col.data_type);
    const std::string qcol = meta.quote_ident(col.name);
    const bool binary = profile_is_binary_type(col.data_type);

    // ---- 计数：非空 / 去重 / 空串（文本列）----
    {
      std::string sql = "SELECT COUNT(" + qcol + "), COUNT(DISTINCT " + qcol + ")";
      if (cp.is_text) {
        sql += ", SUM(CASE WHEN " + qcol + " = '' THEN 1 ELSE 0 END)";
      }
      sql += " FROM " + base;
      ResultSet rs = sess.query(sql);
      if (!rs.ok) {
        cp.error = rs.error.empty() ? "计数查询失败" : rs.error;
        out.columns.push_back(std::move(cp));
        continue;
      }
      cp.non_null = to_u64(cell(rs, 0, 0));
      cp.distinct = to_u64(cell(rs, 0, 1));
      if (cp.is_text) {
        if (!is_null_cell(rs, 0, 2)) cp.empty = to_u64(cell(rs, 0, 2));
      }
      cp.nulls = out.rows >= cp.non_null ? out.rows - cp.non_null : 0;
    }

    // ---- MIN / MAX：类型不可比较（JSON / 二进制 / 数组）时该列退化 ----
    // 二进制/大对象列直接不查：结果无意义，而且驱动会把整块二进制读进内存。
    if (binary) {
      cp.error = "二进制/大对象列不做 MIN/MAX 与 Top 值统计";
    } else {
      ResultSet rs = sess.query("SELECT MIN(" + qcol + "), MAX(" + qcol +
                                ") FROM " + base);
      if (rs.ok) {
        if (!is_null_cell(rs, 0, 0)) {
          cp.has_min = true;
          cp.min_value = clamp_value(cell(rs, 0, 0));
        }
        if (!is_null_cell(rs, 0, 1)) {
          cp.has_max = true;
          cp.max_value = clamp_value(cell(rs, 0, 1));
        }
      } else {
        // 不覆盖外面已有的判断：只有该列确实不支持 MIN/MAX 才会走到这里。
        cp.error = rs.error.empty() ? "MIN/MAX 查询失败" : rs.error;
      }
    }

    // ---- 只出现一次的值个数 ----
    {
      // 排除 NULL：NULL 不是「只出现一次的值」，不能算进 unique（MySQL/PG
      // 的 GROUP BY 都会把整列 NULL 聚成一个 count=1 的组）。
      ResultSet rs = sess.query(
          "SELECT COUNT(*) FROM (SELECT " + qcol + " FROM " + base +
          " WHERE " + qcol + " IS NOT NULL GROUP BY " + qcol +
          " HAVING COUNT(*) = 1) uv_u");
      if (rs.ok) {
        cp.unique = to_u64(cell(rs, 0, 0));
      } else if (cp.error.empty()) {
        cp.error = rs.error;
      }
    }

    // ---- Top-N 高频值（排除 NULL）----
    if (top_n > 0 && !binary) {
      std::string inner = "SELECT " + qcol + " AS uv_val, COUNT(*) AS uv_cnt "
                          "FROM " + base + " WHERE " + qcol +
                          " IS NOT NULL GROUP BY " + qcol +
                          " ORDER BY uv_cnt DESC, uv_val ASC";
      ResultSet rs = sess.query(apply_top(kind, inner, top_n));
      if (rs.ok) {
        for (size_t r = 0; r < rs.rows.size(); ++r) {
          ProfileValueCount vc;
          vc.value = clamp_value(cell(rs, r, 0));
          vc.count = to_u64(cell(rs, r, 1));
          cp.top.push_back(std::move(vc));
        }
      } else if (cp.error.empty()) {
        cp.error = rs.error;
      }
    }

    out.columns.push_back(std::move(cp));
  }

  // 单列退化（BLOB/JSON 之类）不算整次失败：ok 仍为 true，错误挂在列上。
  out.ok = true;
  out.elapsed_ms = elapsed();
  return out;
}

}  // namespace uvcat

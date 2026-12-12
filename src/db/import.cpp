#include "uvcat/db/import.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>

namespace uvcat {

namespace {

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

void add_error(ImportReport* r, size_t line, const std::string& reason) {
  if (r->errors.size() < 5) r->errors.push_back(ImportError{line, reason});
}

uint64_t elapsed_ms_since(std::chrono::steady_clock::time_point t0) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0).count());
}

bool exec_sql(DbSession& sess, const std::string& sql, std::string* err) {
  ResultSet rs = sess.query(sql);
  if (!rs.ok) {
    *err = rs.error.empty() ? "执行失败" : rs.error;
    return false;
  }
  return true;
}

bool exec_insert(DbSession& sess, const std::string& sql,
                 const std::vector<std::string>& params, std::string* err) {
  ResultSet rs = params.empty() ? sess.query(sql) : sess.query(sql, params);
  if (!rs.ok) {
    *err = rs.error.empty() ? "执行失败" : rs.error;
    return false;
  }
  return true;
}

/// 事务语义只有能发 `BEGIN` / `COMMIT` 且驱动**不会**在每条语句后自动提交
/// 的后端才成立。按 `DbSession::backend()` 白名单：MySQL / MariaDB /
/// PostgreSQL / SQLite。ODBC（Oracle / SQL Server）在驱动默认 autocommit 下
/// 发 `BEGIN` 要么报错、要么等价于空操作；Redis / MongoDB 没有 SQL 事务。
bool tx_supported(const std::string& backend) {
  return backend == "mysql" || backend == "mariadb" ||
         backend == "postgres" || backend == "sqlite";
}

std::vector<ColumnInfo> sorted_columns(const std::vector<ColumnInfo>& cols) {
  std::vector<ColumnInfo> out = cols;
  std::stable_sort(out.begin(), out.end(),
                   [](const ColumnInfo& a, const ColumnInfo& b) {
                     return a.ordinal < b.ordinal;
                   });
  return out;
}

const ColumnInfo* find_column(const std::vector<ColumnInfo>& cols,
                              const std::string& name) {
  for (const auto& c : cols) {
    if (c.name == name) return &c;
  }
  const std::string want = lower_ascii(name);
  for (const auto& c : cols) {
    if (lower_ascii(c.name) == want) return &c;
  }
  return nullptr;
}

}  // namespace

bool parse_csv_records(const std::string& text, std::vector<CsvRecord>* out,
                       std::string* err) {
  out->clear();
  size_t i = 0;
  const size_t n = text.size();
  // UTF-8 BOM：Excel 保存的 CSV 常见，不应出现在第一个列名里。
  if (n >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    i = 3;
  }
  size_t line = 1;

  while (i < n) {
    CsvRecord rec;
    rec.line = line;
    std::string field;
    bool quoted = false;
    bool in_quotes = false;
    bool done = false;
    bool consumed = false;

    auto finish_field = [&]() {
      rec.fields.push_back(CsvField{field, quoted});
      field.clear();
      quoted = false;
    };

    while (i < n && !done) {
      const char c = text[i];
      if (in_quotes) {
        if (c == '"') {
          if (i + 1 < n && text[i + 1] == '"') {  // "" 转义
            field.push_back('"');
            i += 2;
            consumed = true;
            continue;
          }
          in_quotes = false;
          ++i;
          consumed = true;
          continue;
        }
        if (c == '\n') ++line;  // 引号内的换行属于字段值，但行号要继续走
        field.push_back(c);
        ++i;
        consumed = true;
        continue;
      }

      if (c == '"') {
        if (field.empty() && !quoted) {
          quoted = true;
          in_quotes = true;
          ++i;
          consumed = true;
          continue;
        }
        // 非规范形态（如 `a"b`）：按字面量处理，不拒绝整个文件。
        field.push_back(c);
        ++i;
        consumed = true;
        continue;
      }
      if (c == ',') {
        finish_field();
        ++i;
        consumed = true;
        continue;
      }
      if (c == '\r' || c == '\n') {
        ++i;
        if (c == '\r' && i < n && text[i] == '\n') ++i;
        ++line;
        finish_field();
        done = true;
        consumed = true;
        break;
      }
      field.push_back(c);
      ++i;
      consumed = true;
    }

    if (in_quotes) {
      if (err) {
        *err = "第 " + std::to_string(rec.line) + " 行起的双引号未闭合";
      }
      return false;
    }
    if (!done && consumed) finish_field();  // 文件末尾没有换行
    // 完全空白的行（仅一个未加引号的空字段）丢弃；`,,` 这类多列记录保留。
    const bool blank = rec.fields.size() == 1 && rec.fields[0].value.empty() &&
                       !rec.fields[0].quoted;
    if (!blank && !rec.fields.empty()) out->push_back(std::move(rec));
    if (!consumed) break;  // 理论上到不了，防御死循环
  }
  return true;
}

bool split_sql_statements(const std::string& script,
                          std::vector<SqlStatement>* out,
                          std::string* err) {
  (void)err;
  out->clear();
  const size_t n = script.size();
  size_t i = 0;
  size_t line = 1;
  size_t stmt_line = 0;
  bool started = false;
  std::string cur;

  auto flush = [&]() {
    size_t b = 0;
    while (b < cur.size() && std::isspace(static_cast<unsigned char>(cur[b]))) ++b;
    size_t e = cur.size();
    while (e > b && std::isspace(static_cast<unsigned char>(cur[e - 1]))) --e;
    if (e > b) {
      out->push_back(SqlStatement{stmt_line, cur.substr(b, e - b)});
    }
    cur.clear();
    started = false;
    stmt_line = 0;
  };

  auto mark_start = [&](size_t at_line) {
    if (!started) {
      started = true;
      stmt_line = at_line;
    }
  };

  while (i < n) {
    const char c = script[i];

    // -- 行注释：SQL 标准要求 `--` 后跟空白；这样 `5--3` 不会被误吞。
    if (c == '-' && i + 1 < n && script[i + 1] == '-') {
      if (i + 2 >= n || std::isspace(static_cast<unsigned char>(script[i + 2]))) {
        i += 2;
        while (i < n && script[i] != '\n') ++i;
        continue;
      }
    }
    // # 行注释：只在行首（忽略前导空白）识别，避免吞掉 PostgreSQL 的 `#` 运算符。
    if (c == '#') {
      size_t j = i;
      while (j > 0 && script[j - 1] != '\n' &&
             std::isspace(static_cast<unsigned char>(script[j - 1]))) {
        --j;
      }
      if (j == 0 || script[j - 1] == '\n') {
        while (i < n && script[i] != '\n') ++i;
        continue;
      }
    }
    // /* */ 块注释（含 MySQL 的 /*! */ —— 一并当注释跳过）
    if (c == '/' && i + 1 < n && script[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(script[i] == '*' && script[i + 1] == '/')) {
        if (script[i] == '\n') ++line;
        ++i;
      }
      if (i + 1 < n) i += 2;
      else i = n;
      continue;
    }

    if (c == '\'' || c == '"' || c == '`') {
      const char q = c;
      mark_start(line);
      cur.push_back(c);
      ++i;
      while (i < n) {
        const char d = script[i];
        if (d == '\n') ++line;
        cur.push_back(d);
        ++i;
        if (q == '\'' && d == '\\' && i < n) {
          // MySQL 风格的 `\'`；PostgreSQL 脚本里极少以反斜杠收尾。
          if (script[i] == '\n') ++line;
          cur.push_back(script[i]);
          ++i;
          continue;
        }
        if (d == q) {
          if (i < n && script[i] == q) {  // '' / "" / `` 转义
            cur.push_back(script[i]);
            ++i;
            continue;
          }
          break;
        }
      }
      continue;
    }
    if (c == '[') {  // SQL Server 标识符
      mark_start(line);
      cur.push_back(c);
      ++i;
      while (i < n) {
        const char d = script[i];
        if (d == '\n') ++line;
        cur.push_back(d);
        ++i;
        if (d == ']') {
          if (i < n && script[i] == ']') {
            cur.push_back(script[i]);
            ++i;
            continue;
          }
          break;
        }
      }
      continue;
    }

    if (c == ';') {
      ++i;
      if (started) flush();
      continue;
    }
    if (!started && !std::isspace(static_cast<unsigned char>(c))) mark_start(line);
    if (c == '\n') ++line;
    cur.push_back(c);
    ++i;
  }
  flush();
  return true;
}

ImportReport ImportService::import_csv(const std::string& schema,
                                       const std::string& table,
                                       const std::string& csv,
                                       const ImportOptions& opt) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;

  std::vector<CsvRecord> records;
  std::string perr;
  if (!parse_csv_records(csv, &records, &perr)) {
    rep.error = perr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  size_t data_start = 0;
  if (opt.has_header) {
    if (records.empty()) {
      rep.error = "CSV 为空（缺少表头）";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
    data_start = 1;
  }
  const size_t data_count = records.size() - data_start;
  if (opt.max_rows > 0 && data_count > opt.max_rows) {
    rep.error = "本次导入 " + std::to_string(data_count) +
                " 行，超过 max_rows=" + std::to_string(opt.max_rows) +
                "；请分片导入（每次不超过 max_rows 行）";
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  std::vector<ColumnInfo> table_cols;
  std::string merr;
  if (!meta_.list_columns(schema, table, &table_cols, &merr)) {
    rep.error = "读取表结构失败：" + merr;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  if (table_cols.empty()) {
    rep.error = "表不存在或没有列：" + schema + "." + table;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  std::vector<std::string> columns;
  if (opt.has_header) {
    const CsvRecord& header = records[0];
    columns.reserve(header.fields.size());
    for (const auto& f : header.fields) {
      if (f.value.empty()) {
        rep.error = "CSV 表头有空列名";
        rep.elapsed_ms = elapsed_ms_since(t0);
        return rep;
      }
      const ColumnInfo* hit = find_column(table_cols, f.value);
      if (!hit) {
        rep.error = "CSV 表头列不存在：" + f.value;
        rep.elapsed_ms = elapsed_ms_since(t0);
        return rep;
      }
      columns.push_back(hit->name);
    }
    if (columns.empty()) {
      rep.error = "CSV 表头没有列";
      rep.elapsed_ms = elapsed_ms_since(t0);
      return rep;
    }
  } else {
    const auto ordered = sorted_columns(table_cols);
    columns.reserve(ordered.size());
    for (const auto& c : ordered) columns.push_back(c.name);
  }

  std::ostringstream head;
  head << "INSERT INTO " << meta_.quote_ident(schema) << "."
       << meta_.quote_ident(table) << " (";
  for (size_t i = 0; i < columns.size(); ++i) {
    if (i) head << ", ";
    head << meta_.quote_ident(columns[i]);
  }
  head << ") VALUES (";
  const std::string head_sql = head.str();

  struct Plan {
    Plan(size_t line_, std::string sql_, std::vector<std::string> params_)
        : line(line_), sql(std::move(sql_)), params(std::move(params_)) {}
    size_t line;
    std::string sql;
    std::vector<std::string> params;
  };
  std::vector<Plan> plans;
  plans.reserve(data_count);

  for (size_t k = data_start; k < records.size(); ++k) {
    const CsvRecord& rec = records[k];
    if (rec.fields.size() != columns.size()) {
      ++rep.skipped;
      add_error(&rep, rec.line,
                "列数不匹配：期望 " + std::to_string(columns.size()) +
                    " 列，实际 " + std::to_string(rec.fields.size()) + " 列");
      continue;
    }
    std::ostringstream sql;
    sql << head_sql;
    std::vector<std::string> params;
    for (size_t i = 0; i < rec.fields.size(); ++i) {
      if (i) sql << ", ";
      const CsvField& f = rec.fields[i];
      const bool is_null = !f.quoted && f.value.empty() && !opt.null_as_empty;
      if (is_null) {
        sql << "NULL";
      } else {
        sql << meta_.placeholder(params.size() + 1);
        params.push_back(f.value);
      }
    }
    sql << ")";
    plans.push_back(Plan{rec.line, sql.str(), std::move(params)});
  }

  if (opt.dry_run) {
    rep.rows = plans.size();
    rep.ok = true;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  const bool use_tx = tx_supported(sess_.backend());
  size_t batch = opt.commit_batch ? opt.commit_batch : plans.size();
  if (batch == 0) batch = 1;

  for (size_t start = 0; start < plans.size(); start += batch) {
    const size_t end = std::min(start + batch, plans.size());
    std::string err;

    if (use_tx) {
      if (!exec_sql(sess_, "BEGIN", &err)) {
        // 开不了事务（比如会话已经在 autocommit 或驱动不接受 BEGIN）：
        // 退化成逐条执行，不让整次导入失败。
        for (size_t k = start; k < end; ++k) {
          if (exec_insert(sess_, plans[k].sql, plans[k].params, &err)) {
            ++rep.rows;
          } else {
            ++rep.skipped;
            add_error(&rep, plans[k].line, "写入失败：" + err);
          }
        }
        continue;
      }

      bool all_ok = true;
      for (size_t k = start; k < end; ++k) {
        if (!exec_insert(sess_, plans[k].sql, plans[k].params, &err)) {
          all_ok = false;
          break;
        }
      }
      if (all_ok) {
        if (!exec_sql(sess_, "COMMIT", &err)) {
          rep.error = "提交失败：" + err;
          rep.elapsed_ms = elapsed_ms_since(t0);
          return rep;
        }
        rep.rows += end - start;
        continue;
      }

      // 批内有失败：回滚后逐条重放本批，把坏行与好行隔离开。
      exec_sql(sess_, "ROLLBACK", &err);
      for (size_t k = start; k < end; ++k) {
        exec_sql(sess_, "BEGIN", &err);
        if (exec_insert(sess_, plans[k].sql, plans[k].params, &err)) {
          if (!exec_sql(sess_, "COMMIT", &err)) {
            rep.error = "提交失败：" + err;
            rep.elapsed_ms = elapsed_ms_since(t0);
            return rep;
          }
          ++rep.rows;
        } else {
          exec_sql(sess_, "ROLLBACK", &err);
          ++rep.skipped;
          add_error(&rep, plans[k].line, "写入失败：" + err);
        }
      }
    } else {
      for (size_t k = start; k < end; ++k) {
        if (exec_insert(sess_, plans[k].sql, plans[k].params, &err)) {
          ++rep.rows;
        } else {
          ++rep.skipped;
          add_error(&rep, plans[k].line, "写入失败：" + err);
        }
      }
    }
  }

  rep.ok = true;
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

ImportReport ImportService::import_sql(const std::string& sql,
                                       const ImportOptions& opt) {
  const auto t0 = std::chrono::steady_clock::now();
  ImportReport rep;

  std::vector<SqlStatement> stmts;
  std::string err;
  if (!split_sql_statements(sql, &stmts, &err)) {
    rep.error = err.empty() ? "SQL 脚本解析失败" : err;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }
  rep.statements = stmts.size();

  if (opt.max_rows > 0 && stmts.size() > opt.max_rows) {
    rep.error = "本次脚本共 " + std::to_string(stmts.size()) +
                " 条语句，超过 max_rows=" + std::to_string(opt.max_rows) +
                "；请分片导入";
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  if (opt.dry_run) {
    rep.executed = stmts.size();
    rep.rows = rep.executed;
    rep.ok = true;
    rep.elapsed_ms = elapsed_ms_since(t0);
    return rep;
  }

  for (const auto& st : stmts) {
    ResultSet rs = sess_.query(st.sql);
    if (rs.ok) {
      ++rep.executed;
      if (opt.on_statement) {
        opt.on_statement(StatementOutcome{st.sql, rs.elapsed_ms, true, "", 0});
      }
      continue;
    }
    ++rep.failed;
    const std::string reason = rs.error.empty() ? "执行失败" : rs.error;
    if (rep.first_error.empty()) rep.first_error = reason;
    add_error(&rep, st.line, reason);
    if (opt.on_statement) {
      opt.on_statement(
          StatementOutcome{st.sql, rs.elapsed_ms, false, reason,
                           static_cast<uint64_t>(rs.affected_rows)});
    }
    if (opt.stop_on_error) break;
  }

  rep.rows = rep.executed;
  rep.ok = rep.failed == 0;
  rep.elapsed_ms = elapsed_ms_since(t0);
  return rep;
}

}  // namespace uvcat

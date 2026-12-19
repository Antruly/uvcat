#include "uvcat/db/alter.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>

namespace uvcat {

namespace {

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string trim_ws(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

bool ieq(const std::string& a, const std::string& b) {
  return a.size() == b.size() && upper(a) == upper(b);
}

const std::string& cell(const ResultSet& rs, size_t r, size_t c) {
  static const std::string empty;
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return empty;
  return rs.rows[r][c];
}

/// 结果集用 "\N" 表示 NULL（见 ResultSet 约定）。DDL 拼接里 NULL 必须当
/// 「没有」处理，不能把这两个字符写进 SQL。
bool is_null_cell(const std::string& v) { return v == "\\N"; }

/// 按名字查列：先精确，再大小写不敏感（Oracle 未加引号的列是大写）。
const ColumnInfo* find_col(const std::vector<ColumnInfo>& cols,
                           const std::string& name) {
  for (const auto& c : cols) if (c.name == name) return &c;
  for (const auto& c : cols) if (ieq(c.name, name)) return &c;
  return nullptr;
}

/// 索引按名字聚合成「索引 -> 列（按 seq 排序）」。
struct IndexGroup {
  std::string name;
  bool unique = false;
  std::vector<std::string> columns;
};

std::vector<IndexGroup> group_indexes(const std::vector<IndexInfo>& in) {
  std::vector<IndexGroup> out;
  for (const auto& ix : in) {
    IndexGroup* g = nullptr;
    for (auto& x : out) if (x.name == ix.name) { g = &x; break; }
    if (!g) {
      out.push_back(IndexGroup());
      g = &out.back();
      g->name = ix.name;
      g->unique = ix.unique;
    }
    if (!ix.column.empty()) g->columns.push_back(ix.column);
  }
  // metadata 已按 seq 排序；保留顺序即可（MySQL/PG/SQLite 都按 seq 返回）
  return out;
}

std::string join_cols(const std::vector<std::string>& cols,
                      MetadataProvider& meta) {
  std::ostringstream o;
  for (size_t i = 0; i < cols.size(); ++i) {
    if (i) o << ", ";
    o << meta.quote_ident(cols[i]);
  }
  return o.str();
}

/// SQLite 版本比较。返回 true 表示 >= 3.35（支持 DROP COLUMN）。
bool sqlite_drop_column_supported(const std::string& version) {
  int major = 0, minor = 0, patch = 0;
  char tail = 0;
  if (std::sscanf(version.c_str(), "%d.%d.%d%c", &major, &minor, &patch, &tail) < 2)
    return false;
  if (major != 3) return major > 3;
  if (minor != 35) return minor > 35;
  return true;
}

bool is_integer_type(const std::string& type) {
  return upper(type) == "INTEGER";
}

/// SQLite 的约束自动索引（`sqlite_autoindex_*`，由 UNIQUE / PRIMARY KEY 隐式
/// 创建）不能通过 DROP INDEX 删除。名字前缀由 SQLite 保留，也可用
/// `PRAGMA index_list` 的 origin（'pk' / 'u'）判定；这里用后者，避免只认名字。
bool sqlite_is_constraint_index(DbSession& sess, MetadataProvider& meta,
                                const std::string& schema,
                                const std::string& table,
                                const std::string& index) {
  ResultSet rs = sess.query("PRAGMA " + meta.quote_ident(schema) +
                            ".index_list(" + meta.quote_literal(table) + ")");
  if (!rs.ok) return false;
  for (size_t i = 0; i < rs.rows.size(); ++i) {
    if (cell(rs, i, 1) != index) continue;
    const std::string origin = cell(rs, i, 3);
    return origin == "pk" || origin == "u";
  }
  return false;
}

/// 期望 `NEWTYPE(N)` / `NEWTYPE(N,M)`，返回 N 与 M（缺省 -1）。
bool type_with_args(const std::string& type, std::string* base, long* a,
                    long* b) {
  std::string t = type;
  while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back())))
    t.pop_back();
  size_t open = t.find('(');
  if (open == std::string::npos || t.back() != ')') return false;
  *base = upper(t.substr(0, open));
  while (!base->empty() && std::isspace(static_cast<unsigned char>(base->back())))
    base->pop_back();
  const std::string args = t.substr(open + 1, t.size() - open - 2);
  size_t comma = args.find(',');
  try {
    *a = std::stol(args.substr(0, comma));
    *b = comma == std::string::npos ? -1 : std::stol(args.substr(comma + 1));
  } catch (...) {
    return false;
  }
  return true;
}

/// 只放宽长度/精度（PG 可隐式转换）：varchar(50)->varchar(200)、
/// numeric(8,2)->numeric(10,2)。
bool pg_widening_only(const std::string& old_type, const std::string& new_type) {
  if (new_type.empty()) return true;
  std::string ob, nb;
  long oa = -1, ob2 = -1, na = -1, nb2 = -1;
  const bool par_old = type_with_args(old_type, &ob, &oa, &ob2);
  const bool par_new = type_with_args(new_type, &nb, &na, &nb2);
  if (!par_old || !par_new) return false;
  if (ob != nb) return false;
  if (oa > na) return false;             // 长度/精度变窄
  if (ob2 >= 0 && nb2 >= 0 && ob2 != nb2) return false;  // 小数位变了
  return true;
}

std::string qualified(MetadataProvider& meta, const std::string& schema,
                      const std::string& name) {
  return meta.table_ref(schema, name);
}

}  // namespace

bool alter_dialect_from_backend(const std::string& backend, AlterDialect* out) {
  if (backend == "mysql" || backend == "mariadb")
    *out = AlterDialect::MySQL;
  else if (backend == "postgres")
    *out = AlterDialect::PostgreSQL;
  else if (backend == "sqlserver")
    *out = AlterDialect::SQLServer;
  else if (backend == "oracle")
    *out = AlterDialect::Oracle;
  else if (backend == "sqlite")
    *out = AlterDialect::SQLite;
  else
    return false;
  return true;
}

const char* alter_dialect_name(AlterDialect d) {
  switch (d) {
    case AlterDialect::MySQL:      return "MySQL";
    case AlterDialect::PostgreSQL: return "PostgreSQL";
    case AlterDialect::SQLServer:  return "SQL Server";
    case AlterDialect::Oracle:     return "Oracle";
    case AlterDialect::SQLite:     return "SQLite";
  }
  return "未知";
}

// ---------------------------------------------------------------------------
// 构建
// ---------------------------------------------------------------------------

AlterResult TableAlterer::build(const std::string& schema,
                                const std::string& table,
                                const AlterPlan& plan) {
  AlterResult r;
  r.backend = sess_.backend();
  r.dialect_name = alter_dialect_name(dialect_);
  r.ddl_implicit_commit =
      (dialect_ == AlterDialect::MySQL || dialect_ == AlterDialect::Oracle);

  auto invalid = [&r](const std::string& msg) {
    r.ok = false;
    r.unsupported = false;
    r.code = "invalid_plan";
    r.error = msg;
    return r;
  };
  auto unsupported = [&r](const std::string& msg) {
    r.ok = false;
    r.unsupported = true;
    r.code = "UNSUPPORTED";
    r.error = msg;
    return r;
  };

  if (table.empty()) return invalid("表名不能为空");
  if (schema.empty()) {
    // SQLite 的 schema 可省略（默认 main）—— 补一个「有效 schema」，
    // 但下面所有元数据查询与 DDL 都要用它，否则会拼出 ALTER TABLE ""."t"
    // 这种注定失败的 SQL。非 SQLite 后端 schema 本来就必须给。
    if (dialect_ != AlterDialect::SQLite)
      return invalid("schema 不能为空");
  }
  // SQLite 的库名从调用方来（main / temp / attach 名）；为空的旧调用照旧按 main。
  const std::string eff_schema =
      (dialect_ == AlterDialect::SQLite && schema.empty()) ? "main" : schema;
  if (plan.empty()) return invalid("plan 为空：没有需要执行的表结构变更");

  // ---- 当前结构 ----
  std::vector<ColumnInfo> cols;
  std::string err;
  if (!meta_.list_columns(eff_schema, table, &cols, &err))
    return invalid("读取列信息失败: " + err);
  if (cols.empty()) return invalid("表不存在或没有列: " + table);

  std::vector<IndexInfo> idx_rows;
  if (!meta_.list_indexes(eff_schema, table, &idx_rows, &err))
    return invalid("读取索引信息失败: " + err);
  const std::vector<IndexGroup> idxs = group_indexes(idx_rows);

  // ---- 校验 & 解析实际列名（Oracle 大小写、用户输入大小写差异） ----
  std::vector<std::string> drop_cols_actual;
  std::set<std::string> drop_set;
  for (const auto& n : plan.drop_columns) {
    const ColumnInfo* c = find_col(cols, n);
    if (!c) return invalid("要删除的列不存在: " + n);
    if (drop_set.count(upper(c->name))) return invalid("重复删除列: " + n);
    drop_set.insert(upper(c->name));
    drop_cols_actual.push_back(c->name);
  }

  struct AddColResolved {
    AlterAddColumn spec;
    std::string name;      ///< 生成 SQL 时用的列名（Oracle 统一大写）
  };
  std::vector<AddColResolved> adds;
  for (const auto& a : plan.add_columns) {
    if (a.name.empty()) return invalid("add_columns 里有空列名");
    if (a.type.empty()) return invalid("新增列 " + a.name + " 缺少类型");
    if (find_col(cols, a.name)) return invalid("列已存在，不能重复添加: " + a.name);
    for (const auto& x : adds)
      if (ieq(x.name, a.name)) return invalid("add_columns 重复: " + a.name);
    if (drop_set.count(upper(a.name)))
      return invalid("同一列不能既添加又删除: " + a.name);
    if (a.auto_increment && a.has_default)
      return invalid("新增列 " + a.name + " 不能同时指定 auto_increment 与 default");
    // Oracle 的元数据里既有列都是大写（未加引号的标识符）；新列若原样用
    // 小写加引号会变成 case-sensitive 的小写列，之后 SELECT AGE 就查不到。
    // 统一转大写，与 Oracle 默认标识符规则保持一致。其它后端保留用户写法。
    std::string actual = a.name;
    if (dialect_ == AlterDialect::Oracle) actual = upper(actual);
    adds.push_back(AddColResolved{a, actual});
  }

  // 同一列既 add 又 modify：先 add 再 modify 会让列定义自相矛盾，而 modify
  // 在元数据里此刻还查不到。这是计划错误，明说，不生成注定失败的 SQL。
  for (const auto& m : plan.modify_columns)
    for (const auto& a : adds)
      if (ieq(m.name, a.name))
        return invalid("同一列不能既添加又修改: " + a.name);

  struct ModColResolved {
    AlterModifyColumn spec;
    const ColumnInfo* current;
    std::string name;
    /// PG 改类型是否需要 USING 显式转换。纯长度/精度放宽（varchar(50) ->
    /// varchar(200)、numeric(8,2) -> numeric(10,2)）可以省略；字符集/类别
    /// 变化必须给 USING，否则 PG 报 "cannot be cast automatically"。
    // C++11：带默认成员初始化的类不是聚合，下面的花括号初始化会编不过，
    // 因此这里不给初始值，构造点显式传入。
    bool needs_using;
  };
  std::vector<ModColResolved> mods;
  for (const auto& m : plan.modify_columns) {
    const ColumnInfo* c = find_col(cols, m.name);
    if (!c) return invalid("要修改的列不存在: " + m.name);
    if (drop_set.count(upper(c->name)))
      return invalid("同一列不能既修改又删除: " + m.name);
    for (const auto& x : mods)
      if (ieq(x.name, c->name)) return invalid("modify_columns 重复: " + m.name);
    if (m.type.empty() && !m.has_nullable && !m.has_default)
      return invalid("修改列 " + m.name + " 没有给出任何变更项");
    mods.push_back(ModColResolved{m, c, c->name,
                                  !pg_widening_only(c->column_type, m.type)});
  }

  // 结果列集合（用于索引列校验）
  std::set<std::string> result_cols;
  for (const auto& c : cols)
    if (!drop_set.count(upper(c.name))) result_cols.insert(upper(c.name));
  for (const auto& a : adds) result_cols.insert(upper(a.name));

  std::vector<std::string> drop_idx_actual;
  std::set<std::string> drop_idx_set;
  for (const auto& n : plan.drop_indexes) {
    const IndexGroup* g = nullptr;
    for (const auto& x : idxs) if (ieq(x.name, n)) { g = &x; break; }
    if (!g) return invalid("要删除的索引不存在: " + n);
    // 各后端的主键索引名不同（PRIMARY / <table>_pkey / PK__... / SYS_C...），
    // 不能只认 "PRIMARY"。主键是表结构，走 DROP CONSTRAINT 风险太大，统一拒绝。
    if (ieq(n, "PRIMARY") || is_primary_index(eff_schema, table, n))
      return invalid("不能通过该接口删除主键索引: " + n);
    if (drop_idx_set.count(upper(n))) return invalid("重复删除索引: " + n);
    drop_idx_set.insert(upper(n));
    drop_idx_actual.push_back(n);
  }

  const std::string tbl = qualified(meta_, eff_schema, table);

  struct AddIdxResolved {
    AlterAddIndex spec;
    std::vector<std::string> columns;
    std::string name;
  };
  std::vector<AddIdxResolved> add_idxs;
  for (const auto& ix : plan.add_indexes) {
    if (ix.name.empty()) return invalid("add_indexes 里有空索引名");
    if (ix.columns.empty()) return invalid("索引 " + ix.name + " 没有列");
    const bool replacing = drop_idx_set.count(upper(ix.name)) != 0;
    if (!replacing) {
      for (const auto& g : idxs)
        if (ieq(g.name, ix.name))
          return invalid("索引已存在: " + ix.name);
    }
    for (const auto& x : add_idxs)
      if (ieq(x.name, ix.name)) return invalid("add_indexes 重复: " + ix.name);
    // 唯一索引会新增约束：若表非空且列上有重复值，先查出来明说，
    // 不把「ADD UNIQUE 失败」这种必然结果留给用户去猜。
    if (ix.unique) {
      std::ostringstream dup_q;
      dup_q << "SELECT COUNT(*) FROM (SELECT ";
      for (size_t i = 0; i < ix.columns.size(); ++i) {
        if (i) dup_q << ", ";
        dup_q << meta_.quote_ident(ix.columns[i]);
      }
      dup_q << " FROM " << tbl << " GROUP BY ";
      for (size_t i = 0; i < ix.columns.size(); ++i) {
        if (i) dup_q << ", ";
        dup_q << meta_.quote_ident(ix.columns[i]);
      }
      dup_q << " HAVING COUNT(*) > 1)"
            << (dialect_ == AlterDialect::Oracle ? " uvcat_dup_probe"
                                                 : " AS uvcat_dup_probe");
      ResultSet dq = sess_.query(dup_q.str());
      if (!dq.ok) return invalid("检查唯一键重复值失败: " + dq.error);
      uint64_t dups = 0;
      try { dups = std::stoull(cell(dq, 0, 0)); } catch (...) { dups = 0; }
      if (dups > 0)
        return invalid("索引 " + ix.name + " 声明为 UNIQUE，但列上已有 " +
                       std::to_string(dups) + " 组重复值");
    }

    AddIdxResolved res;
    res.spec = ix;
    res.name = ix.name;
    for (const auto& col : ix.columns) {
      if (!result_cols.count(upper(col)))
        return invalid("索引 " + ix.name + " 引用了不存在的列: " + col);
      // 用表里的实际列名（Oracle 可能是大写）
      std::string actual = col;
      for (const auto& c : cols)
        if (ieq(c.name, col) && !drop_set.count(upper(c.name))) { actual = c.name; break; }
      bool resolved_by_add = false;
      for (const auto& a : adds)
        if (ieq(a.name, col)) { actual = a.name; resolved_by_add = true; break; }
      (void)resolved_by_add;
      res.columns.push_back(actual);
    }
    add_idxs.push_back(res);
  }

  // ---- 外键 / 约束（primary_key / unique / check） ----
  const bool has_constraint_ops =
      !plan.add_foreign_keys.empty() || !plan.drop_foreign_keys.empty() ||
      !plan.add_constraints.empty() || !plan.drop_constraints.empty();
  const bool has_comment_ops =
      plan.has_table_comment || !plan.column_comments.empty();
  if (has_comment_ops && dialect_ == AlterDialect::SQLite) {
    return unsupported("SQLite 不支持表/列注释");
  }
  std::vector<std::pair<const ColumnInfo*, std::string>> col_comments;
  if (has_comment_ops) {
    std::set<std::string> seen_comment_cols;
    for (const auto& cc : plan.column_comments) {
      if (cc.name.empty()) return invalid("column_comments 里有空列名");
      const ColumnInfo* c = find_col(cols, cc.name);
      if (!c) return invalid("要修改注释的列不存在: " + cc.name);
      if (!seen_comment_cols.insert(upper(c->name)).second)
        return invalid("column_comments 重复: " + cc.name);
      col_comments.push_back(std::make_pair(c, cc.comment));
    }
  }

  if (has_constraint_ops && dialect_ == AlterDialect::SQLite) {
    return unsupported(
        "SQLite 不支持通过 ALTER TABLE 增删外键/唯一/主键/CHECK 约束（需重建表）");
  }
  std::vector<ForeignKeyInfo> existing_fks;
  if (!plan.drop_foreign_keys.empty()) {
    if (!meta_.list_foreign_keys(eff_schema, table, &existing_fks, &err))
      return invalid("读取外键信息失败: " + err);
  }
  // 列名解析（表里实际大小写；允许引用本次 add_columns 新增的列）
  auto resolve_result_col = [&](const std::string& col,
                                std::string* actual) -> bool {
    for (const auto& c : cols) {
      if (ieq(c.name, col) && !drop_set.count(upper(c.name))) {
        *actual = c.name;
        return true;
      }
    }
    for (const auto& a : adds) {
      if (ieq(a.name, col)) {
        *actual = a.name;
        return true;
      }
    }
    return false;
  };
  auto or_upper = [&](const std::string& s) {
    return dialect_ == AlterDialect::Oracle ? upper(s) : s;
  };

  std::vector<std::string> drop_fk_actual;
  std::set<std::string> drop_fk_set;
  for (const auto& n : plan.drop_foreign_keys) {
    if (n.empty()) return invalid("drop_foreign_keys 里有空名称");
    std::string actual;
    for (const auto& fk : existing_fks) {
      if (ieq(fk.name, n)) { actual = fk.name; break; }
    }
    if (actual.empty()) return invalid("要删除的外键不存在: " + n);
    if (drop_fk_set.count(upper(actual))) return invalid("重复删除外键: " + n);
    drop_fk_set.insert(upper(actual));
    drop_fk_actual.push_back(actual);
  }

  struct AddFkResolved {
    std::string name;
    std::vector<std::string> columns;
    std::string ref_schema;
    std::string ref_table;
    std::vector<std::string> ref_columns;
    std::string on_update;
    std::string on_delete;
  };
  std::vector<AddFkResolved> add_fks;
  for (const auto& fk : plan.add_foreign_keys) {
    if (fk.name.empty()) return invalid("add_foreign_keys 里有空名称");
    if (fk.columns.empty()) return invalid("外键 " + fk.name + " 没有本地列");
    if (fk.ref_table.empty())
      return invalid("外键 " + fk.name + " 缺少 ref_table");
    if (fk.ref_columns.empty() ||
        fk.ref_columns.size() != fk.columns.size())
      return invalid("外键 " + fk.name + " 的 ref_columns 数量必须与 columns 一致");
    if (drop_fk_set.count(upper(fk.name)))
      return invalid("同一外键不能既添加又删除: " + fk.name);
    for (const auto& old : existing_fks)
      if (ieq(old.name, fk.name)) return invalid("外键已存在: " + fk.name);
    for (const auto& x : add_fks)
      if (ieq(x.name, fk.name)) return invalid("add_foreign_keys 重复: " + fk.name);
    auto valid_action = [](const std::string& a) {
      return a.empty() || a == "NO ACTION" || a == "RESTRICT" ||
             a == "CASCADE" || a == "SET NULL" || a == "SET DEFAULT";
    };
    const std::string on_u = upper(trim_ws(fk.on_update));
    const std::string on_d = upper(trim_ws(fk.on_delete));
    if (!valid_action(on_u))
      return invalid("外键 " + fk.name + " 的 on_update 非法: " + fk.on_update);
    if (!valid_action(on_d))
      return invalid("外键 " + fk.name + " 的 on_delete 非法: " + fk.on_delete);
    AddFkResolved res;
    res.name = or_upper(fk.name);
    res.ref_schema = or_upper(fk.ref_schema.empty() ? eff_schema : fk.ref_schema);
    res.ref_table = or_upper(fk.ref_table);
    res.on_update = on_u;
    res.on_delete = on_d;
    for (const auto& col : fk.columns) {
      std::string actual;
      if (!resolve_result_col(col, &actual))
        return invalid("外键 " + fk.name + " 引用了不存在的列: " + col);
      res.columns.push_back(actual);
    }
    for (const auto& col : fk.ref_columns)
      res.ref_columns.push_back(or_upper(col));
    add_fks.push_back(std::move(res));
  }

  struct AddConResolved {
    AlterAddConstraint spec;
    std::string kind;
    std::string name;
    std::vector<std::string> columns;
  };
  std::vector<AddConResolved> add_cons;
  bool has_pk = false;
  for (const auto& c : cols)
    if (!drop_set.count(upper(c.name)) && c.column_key == "PRI") has_pk = true;
  std::set<std::string> known_names;
  for (const auto& fk : existing_fks) known_names.insert(upper(fk.name));
  for (const auto& g : idxs) known_names.insert(upper(g.name));
  for (const auto& c : plan.add_constraints) {
    const std::string kind = lower_ascii(trim_ws(c.kind));
    if (kind != "primary_key" && kind != "unique" && kind != "check")
      return invalid("未知约束类型: " + c.kind + "（支持 primary_key / unique / check）");
    if (c.name.empty()) return invalid("add_constraints 里有空约束名");
    const std::string name = or_upper(c.name);
    if (known_names.count(upper(name)))
      return invalid("约束/索引名已存在: " + c.name);
    for (const auto& x : add_cons)
      if (ieq(x.name, name)) return invalid("add_constraints 重复: " + c.name);
    known_names.insert(upper(name));
    AddConResolved res;
    res.spec = c;
    res.kind = kind;
    res.name = name;
    for (const auto& col : c.columns) {
      std::string actual;
      if (!resolve_result_col(col, &actual))
        return invalid("约束 " + c.name + " 引用了不存在的列: " + col);
      res.columns.push_back(actual);
    }
    if (kind == "primary_key") {
      if (has_pk) return invalid("表已有主键，不能再添加 primary_key 约束");
      if (c.columns.empty()) return invalid("primary_key 需要 columns");
      has_pk = true;
    } else if (kind == "unique") {
      if (c.columns.empty()) return invalid("unique 约束 " + c.name + " 需要 columns");
      // 与唯一索引一致：先查重，避免把注定失败的 ADD UNIQUE 留给数据库。
      std::ostringstream dup_q;
      dup_q << "SELECT COUNT(*) FROM (SELECT ";
      for (size_t i = 0; i < res.columns.size(); ++i) {
        if (i) dup_q << ", ";
        dup_q << meta_.quote_ident(res.columns[i]);
      }
      dup_q << " FROM " << tbl << " GROUP BY ";
      for (size_t i = 0; i < res.columns.size(); ++i) {
        if (i) dup_q << ", ";
        dup_q << meta_.quote_ident(res.columns[i]);
      }
      dup_q << " HAVING COUNT(*) > 1)"
            << (dialect_ == AlterDialect::Oracle ? " uvcat_dup_probe"
                                                 : " AS uvcat_dup_probe");
      ResultSet dq = sess_.query(dup_q.str());
      if (!dq.ok) return invalid("检查唯一约束重复值失败: " + dq.error);
      uint64_t dups = 0;
      try { dups = std::stoull(cell(dq, 0, 0)); } catch (...) { dups = 0; }
      if (dups > 0)
        return invalid("约束 " + c.name + " 声明为 UNIQUE，但列上已有 " +
                       std::to_string(dups) + " 组重复值");
    } else {
      if (trim_ws(c.expression).empty())
        return invalid("check 约束 " + c.name + " 需要非空 expression");
    }
    add_cons.push_back(std::move(res));
  }

  // 删除约束：能在索引/外键元数据里找到的，按后端规则走对应 DROP；
  // 找不到的（如 MySQL CHECK / Oracle 匿名约束）按名称交给数据库。
  struct DropConResolved {
    std::string name;
    bool is_primary = false;
    bool is_index = false;
    bool is_fk = false;
  };
  std::vector<DropConResolved> drop_cons;
  std::set<std::string> drop_con_set;
  for (const auto& n : plan.drop_constraints) {
    if (n.empty()) return invalid("drop_constraints 里有空名称");
    if (drop_con_set.count(upper(n))) return invalid("重复删除约束: " + n);
    drop_con_set.insert(upper(n));
    DropConResolved dc;
    std::string actual;
    bool is_fk = false;
    for (const auto& fk : existing_fks) {
      if (ieq(fk.name, n)) { actual = fk.name; is_fk = true; break; }
    }
    bool is_idx = false;
    if (actual.empty()) {
      for (const auto& g : idxs) {
        if (ieq(g.name, n)) { actual = g.name; is_idx = true; break; }
      }
    }
    if (actual.empty() && (ieq(n, "PRIMARY") ||
                           is_primary_index(eff_schema, table, n))) {
      actual = n;
      is_idx = true;
    }
    if (actual.empty()) actual = or_upper(n);
    dc.name = actual;
    dc.is_fk = is_fk;
    dc.is_index = is_idx;
    dc.is_primary = is_primary_index(eff_schema, table, actual) ||
                    ieq(actual, "PRIMARY");
    drop_cons.push_back(std::move(dc));
  }

  bool row_count_needed = false;
  // 需要行数时再查：非空表加 NOT NULL 列必须有 DEFAULT（PG/MSSQL/Oracle/MySQL），
  // 否则数据库会直接拒绝。空表则四家都允许。这里提前说清楚，不生成注定失败的 SQL。
  for (const auto& a : adds) {
    if (!a.spec.nullable && !a.spec.has_default &&
        (dialect_ == AlterDialect::PostgreSQL ||
         dialect_ == AlterDialect::Oracle ||
         dialect_ == AlterDialect::MySQL ||
         dialect_ == AlterDialect::SQLServer))
      row_count_needed = true;
  }
  uint64_t row_count = 0;
  if (row_count_needed) {
    ResultSet cnt = sess_.query("SELECT COUNT(*) FROM " + tbl);
    if (!cnt.ok) return invalid("统计行数失败: " + cnt.error);
    try { row_count = std::stoull(cell(cnt, 0, 0)); } catch (...) { row_count = 0; }
  }

  // ---- SQLite：需要重建的场景先走重建 ----
  bool sqlite_rebuild = false;
  if (dialect_ == AlterDialect::SQLite) {
    if (!mods.empty()) {
      bool type_change = false;
      for (const auto& m : mods)
        if (!m.spec.type.empty()) type_change = true;
      if (!type_change) {
        // 只改 nullable / default：SQLite 同样没有 ALTER COLUMN 语法。
        // 这里不能悄悄什么都不做去撞下面的「没有产生任何变更」，要明说是
        // SQLite 的限制，并给出 rebuild 这条出口。
        if (!plan.rebuild)
          return unsupported(
              "SQLite 不支持直接修改列的 NULL / DEFAULT 约束（无 ALTER "
              "COLUMN 语法）；在 plan 里设置 \"rebuild\": true 可走临时表重建");
        sqlite_rebuild = true;
      } else if (!plan.rebuild) {
        return unsupported(
            "SQLite 不支持修改列类型（无 ALTER COLUMN TYPE）；"
            "在 plan 里设置 \"rebuild\": true 可走临时表重建");
      } else {
        sqlite_rebuild = true;
      }
    }
    // SQLite 的默认值语义：NOT NULL 新列必须带非 NULL 默认值
    for (const auto& a : adds) {
      if (!a.spec.nullable && !a.spec.has_default)
        return unsupported(
            "SQLite 添加 NOT NULL 列必须同时给出非 NULL 默认值（引擎限制）");
      if (a.spec.auto_increment)
        return unsupported("SQLite 不支持通过 ALTER TABLE 添加自增列");
    }
    // 删列
    std::string version;
    ResultSet vr = sess_.query("SELECT sqlite_version()");
    if (vr.ok) version = cell(vr, 0, 0);
    const bool drop_supported = sqlite_drop_column_supported(version);
    for (const auto& name : drop_cols_actual) {
      const ColumnInfo* c = find_col(cols, name);
      bool pk = c && c->column_key == "PRI";
      bool indexed = false;
      for (const auto& g : idxs)
        for (const auto& col : g.columns)
          if (ieq(col, name)) indexed = true;
      if (pk)
        return unsupported("SQLite 重建/直接删列都不能删除主键列: " + name);
      if (!drop_supported || indexed) {
        if (!plan.rebuild)
          return unsupported(
              std::string("SQLite ") + version + " 不能直接删除列 " + name +
              (drop_supported ? "（该列被索引/约束引用）"
                              : "（DROP COLUMN 需要 SQLite 3.35+）") +
              "；设置 \"rebuild\": true 可重建表");
        sqlite_rebuild = true;
      }
    }
    if (sqlite_rebuild) {
      std::string ddl;
      if (!meta_.show_create_table(eff_schema, table, &ddl, &err))
        return invalid("读取 SQLite 建表语句失败: " + err);
      bool unsup = false;
      std::string berr;
      std::vector<AlterStep> steps;
      std::vector<std::string> warnings;
      if (!build_sqlite_rebuild(eff_schema, table, cols, ddl, plan, &steps, &warnings,
                                &berr, &unsup)) {
        r.error = berr;
        r.unsupported = unsup;
        r.code = unsup ? "UNSUPPORTED" : "invalid_plan";
        r.ok = false;
        return r;
      }
      r.steps = steps;
      r.warnings = warnings;
      r.rebuilt = true;
      r.ok = true;
      return r;
    }
  } else if (dialect_ == AlterDialect::SQLServer) {
    for (const auto& a : adds)
      if (a.spec.auto_increment)
        return unsupported(
            "SQL Server 不支持通过 ALTER TABLE 添加 IDENTITY 列（需重建表）");
  }

  // 非 SQLite 后端的 NOT NULL 列
  for (const auto& a : adds) {
    if (a.spec.nullable || a.spec.has_default) continue;
    if (dialect_ == AlterDialect::SQLServer && row_count > 0)
      return invalid(
          "SQL Server 非空表添加 NOT NULL 列 " + a.name +
          " 必须给出 default（引擎只允许空表直接加 NOT NULL 列）");
    if (dialect_ == AlterDialect::SQLServer) continue;   // 空表：引擎允许
    // 非空表加 NOT NULL 列、没给 DEFAULT：PG / Oracle 直接拒绝；MySQL 在
    // STRICT 模式拒绝、非 STRICT 模式静默填类型默认值 —— 都不该替用户决定。
    if (row_count > 0)
      return invalid(
          "表非空，添加 NOT NULL 列 " + a.name +
          " 必须给出 default（否则 " + r.dialect_name +
          " 会拒绝或静默填入类型默认值）");
  }

  if (dialect_ != AlterDialect::SQLite) {
    for (const auto& m : mods) {
      const bool type_change = !m.spec.type.empty() &&
                               upper(m.spec.type) != upper(m.current->column_type);
      if (type_change && !m.spec.has_nullable && !m.spec.has_default &&
          m.current->is_nullable != "YES") {
        // MySQL 必须完整重写列定义；PG 只改类型会保留原 NOT NULL/default；
        // MSSQL 必须显式写 NULL/NOT NULL；Oracle 只写类型保留原属性。
        if (dialect_ == AlterDialect::MySQL || dialect_ == AlterDialect::SQLServer)
          return invalid(
              "修改列 " + m.current->name +
              " 的类型时，请同时给出 nullable（true/false）；"
              "旧列是 NOT NULL，只给类型会悄悄丢掉可空性约束");
      }
    }
  }

  // ---- 非 SQLite 的常规 ALTER ----
  std::vector<AlterStep> steps;

  // 1) 删索引（先删，避免挡住删列/改列）
  for (const auto& name : drop_idx_actual) {
    std::string sql;
    if (dialect_ == AlterDialect::MySQL) {
      sql = "ALTER TABLE " + tbl + " DROP INDEX " + meta_.quote_ident(name);
    } else if (dialect_ == AlterDialect::SQLite) {
      // sqlite_autoindex_* 是 UNIQUE / PRIMARY KEY 约束的隐式索引，DROP INDEX
      // 会被 SQLite 拒绝（"index associated with UNIQUE or PRIMARY KEY
      // constraint cannot be dropped"）。这是约束删除，不是普通索引删除，
      // 本接口只做表结构 ALTER，明说无法支持。
      if (sqlite_is_constraint_index(sess_, meta_, eff_schema, table, name))
        return unsupported(
            "SQLite 索引 " + name +
            " 由 UNIQUE / PRIMARY KEY 约束隐式创建，不能通过 DROP INDEX 删除"
            "（需重建表并修改约束）");
      sql = "DROP INDEX " + qualified(meta_, eff_schema, name);
    } else {
      // PG / SQL Server / Oracle：索引可能是约束的一部分，先解析约束名
      std::string constraint = resolve_index_constraint(eff_schema, table, name);
      if (dialect_ == AlterDialect::PostgreSQL) {
        if (!constraint.empty())
          sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " +
                meta_.quote_ident(constraint);
        else
          sql = "DROP INDEX " + qualified(meta_, eff_schema, name);
      } else if (dialect_ == AlterDialect::SQLServer) {
        if (!constraint.empty())
          sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " +
                meta_.quote_ident(constraint);
        else
          sql = "DROP INDEX " + meta_.quote_ident(name) + " ON " + tbl;
      } else {  // Oracle
        if (!constraint.empty())
          sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " +
                meta_.quote_ident(constraint);
        else
          sql = "DROP INDEX " + qualified(meta_, eff_schema, name);
      }
    }
    steps.push_back(AlterStep("drop_index", sql));
  }

  // 1b) 删外键 / 约束（先于删列，避免列被约束引用挡住）
  for (const auto& n : drop_fk_actual) {
    std::string qn = meta_.quote_ident(n);
    std::string sql;
    if (dialect_ == AlterDialect::MySQL)
      sql = "ALTER TABLE " + tbl + " DROP FOREIGN KEY " + qn;
    else
      sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " + qn;
    steps.push_back(AlterStep("drop_foreign_key", sql));
  }
  for (const auto& dc : drop_cons) {
    std::string qn = meta_.quote_ident(dc.name);
    std::string sql;
    std::string action = "drop_constraint";
    if (dc.is_fk) {
      action = "drop_foreign_key";
      if (dialect_ == AlterDialect::MySQL)
        sql = "ALTER TABLE " + tbl + " DROP FOREIGN KEY " + qn;
      else
        sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " + qn;
    } else if (dialect_ == AlterDialect::MySQL) {
      if (dc.is_primary || ieq(dc.name, "PRIMARY")) {
        action = "drop_primary_key";
        sql = "ALTER TABLE " + tbl + " DROP PRIMARY KEY";
      } else if (dc.is_index) {
        action = "drop_index";
        sql = "ALTER TABLE " + tbl + " DROP INDEX " + qn;
      } else {
        action = "drop_check";
        sql = "ALTER TABLE " + tbl + " DROP CHECK " + qn;
      }
    } else if (dialect_ == AlterDialect::SQLite) {
      sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " + qn;
    } else {
      sql = "ALTER TABLE " + tbl + " DROP CONSTRAINT " + qn;
    }
    steps.push_back(AlterStep(action, sql));
  }

  // 2) 删列
  //
  // SQL Server 把 DEFAULT 存成独立约束，删列前必须先删约束（否则驱动报
  // "The object 'DF__...' is dependent on column"）。索引同理：SQL Server
  // 不会因为删列自动删索引，这里先按列名找出依赖索引并删掉。
  for (const auto& name : drop_cols_actual) {
    if (dialect_ == AlterDialect::SQLServer) {
      for (const auto& g : idxs) {
        bool uses_col = false;
        for (const auto& c : g.columns) if (ieq(c, name)) uses_col = true;
        if (!uses_col) continue;
        std::string constraint = resolve_index_constraint(eff_schema, table, g.name);
        if (!constraint.empty())
          steps.push_back(AlterStep(
              "drop_index",
              "ALTER TABLE " + tbl + " DROP CONSTRAINT " +
                  meta_.quote_ident(constraint)));
        else
          steps.push_back(AlterStep(
              "drop_index",
              "DROP INDEX " + meta_.quote_ident(g.name) + " ON " + tbl));
      }
      const std::string df = resolve_default_constraint(eff_schema, table, name);
      if (!df.empty())
        steps.push_back(AlterStep(
            "drop_default",
            "ALTER TABLE " + tbl + " DROP CONSTRAINT " +
                meta_.quote_ident(df)));
    }
    steps.push_back(AlterStep(
        "drop_column",
        "ALTER TABLE " + tbl + " DROP COLUMN " + meta_.quote_ident(name)));
  }

  // 3) 改列
  for (const auto& m : mods) {
    const ColumnInfo& cur = *m.current;
    if (dialect_ == AlterDialect::MySQL) {
      // 生成列的 EXTRA 是 "STORED GENERATED" / "VIRTUAL GENERATED"。
      // 不能只看 "GENERATED"：MySQL 8 对 DEFAULT CURRENT_TIMESTAMP 的列也会
      // 写 "DEFAULT_GENERATED"，那不是生成列，必须允许 MODIFY。
      const std::string extra_u = upper(cur.extra);
      if (extra_u.find("STORED GENERATED") != std::string::npos ||
          extra_u.find("VIRTUAL GENERATED") != std::string::npos)
        return unsupported(
            "MySQL 不支持直接 MODIFY 生成列: " + cur.name);
      const std::string type = m.spec.type.empty() ? cur.column_type : m.spec.type;
      std::string sql = "ALTER TABLE " + tbl + " MODIFY COLUMN " +
                        meta_.quote_ident(cur.name) + " " + type;
      const bool nullable = m.spec.has_nullable ? m.spec.nullable
                                                : cur.is_nullable == "YES";
      if (!nullable) sql += " NOT NULL";
      std::string def;
      if (m.spec.has_default) {
        if (!m.spec.default_value.empty()) def = m.spec.default_value;
      } else {
        def = mysql_default_expr(cur);
      }
      if (!def.empty()) sql += " DEFAULT " + def;
      if (extra_u.find("AUTO_INCREMENT") != std::string::npos)
        sql += " AUTO_INCREMENT";
      const size_t ou = extra_u.find("ON UPDATE ");
      if (ou != std::string::npos)
        sql += " ON UPDATE " + cur.extra.substr(ou + 10);
      if (!cur.comment.empty())
        sql += " COMMENT " + meta_.quote_literal(cur.comment);
      steps.push_back(AlterStep("modify_column", sql));
    } else if (dialect_ == AlterDialect::PostgreSQL) {
      if (!m.spec.type.empty()) {
        std::string sql = "ALTER TABLE " + tbl + " ALTER COLUMN " +
                          meta_.quote_ident(cur.name) + " TYPE " + m.spec.type;
        if (m.needs_using)
          sql += " USING " + meta_.quote_ident(cur.name) + "::" + m.spec.type;
        steps.push_back(AlterStep("modify_column", sql));
      }
      if (m.spec.has_nullable) {
        steps.push_back(AlterStep(
            "modify_column",
            "ALTER TABLE " + tbl + " ALTER COLUMN " +
                meta_.quote_ident(cur.name) +
                (m.spec.nullable ? " DROP NOT NULL" : " SET NOT NULL")));
      }
      if (m.spec.has_default) {
        // default 原样拼接（与 add_columns 一致）：字符串字面量由调用方
        // 写成 'x'，数字/函数原样。重建表达式里若原样塞一个裸词，PG 会
        // 把它当标识符并报错，所以只对非空串走 SET DEFAULT。
        steps.push_back(AlterStep(
            "modify_column",
            "ALTER TABLE " + tbl + " ALTER COLUMN " +
                meta_.quote_ident(cur.name) +
                (m.spec.default_value.empty()
                     ? " DROP DEFAULT"
                     : " SET DEFAULT " + m.spec.default_value)));
      }
    } else if (dialect_ == AlterDialect::SQLServer) {
      if (m.spec.has_default)
        return unsupported(
            "SQL Server 不支持通过 ALTER COLUMN 修改默认值"
            "（需要手动 DROP/ADD CONSTRAINT）");
      const std::string type = m.spec.type.empty() ? cur.column_type : m.spec.type;
      const bool nullable = m.spec.has_nullable ? m.spec.nullable
                                                : cur.is_nullable == "YES";
      // SQL Server 若列上挂着 DEFAULT 约束（ADD COLUMN ... DEFAULT 会自动
      // 生成一个 DF__... 命名约束），ALTER COLUMN 会报
      // "The object 'DF__...' is dependent on column"。先删约束、改列，
      // 再用同名约束把默认值加回去（DDL 在 SQL Server 上可事务回滚）。
      const std::string df =
          resolve_default_constraint(eff_schema, table, cur.name);
      if (!df.empty())
        steps.push_back(AlterStep(
            "drop_default",
            "ALTER TABLE " + tbl + " DROP CONSTRAINT " + meta_.quote_ident(df)));
      std::string sql = "ALTER TABLE " + tbl + " ALTER COLUMN " +
                        meta_.quote_ident(cur.name) + " " + type;
      sql += nullable ? " NULL" : " NOT NULL";
      steps.push_back(AlterStep("modify_column", sql));
      if (!df.empty() && !cur.column_default.empty())
        steps.push_back(AlterStep(
            "add_default",
            "ALTER TABLE " + tbl + " ADD CONSTRAINT " + meta_.quote_ident(df) +
                " DEFAULT " + cur.column_default + " FOR " +
                meta_.quote_ident(cur.name)));
    } else if (dialect_ == AlterDialect::Oracle) {
      const bool currently_nullable = (cur.is_nullable == "Y" ||
                                       cur.is_nullable == "YES");
      std::string def;
      if (!m.spec.type.empty()) def += " " + m.spec.type;
      if (m.spec.has_default && !m.spec.default_value.empty())
        def += " DEFAULT " + m.spec.default_value;
      // Oracle 对「已经是 NOT NULL 再写 NOT NULL」报 ORA-01442，对
      // 「已经是 NULL 再写 NULL」虽不报错但没必要。只在属性真的变化时才带。
      if (m.spec.has_nullable && m.spec.nullable == currently_nullable) {
        // 属性没变：不生成该子句（否则必然因为元数据与要求的写法不同而失败）。
      } else if (m.spec.has_nullable) {
        def += m.spec.nullable ? " NULL" : " NOT NULL";
      }
      if (def.empty()) return invalid("修改列 " + cur.name + " 没有变更项");
      steps.push_back(AlterStep(
          "modify_column",
          "ALTER TABLE " + tbl + " MODIFY (" + meta_.quote_ident(cur.name) +
              def + ")"));
    }
  }

  // 4) 加列
  for (const auto& a : adds) {
    // Oracle 对非空表要求 DEFAULT；已经在上面的 row_count 检查里拦掉了。
    // `default: ""` 表示空字符串默认值，必须写成 ''，不能留一个空的 DEFAULT。
    std::string dflt = a.spec.default_value;
    if (a.spec.has_default && dflt.empty()) dflt = "''";
    std::string def = " " + a.spec.type;
    if (a.spec.auto_increment) {
      if (dialect_ == AlterDialect::PostgreSQL ||
          dialect_ == AlterDialect::Oracle)
        def += " GENERATED BY DEFAULT AS IDENTITY";
      else
        def += " AUTO_INCREMENT";
    }
    if (dialect_ == AlterDialect::Oracle) {
      if (a.spec.has_default) def += " DEFAULT " + dflt;
      if (!a.spec.nullable) def += " NOT NULL";
    } else {
      if (!a.spec.nullable) def += " NOT NULL";
      if (a.spec.has_default) def += " DEFAULT " + dflt;
    }
    std::string sql;
    // 「加列」并不是五家都写 ADD COLUMN：SQL Server 用 `ADD <col> <type>`
    // （写 ADD COLUMN 会被 T-SQL 判语法错），Oracle 用 `ADD (<col> <type>)`。
    if (dialect_ == AlterDialect::Oracle)
      sql = "ALTER TABLE " + tbl + " ADD (" + meta_.quote_ident(a.name) + def + ")";
    else if (dialect_ == AlterDialect::SQLServer)
      sql = "ALTER TABLE " + tbl + " ADD " + meta_.quote_ident(a.name) + def;
    else
      sql = "ALTER TABLE " + tbl + " ADD COLUMN " +
            meta_.quote_ident(a.name) + def;
    steps.push_back(AlterStep("add_column", sql));
  }

  // 5) 加索引
  for (const auto& ix : add_idxs) {
    steps.push_back(AlterStep("add_index", create_index_sql(eff_schema, table, ix.name,
                                                           ix.columns, ix.spec.unique)));
  }

  // 6) 加外键 / 约束
  for (const auto& fk : add_fks) {
    std::ostringstream sql;
    sql << "ALTER TABLE " << tbl << " ADD ";
    if (dialect_ == AlterDialect::MySQL || dialect_ == AlterDialect::PostgreSQL ||
        dialect_ == AlterDialect::SQLServer || dialect_ == AlterDialect::Oracle)
      sql << "CONSTRAINT " << meta_.quote_ident(fk.name) << " ";
    sql << "FOREIGN KEY (" << join_cols(fk.columns, meta_) << ") REFERENCES "
        << qualified(meta_, fk.ref_schema, fk.ref_table) << " ("
        << join_cols(fk.ref_columns, meta_) << ")";
    if (!fk.on_update.empty()) sql << " ON UPDATE " << fk.on_update;
    if (!fk.on_delete.empty()) sql << " ON DELETE " << fk.on_delete;
    steps.push_back(AlterStep("add_foreign_key", sql.str()));
  }
  for (const auto& con : add_cons) {
    std::string sql;
    if (con.kind == "primary_key") {
      if (dialect_ == AlterDialect::MySQL) {
        sql = "ALTER TABLE " + tbl + " ADD PRIMARY KEY (" +
              join_cols(con.columns, meta_) + ")";
      } else {
        sql = "ALTER TABLE " + tbl + " ADD CONSTRAINT " +
              meta_.quote_ident(con.name) + " PRIMARY KEY (" +
              join_cols(con.columns, meta_) + ")";
      }
      steps.push_back(AlterStep("add_primary_key", sql));
    } else if (con.kind == "unique") {
      if (dialect_ == AlterDialect::MySQL) {
        sql = "ALTER TABLE " + tbl + " ADD CONSTRAINT " +
              meta_.quote_ident(con.name) + " UNIQUE (" +
              join_cols(con.columns, meta_) + ")";
      } else {
        sql = "ALTER TABLE " + tbl + " ADD CONSTRAINT " +
              meta_.quote_ident(con.name) + " UNIQUE (" +
              join_cols(con.columns, meta_) + ")";
      }
      steps.push_back(AlterStep("add_unique", sql));
    } else {  // check
      sql = "ALTER TABLE " + tbl + " ADD "; 
      if (dialect_ == AlterDialect::MySQL ||
          dialect_ == AlterDialect::PostgreSQL ||
          dialect_ == AlterDialect::SQLServer ||
          dialect_ == AlterDialect::Oracle)
        sql += "CONSTRAINT " + meta_.quote_ident(con.name) + " ";
      sql += "CHECK (" + con.spec.expression + ")";
      steps.push_back(AlterStep("add_check", sql));
    }
  }

  // 7) 表 / 列注释
  if (plan.has_table_comment) {
    std::string sql;
    if (dialect_ == AlterDialect::MySQL) {
      sql = "ALTER TABLE " + tbl + " COMMENT = " +
            meta_.quote_literal(plan.table_comment);
    } else if (dialect_ == AlterDialect::PostgreSQL) {
      sql = "COMMENT ON TABLE " + tbl + " IS " +
            (plan.table_comment.empty() ? std::string("NULL")
                                        : meta_.quote_literal(plan.table_comment));
    } else if (dialect_ == AlterDialect::Oracle) {
      sql = "COMMENT ON TABLE " + tbl + " IS " +
            meta_.quote_literal(plan.table_comment);
    } else if (dialect_ == AlterDialect::SQLServer) {
      std::string prop = "SELECT COUNT(*) FROM sys.extended_properties ep "
                         "JOIN " + meta_.catalog_prefix() + "sys.objects o ON o.object_id = ep.major_id "
                         "JOIN " + meta_.catalog_prefix() + "sys.schemas s ON s.schema_id = o.schema_id "
                         "WHERE ep.class = 1 AND ep.name = N'MS_Description' "
                         "AND ep.minor_id = 0 AND s.name = " +
                         meta_.quote_literal(eff_schema) +
                         " AND o.name = " + meta_.quote_literal(table);
      ResultSet pr = sess_.query(prop);
      bool exists = pr.ok && !pr.rows.empty() && cell(pr, 0, 0) != "0";
      auto nlit = [&](const std::string& v) {
        std::string q = meta_.quote_literal(v);
        if (!q.empty() && q[0] == '\'') return "N" + q;
        return q;
      };
      std::string levels = "@level0type = N'SCHEMA', @level0name = " +
                           nlit(eff_schema) +
                           ", @level1type = N'TABLE', @level1name = " +
                           nlit(table);
      if (plan.table_comment.empty()) {
        if (exists)
          sql = "EXEC sp_dropextendedproperty @name = N'MS_Description', " +
                levels;
      } else if (exists) {
        sql = "EXEC sp_updateextendedproperty @name = N'MS_Description', "
              "@value = " + nlit(plan.table_comment) + ", " + levels;
      } else {
        sql = "EXEC sp_addextendedproperty @name = N'MS_Description', "
              "@value = " + nlit(plan.table_comment) + ", " + levels;
      }
    }
    if (!sql.empty())
      steps.push_back(AlterStep("set_table_comment", sql));
  }
  for (const auto& cc : col_comments) {
    const ColumnInfo& c = *cc.first;
    std::string sql;
    if (dialect_ == AlterDialect::MySQL) {
      sql = "ALTER TABLE " + tbl + " MODIFY COLUMN " + meta_.quote_ident(c.name) +
            " " + c.column_type;
      if (c.is_nullable != "YES") sql += " NOT NULL";
      const std::string def = mysql_default_expr(c);
      if (!def.empty()) sql += " DEFAULT " + def;
      const std::string extra_u = upper(c.extra);
      if (extra_u.find("AUTO_INCREMENT") != std::string::npos)
        sql += " AUTO_INCREMENT";
      const size_t ou = extra_u.find("ON UPDATE ");
      if (ou != std::string::npos)
        sql += " ON UPDATE " + c.extra.substr(ou + 10);
      sql += " COMMENT " + meta_.quote_literal(cc.second);
    } else if (dialect_ == AlterDialect::PostgreSQL) {
      sql = "COMMENT ON COLUMN " + tbl + "." + meta_.quote_ident(c.name) +
            " IS " +
            (cc.second.empty() ? std::string("NULL")
                               : meta_.quote_literal(cc.second));
    } else if (dialect_ == AlterDialect::Oracle) {
      sql = "COMMENT ON COLUMN " + tbl + "." + meta_.quote_ident(c.name) +
            " IS " + meta_.quote_literal(cc.second);
    } else if (dialect_ == AlterDialect::SQLServer) {
      std::string prop =
          "SELECT COUNT(*) FROM sys.extended_properties ep "
          "JOIN " + meta_.catalog_prefix() + "sys.objects o ON o.object_id = ep.major_id "
          "JOIN " + meta_.catalog_prefix() + "sys.schemas s ON s.schema_id = o.schema_id "
          "JOIN " + meta_.catalog_prefix() + "sys.columns c ON c.object_id = ep.major_id "
          " AND c.column_id = ep.minor_id "
          "WHERE ep.class = 1 AND ep.name = N'MS_Description' "
          "AND s.name = " + meta_.quote_literal(eff_schema) +
          " AND o.name = " + meta_.quote_literal(table) +
          " AND c.name = " + meta_.quote_literal(c.name);
      ResultSet pr = sess_.query(prop);
      bool exists = pr.ok && !pr.rows.empty() && cell(pr, 0, 0) != "0";
      auto nlit = [&](const std::string& v) {
        std::string q = meta_.quote_literal(v);
        if (!q.empty() && q[0] == '\'') return "N" + q;
        return q;
      };
      std::string levels = "@level0type = N'SCHEMA', @level0name = " +
                           nlit(eff_schema) +
                           ", @level1type = N'TABLE', @level1name = " +
                           nlit(table) +
                           ", @level2type = N'COLUMN', @level2name = " +
                           nlit(c.name);
      if (cc.second.empty()) {
        if (exists)
          sql = "EXEC sp_dropextendedproperty @name = N'MS_Description', " +
                levels;
      } else if (exists) {
        sql = "EXEC sp_updateextendedproperty @name = N'MS_Description', "
              "@value = " + nlit(cc.second) + ", " + levels;
      } else {
        sql = "EXEC sp_addextendedproperty @name = N'MS_Description', "
              "@value = " + nlit(cc.second) + ", " + levels;
      }
    }
    if (!sql.empty())
      steps.push_back(AlterStep("set_column_comment", sql));
  }

  if (steps.empty()) return invalid("plan 没有产生任何可执行的变更");
  r.steps = steps;
  r.ok = true;
  return r;
}

// ---------------------------------------------------------------------------
// 方言辅助
// ---------------------------------------------------------------------------

std::string TableAlterer::mysql_default_expr(const ColumnInfo& c) const {
  if (c.column_default.empty() || upper(c.column_default) == "NULL") return "";
  const std::string t = upper(c.data_type);
  const bool numeric =
      t.find("INT") != std::string::npos || t.find("DECIMAL") != std::string::npos ||
      t.find("NUMERIC") != std::string::npos || t.find("FLOAT") != std::string::npos ||
      t.find("DOUBLE") != std::string::npos || t.find("BIT") != std::string::npos ||
      t.find("YEAR") != std::string::npos;
  if (numeric) return c.column_default;
  const std::string up = upper(c.column_default);
  if (up == "CURRENT_TIMESTAMP" || up.find("CURRENT_TIMESTAMP(") == 0 ||
      up == "CURRENT_DATE" || up == "CURRENT_TIME" || up == "NULL" ||
      (!c.column_default.empty() && c.column_default.front() == '('))
    return c.column_default;
  return meta_.quote_literal(c.column_default);
}

std::string TableAlterer::create_index_sql(const std::string& schema,
                                           const std::string& table,
                                           const std::string& name,
                                           const std::vector<std::string>& cols,
                                           bool unique) const {
  const std::string u = unique ? "UNIQUE " : "";
  const std::string tbl = qualified(meta_, schema, table);
  switch (dialect_) {
    case AlterDialect::MySQL:
      // MySQL 的索引名是表内唯一，不能带 schema。名字已按元数据校验过，
      // 这里用 CREATE ... ON 而不是 ALTER TABLE ADD INDEX（两者等价，
      // 但前者在跨方言的 preview 里更一致）。
      return "CREATE " + u + "INDEX " + meta_.quote_ident(name) + " ON " + tbl +
             " (" + join_cols(cols, meta_) + ")";
    case AlterDialect::PostgreSQL:
      return "CREATE " + u + "INDEX " + meta_.quote_ident(name) + " ON " + tbl +
             " (" + join_cols(cols, meta_) + ")";
    case AlterDialect::SQLServer:
      return "CREATE " + u + "INDEX " + meta_.quote_ident(name) + " ON " + tbl +
             " (" + join_cols(cols, meta_) + ")";
    case AlterDialect::Oracle:
      return "CREATE " + u + "INDEX " + qualified(meta_, schema, name) + " ON " +
             tbl + " (" + join_cols(cols, meta_) + ")";
    case AlterDialect::SQLite:
      // SQLite 的索引名可以带 schema，表名不能带
      return "CREATE " + u + "INDEX " + qualified(meta_, schema, name) + " ON " +
             meta_.quote_ident(table) + " (" + join_cols(cols, meta_) + ")";
  }
  return std::string();
}

bool TableAlterer::is_primary_index(const std::string& schema,
                                    const std::string& table,
                                    const std::string& index) const {
  if (dialect_ == AlterDialect::PostgreSQL) {
    ResultSet rs = sess_.query(
        "SELECT 1 FROM pg_index ix "
        "JOIN pg_class i ON i.oid = ix.indexrelid "
        "JOIN pg_class c ON c.oid = ix.indrelid "
        "JOIN pg_namespace n ON n.oid = c.relnamespace "
        "WHERE ix.indisprimary AND n.nspname = " + meta_.quote_literal(schema) +
        " AND c.relname = " + meta_.quote_literal(table) +
        " AND i.relname = " + meta_.quote_literal(index));
    return rs.ok && !rs.rows.empty();
  }
  if (dialect_ == AlterDialect::SQLServer) {
    ResultSet rs = sess_.query(
        "SELECT 1 FROM sys.indexes i "
        "JOIN " + meta_.catalog_prefix() + "sys.objects o ON o.object_id = i.object_id "
        "JOIN " + meta_.catalog_prefix() + "sys.schemas s ON s.schema_id = o.schema_id "
        "WHERE i.is_primary_key = 1 AND s.name = " + meta_.quote_literal(schema) +
        " AND o.name = " + meta_.quote_literal(table) +
        " AND i.name = " + meta_.quote_literal(index));
    return rs.ok && !rs.rows.empty();
  }
  if (dialect_ == AlterDialect::Oracle) {
    ResultSet rs = sess_.query(
        "SELECT 1 FROM all_constraints WHERE constraint_type = 'P' "
        "AND owner = " + meta_.quote_literal(schema) +
        " AND table_name = " + meta_.quote_literal(table) +
        " AND index_name = " + meta_.quote_literal(index));
    return rs.ok && !rs.rows.empty();
  }
  return false;
}

std::string TableAlterer::resolve_default_constraint(const std::string& schema,
                                                     const std::string& table,
                                                     const std::string& column) const {
  if (dialect_ != AlterDialect::SQLServer) return std::string();
  // 用已解析的列对象定位：sys.default_constraints 通过 parent_column_id 关联。
  const std::string sql =
      "SELECT dc.name FROM sys.default_constraints dc "
      "JOIN " + meta_.catalog_prefix() + "sys.objects o ON o.object_id = dc.parent_object_id "
      "JOIN " + meta_.catalog_prefix() + "sys.schemas s ON s.schema_id = o.schema_id "
      "JOIN " + meta_.catalog_prefix() + "sys.columns c ON c.object_id = dc.parent_object_id "
      " AND c.column_id = dc.parent_column_id "
      "WHERE s.name = " + meta_.quote_literal(schema) +
      " AND o.name = " + meta_.quote_literal(table) +
      " AND c.name = " + meta_.quote_literal(column);
  ResultSet rs = sess_.query(sql);
  if (!rs.ok || rs.rows.empty()) return std::string();
  return cell(rs, 0, 0);
}

std::string TableAlterer::resolve_index_constraint(const std::string& schema,
                                                   const std::string& table,
                                                   const std::string& index) const {
  std::string sql;
  if (dialect_ == AlterDialect::PostgreSQL) {
    sql = "SELECT con.conname FROM pg_constraint con "
          "JOIN pg_class i ON i.oid = con.conindid "
          "JOIN pg_namespace n ON n.oid = i.relnamespace "
          "WHERE n.nspname = " + meta_.quote_literal(schema) +
          " AND i.relname = " + meta_.quote_literal(index);
  } else if (dialect_ == AlterDialect::SQLServer) {
    sql = "SELECT kc.name FROM sys.key_constraints kc "
          "JOIN " + meta_.catalog_prefix() + "sys.indexes i ON i.object_id = kc.parent_object_id "
          " AND i.index_id = kc.unique_index_id "
          "JOIN " + meta_.catalog_prefix() + "sys.objects o ON o.object_id = i.object_id "
          "JOIN " + meta_.catalog_prefix() + "sys.schemas s ON s.schema_id = o.schema_id "
          "WHERE s.name = " + meta_.quote_literal(schema) +
          " AND o.name = " + meta_.quote_literal(table) +
          " AND i.name = " + meta_.quote_literal(index);
  } else if (dialect_ == AlterDialect::Oracle) {
    sql = "SELECT constraint_name FROM all_constraints "
          "WHERE owner = " + meta_.quote_literal(schema) +
          " AND table_name = " + meta_.quote_literal(table) +
          " AND index_name = " + meta_.quote_literal(index) +
          " AND constraint_type IN ('P','U')";
  } else {
    return std::string();
  }
  ResultSet rs = sess_.query(sql);
  if (!rs.ok || rs.rows.empty()) return std::string();
  return cell(rs, 0, 0);
}

// ---------------------------------------------------------------------------
// SQLite 重建
// ---------------------------------------------------------------------------

bool TableAlterer::build_sqlite_rebuild(
    const std::string& schema, const std::string& table,
    const std::vector<ColumnInfo>& /*cols*/,
    const std::string& ddl, const AlterPlan& plan,
    std::vector<AlterStep>* steps, std::vector<std::string>* warnings,
    std::string* err, bool* unsupported) {
  *unsupported = false;
  // build() 已按 SQLite 方言校验过：只允许这里处理「类型修改 / 删列」。

  // 生成列（GENERATED ALWAYS / AS (...)）无法从 PRAGMA 还原，明确拒绝。
  const std::string ddl_u = upper(ddl);
  if (ddl_u.find("GENERATED ALWAYS") != std::string::npos ||
      ddl_u.find(" AS (") != std::string::npos) {
    *unsupported = true;
    *err = "SQLite 重建表时不支持含生成列/虚拟列的表（会丢失列定义）: " + table;
    return false;
  }
  if (ddl_u.find("CHECK") != std::string::npos)
    warnings->push_back("SQLite 重建表无法从 PRAGMA 还原 CHECK 约束，重建后该约束会丢失");
  if (ddl_u.find("COLLATE") != std::string::npos)
    warnings->push_back("SQLite 重建表无法从 PRAGMA 还原 COLLATE 设置，重建后按默认排序规则");

  // 原始列细节（含 pk 顺序）
  ResultSet ti = sess_.query("PRAGMA " + meta_.quote_ident(schema) +
                             ".table_info(" + meta_.quote_literal(table) + ")");
  if (!ti.ok) { *err = "读取 SQLite 列信息失败: " + ti.error; return false; }
  struct RawCol {
    std::string name, type, dflt;
    bool notnull = false;
    int pk = 0;
  };
  std::vector<RawCol> raw;
  for (size_t i = 0; i < ti.rows.size(); ++i) {
    RawCol c;
    c.name = cell(ti, i, 1);
    c.type = cell(ti, i, 2);
    c.notnull = cell(ti, i, 3) == "1";
    c.dflt = cell(ti, i, 4);
    if (is_null_cell(c.dflt)) c.dflt.clear();
    try { c.pk = std::stoi(cell(ti, i, 5)); } catch (...) { c.pk = 0; }
    raw.push_back(c);
  }
  if (raw.empty()) { *err = "SQLite 表不存在: " + table; return false; }

  std::set<std::string> drop_set;
  for (const auto& n : plan.drop_columns) drop_set.insert(upper(n));
  std::map<std::string, const AlterModifyColumn*> mods;
  for (const auto& m : plan.modify_columns) mods[upper(m.name)] = &m;

  // 重建后的表名：用固定后缀，若已存在说明上次失败留下残骸，拒绝覆盖。
  const std::string tmp = table + "__uvcat_new";
  {
    ResultSet ex = sess_.query(
        "SELECT name FROM " + meta_.quote_ident(schema) +
        ".sqlite_master WHERE type='table' AND name=" +
        meta_.quote_literal(tmp));
    if (ex.ok && !ex.rows.empty()) {
      *err = "临时表 " + tmp + " 已存在（可能是上次重建失败留下的）；请先手工清理";
      return false;
    }
  }

  // 组装新列定义
  std::vector<std::string> col_defs;
  std::vector<std::string> pk_cols;
  bool autoinc = false;
  {
    // 判断 AUTOINCREMENT：原 DDL 中出现且是单列 INTEGER 主键
    int pk_count = 0;
    std::string pk_name, pk_type;
    for (const auto& c : raw)
      if (c.pk > 0) {
        ++pk_count;
        pk_name = c.name;
        pk_type = c.type;
      }
    const bool orig_autoinc = ddl_u.find("AUTOINCREMENT") != std::string::npos;
    if (pk_count == 1 && orig_autoinc && is_integer_type(pk_type) &&
        !drop_set.count(upper(pk_name)))
      autoinc = true;
  }

  for (const auto& c : raw) {
    if (drop_set.count(upper(c.name))) {
      if (c.pk > 0) {
        *unsupported = true;
        *err = "SQLite 重建表不支持删除主键列: " + c.name;
        return false;
      }
      continue;
    }
    std::string type = c.type;
    bool notnull = c.notnull;
    std::string dflt = c.dflt;
    auto mi = mods.find(upper(c.name));
    if (mi != mods.end()) {
      const AlterModifyColumn& m = *mi->second;
      if (!m.type.empty()) type = m.type;
      if (m.has_nullable) notnull = !m.nullable;
      if (m.has_default) dflt = m.default_value.empty() ? "''" : m.default_value;
    }
    std::string def = meta_.quote_ident(c.name);
    if (!type.empty()) def += " " + type;
    if (c.pk > 0) pk_cols.push_back(c.name);
    if (notnull) def += " NOT NULL";
    if (!dflt.empty()) def += " DEFAULT " + dflt;
    col_defs.push_back(def);
  }

  // 新增列
  for (const auto& a : plan.add_columns) {
    std::string def = meta_.quote_ident(a.name);
    if (!a.type.empty()) def += " " + a.type;
    if (!a.nullable) def += " NOT NULL";
    if (a.has_default)
      def += " DEFAULT " + (a.default_value.empty() ? "''" : a.default_value);
    col_defs.push_back(def);
  }
  if (col_defs.empty()) { *err = "重建后没有剩余列"; return false; }

  // 主键：单列 INTEGER 且 AUTOINCREMENT → 列内联；否则表级约束
  std::string pk_clause;
  if (pk_cols.size() == 1 && autoinc) {
    // 把 PRIMARY KEY AUTOINCREMENT 追加到该列定义
    for (auto& d : col_defs) {
      std::string qn = meta_.quote_ident(pk_cols[0]);
      if (d.compare(0, qn.size(), qn) == 0) {
        d += " PRIMARY KEY AUTOINCREMENT";
        break;
      }
    }
  } else if (!pk_cols.empty()) {
    std::ostringstream o;
    o << "PRIMARY KEY (";
    for (size_t i = 0; i < pk_cols.size(); ++i) {
      if (i) o << ", ";
      o << meta_.quote_ident(pk_cols[i]);
    }
    o << ")";
    pk_clause = o.str();
  }

  // UNIQUE 约束（origin='u'）与外键（PRAGMA foreign_key_list）
  ResultSet il = sess_.query("PRAGMA " + meta_.quote_ident(schema) +
                             ".index_list(" + meta_.quote_literal(table) + ")");
  if (!il.ok) { *err = "读取 SQLite 索引信息失败: " + il.error; return false; }
  struct OrigIndex {
    std::string name, origin, sql;
    bool unique = false;
    std::vector<std::string> columns;
  };
  std::vector<OrigIndex> orig_indexes;
  {
    std::map<std::string, size_t> by_name;
    for (size_t i = 0; i < il.rows.size(); ++i) {
      OrigIndex ix;
      ix.name = cell(il, i, 1);
      ix.unique = cell(il, i, 2) == "1";
      ix.origin = cell(il, i, 3);
      ResultSet ii = sess_.query("PRAGMA " + meta_.quote_ident(schema) +
                                 ".index_info(" + meta_.quote_literal(ix.name) + ")");
      if (ii.ok)
        for (size_t k = 0; k < ii.rows.size(); ++k)
          ix.columns.push_back(cell(ii, k, 2));
      by_name[ix.name] = orig_indexes.size();
      orig_indexes.push_back(ix);
    }
    // 索引原始 SQL（用户显式索引需要按原文重建）
    ResultSet ms = sess_.query(
        "SELECT name, sql FROM " + meta_.quote_ident(schema) +
        ".sqlite_master WHERE type='index' AND tbl_name=" +
        meta_.quote_literal(table));
    if (ms.ok) {
      for (size_t i = 0; i < ms.rows.size(); ++i) {
        auto it = by_name.find(cell(ms, i, 0));
        if (it != by_name.end()) orig_indexes[it->second].sql = cell(ms, i, 1);
      }
    }
  }

  // UNIQUE 表约束：origin='u'，所有列都还在且不准备删除
  for (const auto& ix : orig_indexes) {
    if (ix.origin != "u") continue;
    bool keep = true;
    for (const auto& c : ix.columns)
      if (drop_set.count(upper(c))) keep = false;
    if (!keep) {
      warnings->push_back("删除列后不再重建唯一约束 " + ix.name);
      continue;
    }
    std::ostringstream o;
    o << "UNIQUE (";
    for (size_t i = 0; i < ix.columns.size(); ++i) {
      if (i) o << ", ";
      o << meta_.quote_ident(ix.columns[i]);
    }
    o << ")";
    col_defs.push_back(o.str());
  }

  // 外键
  ResultSet fk = sess_.query("PRAGMA " + meta_.quote_ident(schema) +
                             ".foreign_key_list(" + meta_.quote_literal(table) + ")");
  if (!fk.ok) { *err = "读取 SQLite 外键信息失败: " + fk.error; return false; }
  {
    struct Fk { std::string on_update, on_delete, match, ref_table; std::vector<std::string> cols, ref_cols; };
    std::map<std::string, Fk> by_id;
    std::vector<std::string> order;
    for (size_t i = 0; i < fk.rows.size(); ++i) {
      const std::string id = cell(fk, i, 0);
      if (!by_id.count(id)) {
        order.push_back(id);
        Fk f;
        f.ref_table = cell(fk, i, 2);
        f.on_update = cell(fk, i, 5);
        f.on_delete = cell(fk, i, 6);
        f.match = cell(fk, i, 7);
        by_id[id] = f;
      }
      by_id[id].cols.push_back(cell(fk, i, 3));
      by_id[id].ref_cols.push_back(cell(fk, i, 4));
    }
    for (const auto& id : order) {
      const Fk& f = by_id[id];
      bool keep = true;
      for (const auto& c : f.cols)
        if (drop_set.count(upper(c))) keep = false;
      if (!keep) {
        warnings->push_back("删除列后不再重建外键（引用 " + f.ref_table + "）");
        continue;
      }
      std::ostringstream o;
      o << "FOREIGN KEY (";
      for (size_t i = 0; i < f.cols.size(); ++i) {
        if (i) o << ", ";
        o << meta_.quote_ident(f.cols[i]);
      }
      o << ") REFERENCES " << meta_.quote_ident(f.ref_table);
      bool any_ref = false;
      for (const auto& rc : f.ref_cols) if (!rc.empty()) any_ref = true;
      if (any_ref) {
        o << " (";
        for (size_t i = 0; i < f.ref_cols.size(); ++i) {
          if (i) o << ", ";
          o << (f.ref_cols[i].empty() ? "NULL" : meta_.quote_ident(f.ref_cols[i]));
        }
        o << ")";
      }
      if (!f.on_update.empty() && upper(f.on_update) != "NO ACTION")
        o << " ON UPDATE " << f.on_update;
      if (!f.on_delete.empty() && upper(f.on_delete) != "NO ACTION")
        o << " ON DELETE " << f.on_delete;
      if (!f.match.empty() && upper(f.match) != "NONE")
        o << " MATCH " << f.match;
      col_defs.push_back(o.str());
    }
  }

  // 原始 DDL 里的表级选项。只在最后一个 ')' 之后找，避免列名里带 STRICT
  // 之类的词被误认成表选项。
  std::string table_opts;
  {
    const size_t close = ddl.rfind(')');
    const std::string tail =
        close == std::string::npos ? std::string() : upper(ddl.substr(close + 1));
    if (tail.find("WITHOUT ROWID") != std::string::npos)
      table_opts += " WITHOUT ROWID";
    if (tail.find("STRICT") != std::string::npos) table_opts += " STRICT";
  }

  std::ostringstream create;
  create << "CREATE TABLE " << qualified(meta_, schema, tmp) << " (\n  ";
  for (size_t i = 0; i < col_defs.size(); ++i) {
    if (i) create << ",\n  ";
    create << col_defs[i];
  }
  if (!pk_clause.empty()) create << ",\n  " << pk_clause;
  create << "\n)" << table_opts;

  // 数据搬迁用的列（保留原列，排除被删掉的）
  std::vector<std::string> copy_cols;
  for (const auto& c : raw)
    if (!drop_set.count(upper(c.name))) copy_cols.push_back(c.name);

  // PRAGMA foreign_keys 必须在事务外切换
  steps->push_back(AlterStep("pragma_off", "PRAGMA foreign_keys=OFF"));
  steps->push_back(AlterStep("create_table", create.str()));
  if (!copy_cols.empty()) {
    std::ostringstream ins;
    ins << "INSERT INTO " << qualified(meta_, schema, tmp) << " ("
        << join_cols(copy_cols, meta_) << ")\nSELECT "
        << join_cols(copy_cols, meta_) << " FROM "
        << qualified(meta_, schema, table);
    steps->push_back(AlterStep("copy_data", ins.str()));
  }
  steps->push_back(AlterStep("drop_old_table",
                             "DROP TABLE " + qualified(meta_, schema, table)));
  steps->push_back(AlterStep("rename_table",
                             "ALTER TABLE " + qualified(meta_, schema, tmp) +
                                 " RENAME TO " + meta_.quote_ident(table)));

  // 重建用户显式索引（origin='c'）；跳过计划里要删的和引用已删列的
  std::set<std::string> drop_idx_set;
  for (const auto& n : plan.drop_indexes) drop_idx_set.insert(upper(n));
  for (const auto& ix : orig_indexes) {
    if (ix.origin != "c") continue;   // 'u' 已作为 UNIQUE 约束重建；'pk' 随主键
    if (drop_idx_set.count(upper(ix.name))) continue;
    bool keep = true;
    for (const auto& c : ix.columns)
      if (drop_set.count(upper(c))) keep = false;
    if (!keep) {
      warnings->push_back("索引 " + ix.name + " 引用了被删除的列，重建时跳过");
      continue;
    }
    if (ix.sql.empty()) {
      warnings->push_back("索引 " + ix.name + " 没有可用的建索引语句，重建时跳过");
      continue;
    }
    steps->push_back(AlterStep("recreate_index", ix.sql));
  }

  // 触发器按原文重建
  ResultSet tr = sess_.query(
      "SELECT name, sql FROM " + meta_.quote_ident(schema) +
      ".sqlite_master WHERE type='trigger' AND tbl_name=" +
      meta_.quote_literal(table));
  if (tr.ok) {
    for (size_t i = 0; i < tr.rows.size(); ++i) {
      const std::string sql = cell(tr, i, 1);
      if (sql.empty()) continue;
      steps->push_back(AlterStep("recreate_trigger", sql));
      warnings->push_back("触发器 " + cell(tr, i, 0) +
                          " 按原文重建；若引用被删除的列，整个事务会回滚");
    }
  }

  // 恢复 AUTOINCREMENT 的 sqlite_sequence（原值可能大于当前最大 id）
  if (autoinc) {
    ResultSet sq = sess_.query(
        "SELECT seq FROM " + meta_.quote_ident(schema) +
        ".sqlite_sequence WHERE name=" + meta_.quote_literal(table));
    if (sq.ok && !sq.rows.empty() && !cell(sq, 0, 0).empty()) {
      const std::string old_seq = cell(sq, 0, 0);
      steps->push_back(AlterStep(
          "restore_sequence",
          "UPDATE " + meta_.quote_ident(schema) + ".sqlite_sequence SET seq = " +
              old_seq + " WHERE name = " + meta_.quote_literal(table) +
              " AND seq < " + old_seq));
    }
  }

  steps->push_back(AlterStep("pragma_on", "PRAGMA foreign_keys=ON"));

  // 计划里新增的索引在重建后创建
  for (const auto& ix : plan.add_indexes) {
    steps->push_back(AlterStep(
        "add_index", create_index_sql(schema, table, ix.name, ix.columns,
                                      ix.unique)));
  }
  return true;
}

// ---------------------------------------------------------------------------
// 执行
// ---------------------------------------------------------------------------

AlterResult TableAlterer::apply(const std::string& schema,
                                const std::string& table,
                                const AlterPlan& plan) {
  AlterResult r = build(schema, table, plan);
  if (!r.ok) return r;
  if (r.steps.empty()) return r;

  DbSession::TxState st = sess_.tx_state();
  const bool in_outer = st.supported && st.in_transaction;
  r.in_outer_transaction = in_outer;
  const bool manage_tx = st.supported && !in_outer;
  if (r.rebuilt && in_outer)
    r.warnings.push_back(
        "当前会话已有事务：SQLite 重建不能切换 PRAGMA foreign_keys，"
        "由外层事务负责提交/回滚");

  auto run = [&](const std::string& sql, std::string* err) -> bool {
    ResultSet rs = sess_.query(sql);
    if (!rs.ok) { *err = rs.error; return false; }
    return true;
  };

  // PRAGMA / 事务外的前置步骤
  for (const auto& step : r.steps) {
    if (step.action == "pragma_off" && in_outer) continue;
    if (step.action == "pragma_off") {
      std::string e;
      if (!run(step.sql, &e)) { r.error = e; return r; }
    }
  }
  // 这次是否真的在本连接上关过 PRAGMA foreign_keys —— 失败路径也必须恢复，
  // 否则这条会话之后的写入会一直跳过外键检查（比 ALTER 失败本身更危险）。
  bool pragma_off_done = false;
  if (!in_outer)
    for (const auto& step : r.steps)
      if (step.action == "pragma_off") pragma_off_done = true;
  auto restore_pragma = [&]() {
    if (!pragma_off_done) return true;
    for (const auto& step : r.steps) {
      if (step.action != "pragma_on") continue;
      std::string e;
      if (!run(step.sql, &e)) {
        r.warnings.push_back("恢复 PRAGMA foreign_keys 失败: " + e);
        return false;
      }
    }
    pragma_off_done = false;
    return true;
  };

  std::string tx_err;
  bool began = false;
  if (manage_tx) {
    TxStatus b = sess_.begin(&tx_err);
    if (b != TxStatus::Ok) {
      r.ok = false;
      r.code = "failed";
      r.error = "开启事务失败: " + tx_err;
      return r;
    }
    began = true;
  }

  size_t executed = 0;
  for (const auto& step : r.steps) {
    if (step.action == "pragma_off" || step.action == "pragma_on") continue;
    std::string e;
    if (!run(step.sql, &e)) {
      std::string rollback_note;
      if (began) {
        std::string rb;
        TxStatus st_rb = sess_.rollback(&rb);
        if (st_rb != TxStatus::Ok) {
          rollback_note = "；回滚失败: " + rb;
          // ODBC（SQL Server / Oracle）在 DDL 失败后服务器端已经结束事务，
          // 驱动的 begin/commit 却仍认为在事务里。此时连接无法再开新事务，
          // 必须重建（见路由层对 connection_unusable 的处理）。
          if (dialect_ == AlterDialect::SQLServer ||
              dialect_ == AlterDialect::Oracle)
            r.connection_unusable = true;
        } else {
          rollback_note = "；已回滚";
        }
        if (r.ddl_implicit_commit)
          rollback_note += "（注意：" + r.dialect_name +
                           " 的 DDL 会隐式提交，已执行的语句无法撤销）";
      }
      r.ok = false;
      r.code = "failed";
      r.error = "第 " + std::to_string(executed + 1) + " 条（" + step.action +
                "）执行失败: " + e + rollback_note;
      r.warnings.push_back("失败 SQL: " + step.sql);
      restore_pragma();  // 回滚后把 foreign_keys 恢复，别留在 OFF
      return r;
    }
    ++executed;
    if (began && r.ddl_implicit_commit) {
      // DDL 隐式提交后事务状态机已经失真：把后续 DDL 当作自动提交执行，
      // 避免 COMMIT 时再报「没有事务」。这里不做额外动作，仅记录提示。
    }
  }

  if (began) {
    TxStatus c = sess_.commit(&tx_err);
    if (c != TxStatus::Ok) {
      r.ok = false;
      r.code = "failed";
      r.error = "提交事务失败: " + tx_err;
      restore_pragma();
      return r;
    }
  }

  // 事务外的后置步骤：恢复 PRAGMA
  if (!restore_pragma()) {
    r.ok = false;
    r.code = "failed";
    r.error = "恢复 PRAGMA foreign_keys 失败（见 warnings）";
    return r;
  }

  r.ok = true;
  return r;
}

}  // namespace uvcat

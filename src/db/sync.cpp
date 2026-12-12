#include "uvcat/db/sync.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>

namespace uvcat {

namespace {

std::string cell(const ResultSet& rs, size_t r, size_t c) {
  if (r >= rs.rows.size() || c >= rs.rows[r].size()) return {};
  return rs.rows[r][c] == "\\N" ? std::string() : rs.rows[r][c];
}

/// 从列信息推断主键列
std::vector<std::string> primary_key_columns(MetadataProvider& meta,
                                             const std::string& schema,
                                             const std::string& table) {
  std::vector<std::string> keys;
  std::vector<ColumnInfo> cols;
  std::string err;
  if (!meta.list_columns(schema, table, &cols, &err)) return keys;
  for (const auto& c : cols) if (c.column_key == "PRI") keys.push_back(c.name);
  return keys;
}

/// 把各后端的类型名规范化成可比形式（跨后端比较用）。
/// 例：MySQL "int" / PG "integer" → "int"
///     MySQL "varchar(50)" / PG "character varying(50)" → "varchar(50)"
///     MySQL "decimal(8,2)" / PG "numeric(8,2)" → "decimal(8,2)"
std::string normalize_type(const std::string& t) {
  std::string s = t;
  // 转小写
  for (char& c : s) c = (char)std::tolower((unsigned char)c);

  // 提取括号内的精度
  std::string base = s, args;
  auto lp = s.find('(');
  if (lp != std::string::npos) {
    base = s.substr(0, lp);
    args = s.substr(lp);   // 含括号
  }
  while (!base.empty() && base.back() == ' ') base.pop_back();

  // 等价名映射
  static const struct { const char* from; const char* to; } kMap[] = {
    {"integer", "int"}, {"int4", "int"}, {"int8", "bigint"},
    {"int2", "smallint"}, {"character varying", "varchar"},
    {"character", "char"}, {"numeric", "decimal"}, {"bool", "boolean"},
    {"float8", "double"}, {"float4", "float"}, {"double precision", "double"},
    {"timestamp without time zone", "datetime"},
    {"timestamp with time zone", "timestamptz"},
    {"bytea", "blob"}, {"text[]", "text"},
  };
  for (const auto& m : kMap) {
    if (base == m.from) { base = m.to; break; }
  }
  // 去掉 MySQL 的 unsigned 修饰（PG 无对应，视为等价）
  auto upos = base.find(" unsigned");
  if (upos != std::string::npos) base = base.substr(0, upos);

  return base + args;
}

}  // namespace

// ==================== 结构同步 ====================

bool StructSyncService::diff(const std::string& src_schema,
                             const std::string& dst_schema,
                             const StructSyncOptions& opt,
                             StructSyncReport* report, std::string* err) {
  std::vector<TableInfo> src_tables, dst_tables;
  if (!src_meta_.list_tables(src_schema, &src_tables, err)) return false;
  if (!dst_meta_.list_tables(dst_schema, &dst_tables, err)) return false;

  std::map<std::string, TableInfo> src_map, dst_map;
  for (const auto& t : src_tables) src_map[t.name] = t;
  for (const auto& t : dst_tables) dst_map[t.name] = t;

  std::ostringstream script;

  // 1. 表级差异
  for (const auto& kv : src_map) {
    const std::string& name = kv.first;
    const auto& st = kv.second;
    auto it = dst_map.find(name);
    if (it == dst_map.end()) {
      // 目标缺表 → 生成 CREATE TABLE
      report->diffs.push_back({StructDiffKind::TableMissing, name, "", "", "",
                               "目标库缺此表"});
      const bool same_backend = (src_sess_.backend() == dst_sess_.backend());
      if (same_backend) {
        // 同后端：直接复用源库 DDL（保真度最高）
        std::string ddl;
        if (src_meta_.show_create_table(src_schema, name, &ddl, err)) {
          script << "-- 表 " << name << " 在目标库不存在\n";
          script << ddl << ";\n\n";
          ++report->changes;
        } else {
          report->warnings.push_back("取 " + name + " 的 DDL 失败: " + *err);
        }
      } else {
        // 跨后端：按目标方言重建（源 DDL 语法不兼容）
        std::vector<ColumnInfo> cols;
        if (src_meta_.list_columns(src_schema, name, &cols, err)) {
          std::vector<std::string> pk;
          for (const auto& c : cols) if (c.column_key == "PRI") pk.push_back(c.name);
          script << "-- 表 " << name << " 在目标库不存在（跨后端重建）\n";
          const bool dst_sqlite3 = (dst_sess_.backend() == "sqlite");
          script << "CREATE TABLE ";
          if (!dst_sqlite3) script << dst_meta_.quote_ident(dst_schema) << ".";
          script << dst_meta_.quote_ident(name) << " (\n";
          for (size_t ci = 0; ci < cols.size(); ++ci) {
            if (ci) script << ",\n";
            script << "  " << dst_meta_.quote_ident(cols[ci].name) << " "
                   << cols[ci].column_type;
            if (cols[ci].is_nullable == "NO") script << " NOT NULL";
          }
          if (!pk.empty()) {
            script << ",\n  PRIMARY KEY (";
            for (size_t pi = 0; pi < pk.size(); ++pi) {
              if (pi) script << ", ";
              script << dst_meta_.quote_ident(pk[pi]);
            }
            script << ")";
          }
          script << "\n);\n";
          // 跨后端索引也要单独建
          std::vector<IndexInfo> idxs;
          if (src_meta_.list_indexes(src_schema, name, &idxs, err)) {
            std::map<std::string, std::vector<std::pair<uint32_t,std::string>>> by_idx;
            std::map<std::string, bool> uniq;
            for (const auto& x : idxs) {
              if (x.name == "PRIMARY") continue;
              by_idx[x.name].push_back({x.seq, x.column});
              uniq[x.name] = x.unique;
            }
            for (auto& kv : by_idx) {
            const std::string& iname = kv.first;
            auto& icols = kv.second;
              std::sort(icols.begin(), icols.end());
              const bool dst_sqlite2 = (dst_sess_.backend() == "sqlite");
              script << "CREATE " << (uniq[iname] ? "UNIQUE " : "") << "INDEX "
                     << dst_meta_.quote_ident(iname) << " ON ";
              if (!dst_sqlite2) script << dst_meta_.quote_ident(dst_schema) << ".";
              script << dst_meta_.quote_ident(name) << " (";
              for (size_t ii = 0; ii < icols.size(); ++ii) {
                if (ii) script << ", ";
                script << dst_meta_.quote_ident(icols[ii].second);
              }
              script << ");\n";
            }
          }
          script << "\n";
          ++report->changes;
        } else {
          report->warnings.push_back("取 " + name + " 的列信息失败: " + *err);
        }
      }
      continue;
    }

    // 视图不算"表结构"，交给视图逻辑（只比较定义）
    if (it->second.type.find("VIEW") != std::string::npos) continue;

    // 表都在 → 比较列
    std::vector<ColumnInfo> sc, dc;
    if (!src_meta_.list_columns(src_schema, name, &sc, err)) continue;
    if (!dst_meta_.list_columns(dst_schema, name, &dc, err)) continue;

    std::map<std::string, ColumnInfo> scm, dcm;
    for (const auto& c : sc) scm[c.name] = c;
    for (const auto& c : dc) dcm[c.name] = c;

    for (const auto& kv : scm) {
      const std::string& cn = kv.first;
      const auto& col = kv.second;
      auto cit = dcm.find(cn);
      if (cit == dcm.end()) {
        report->diffs.push_back({StructDiffKind::ColumnMissing, name, cn,
                                 col.column_type, "", "目标缺列"});
        script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(name) << " ADD COLUMN "
               << dst_meta_.quote_ident(cn) << " " << col.column_type;
        if (col.is_nullable == "NO") script << " NOT NULL";
        if (!col.column_default.empty())
          script << " DEFAULT " << col.column_default;
        script << ";\n";
        ++report->changes;
      } else {
        const ColumnInfo& d = cit->second;
        const bool cross = (src_sess_.backend() != dst_sess_.backend());
        const bool type_differs = cross
            ? (normalize_type(col.column_type) != normalize_type(d.column_type))
            : (col.column_type != d.column_type);
        if (type_differs) {
          report->diffs.push_back({StructDiffKind::ColumnTypeDiff, name, cn,
                                   col.column_type, d.column_type, ""});
          script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(name) << " MODIFY COLUMN "
                 << dst_meta_.quote_ident(cn) << " " << col.column_type << ";\n";
          ++report->changes;
        }
        if (col.is_nullable != d.is_nullable) {
          report->diffs.push_back({StructDiffKind::ColumnNullDiff, name, cn,
                                   col.is_nullable, d.is_nullable, ""});
          script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(name) << " MODIFY COLUMN "
                 << dst_meta_.quote_ident(cn) << " " << col.column_type;
          if (col.is_nullable == "NO") script << " NOT NULL";
          if (!col.column_default.empty())
            script << " DEFAULT " << col.column_default;
          script << ";\n";
          ++report->changes;
        }
        if (col.column_default != d.column_default) {
          report->diffs.push_back({StructDiffKind::ColumnDefaultDiff, name, cn,
                                   col.column_default, d.column_default, ""});
        }
      }
    }
    if (opt.include_drops) {
      for (const auto& kv : dcm) {
      const std::string& cn = kv.first;
      const auto& col = kv.second;
        if (scm.find(cn) == scm.end()) {
          report->diffs.push_back({StructDiffKind::ColumnExtra, name, cn,
                                   "", col.column_type, "目标多列"});
          script << "ALTER TABLE " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(name) << " DROP COLUMN "
                 << dst_meta_.quote_ident(cn) << ";\n";
          ++report->changes;
        }
      }
    }
  }

  if (opt.include_drops) {
    for (const auto& kv : dst_map) {
    const std::string& name = kv.first;
    const auto& dt = kv.second;
      if (src_map.find(name) == src_map.end()) {
        report->diffs.push_back({StructDiffKind::TableExtra, name, "", "",
                                 dt.type, "目标多出此表"});
        script << "DROP TABLE " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(name) << ";\n";
        ++report->changes;
      }
    }
  }

  // 2. 索引
  if (opt.include_indexes) {
    for (const auto& kv : src_map) {
    const std::string& name = kv.first;
    const auto& st = kv.second;
      if (dst_map.find(name) == dst_map.end()) continue;
      std::vector<IndexInfo> si, di;
      if (!src_meta_.list_indexes(src_schema, name, &si, err)) continue;
      if (!dst_meta_.list_indexes(dst_schema, name, &di, err)) continue;
      std::set<std::string> si_names, di_names;
      for (const auto& x : si) si_names.insert(x.name);
      for (const auto& x : di) di_names.insert(x.name);
      for (const auto& n : si_names) {
        if (di_names.find(n) == di_names.end() && n != "PRIMARY") {
          // 收集该索引的列
          std::vector<std::pair<uint32_t, std::string>> cols_of_idx;
          bool unique = false;
          for (const auto& x : si) {
            if (x.name == n) {
              cols_of_idx.push_back({x.seq, x.column});
              unique = x.unique;
            }
          }
          std::sort(cols_of_idx.begin(), cols_of_idx.end());
          report->diffs.push_back({StructDiffKind::IndexMissing, name, n, "", "",
                                   "目标缺索引"});
          // SQLite 的 CREATE INDEX 不能带 schema 限定符
          const bool dst_sqlite = (dst_sess_.backend() == "sqlite");
          script << "CREATE " << (unique ? "UNIQUE " : "") << "INDEX "
                 << dst_meta_.quote_ident(n) << " ON ";
          if (!dst_sqlite) script << dst_meta_.quote_ident(dst_schema) << ".";
          script << dst_meta_.quote_ident(name) << " (";
          for (size_t ci = 0; ci < cols_of_idx.size(); ++ci) {
            if (ci) script << ", ";
            script << dst_meta_.quote_ident(cols_of_idx[ci].second);
          }
          script << ");\n";
          ++report->changes;
        }
      }
      if (opt.include_drops) {
        for (const auto& n : di_names) {
          if (si_names.find(n) == si_names.end() && n != "PRIMARY") {
            report->diffs.push_back({StructDiffKind::IndexExtra, name, n, "",
                                     "", "目标多索引"});
            const bool dsql = (dst_sess_.backend() == "sqlite");
            if (dsql) {
              script << "DROP INDEX " << dst_meta_.quote_ident(n) << ";\n";
            } else {
              script << "DROP INDEX " << dst_meta_.quote_ident(n) << " ON "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(name) << ";\n";
            }
            ++report->changes;
          }
        }
      }
    }
  }

  // 3. 外键
  if (opt.include_foreign_keys) {
    for (const auto& kv : src_map) {
    const std::string& name = kv.first;
    const auto& st = kv.second;
      if (dst_map.find(name) == dst_map.end()) continue;
      std::vector<ForeignKeyInfo> sf, df;
      if (!src_meta_.list_foreign_keys(src_schema, name, &sf, err)) continue;
      if (!dst_meta_.list_foreign_keys(dst_schema, name, &df, err)) continue;
      std::set<std::string> sf_names, df_names;
      for (const auto& x : sf) sf_names.insert(x.name);
      for (const auto& x : df) df_names.insert(x.name);
      for (const auto& n : sf_names) {
        if (df_names.find(n) == df_names.end()) {
          report->diffs.push_back({StructDiffKind::ForeignKeyMissing, name, n,
                                   "", "", "目标缺外键"});
          ++report->changes;
        }
      }
      if (opt.include_drops) {
        for (const auto& n : df_names) {
          if (sf_names.find(n) == sf_names.end()) {
            report->diffs.push_back({StructDiffKind::ForeignKeyExtra, name, n,
                                     "", "", "目标多外键"});
          }
        }
      }
    }
  }

  // 4. 视图
  if (opt.include_views) {
    std::vector<ViewInfo> sv, dv;
    if (src_meta_.list_views(src_schema, &sv, err)) {
      if (dst_meta_.list_views(dst_schema, &dv, err)) {
        std::set<std::string> svn, dvn;
        for (const auto& v : sv) svn.insert(v.name);
        for (const auto& v : dv) dvn.insert(v.name);
        // 视图定义变更 → CREATE OR REPLACE VIEW
        for (const auto& v : sv) {
          if (dvn.find(v.name) == dvn.end()) continue;
          for (const auto& dv : dv) {
            if (dv.name != v.name) continue;
            auto norm = [&](std::string x) {
              // 去掉空白，并去掉 schema 限定符
              //（INFORMATION_SCHEMA.VIEWS 的定义含完整库名，源/目标库名不同）
              std::string o;
              for (char c : x) if (!std::isspace((unsigned char)c)) o.push_back(c);
              auto strip = [&](const std::string& prefix) {
                size_t p = 0;
                while ((p = o.find(prefix, p)) != std::string::npos) o.erase(p, prefix.size());
              };
              strip("`" + src_schema + "`.");
              strip("`" + dst_schema + "`.");
              strip("\"" + src_schema + "\".");
              strip("\"" + dst_schema + "\".");
              strip(src_schema + ".");
              strip(dst_schema + ".");
              return o;
            };
            if (norm(v.definition) != norm(dv.definition)) {
              report->diffs.push_back({StructDiffKind::ViewChanged, v.name,
                                       "", v.definition, dv.definition,
                                       "视图定义不同"});
              std::string ddl;
              if (src_meta_.show_create_table(src_schema, v.name, &ddl, err)) {
                const std::string be = dst_sess_.backend();
                const bool pg_like = (be == "postgres");
                if (pg_like) {
                  // PG 支持 CREATE OR REPLACE VIEW
                  if (ddl.find("OR REPLACE") == std::string::npos) {
                    auto cpos = ddl.find("CREATE");
                    if (cpos != std::string::npos) {
                      auto l = ddl.find_first_of(" \t", cpos + 6);
                      auto pos = (l != std::string::npos) ? l : cpos + 6;
                      ddl.insert(pos, " OR REPLACE");
                    }
                  }
                  script << ddl << ";\n";
                } else {
                  // MySQL/MariaDB/SQLite：DROP + CREATE（OR REPLACE 与
                  // ALGORITHM/DEFINER 子句顺序冲突，兼容性差）
                  script << "DROP VIEW IF EXISTS "
                         << dst_meta_.quote_ident(dst_schema) << "."
                         << dst_meta_.quote_ident(v.name) << ";\n";
                  script << ddl << ";\n";
                }
                ++report->changes;
              }
            }
            break;
          }
        }

        for (const auto& n : svn) {
          if (dvn.find(n) == dvn.end()) {
            report->diffs.push_back({StructDiffKind::ViewMissing, n, "", "", "",
                                     "目标缺视图"});
            std::string ddl;
            if (src_meta_.show_create_table(src_schema, n, &ddl, err))
              script << ddl << ";\n\n";
            ++report->changes;
          }
        }
        if (opt.include_drops) {
          for (const auto& n : dvn) {
            if (svn.find(n) == svn.end()) {
              report->diffs.push_back({StructDiffKind::ViewExtra, n, "", "", "",
                                       "目标多视图"});
              script << "DROP VIEW " << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(n) << ";\n";
              ++report->changes;
            }
          }
        }
      }
    }
  }

  // 5. 存储过程 / 函数
  if (opt.include_routines) {
    std::vector<RoutineInfo> sr, dr;
    std::string rerr;
    if (src_meta_.list_routines(src_schema, &sr, &rerr)) {
      if (dst_meta_.list_routines(dst_schema, &dr, &rerr)) {
        std::map<std::string, std::string> dmap;   // name -> ddl
        for (const auto& r : dr) dmap[r.name] = r.ddl;
        auto norm = [](std::string x) {
          std::string o;
          for (char c : x) if (!std::isspace((unsigned char)c)) o.push_back(c);
          return o;
        };
        for (const auto& r : sr) {
          auto it = dmap.find(r.name);
          const bool is_func = (r.type.find("FUNCTION") != std::string::npos);
          if (it == dmap.end()) {
            report->diffs.push_back({StructDiffKind::RoutineMissing, r.name,
                                     "", r.type, "", "目标缺" + r.type});
            if (!r.ddl.empty()) {
              std::string ddl = r.ddl;
              // MySQL 支持 CREATE OR REPLACE 不需要；先 DROP 再建更稳
              if (dst_sess_.backend() == "mysql" || dst_sess_.backend() == "mariadb")
                script << "DROP " << r.type << " IF EXISTS "
                       << dst_meta_.quote_ident(dst_schema) << "."
                       << dst_meta_.quote_ident(r.name) << ";\n";
              script << ddl << ";\n";
              ++report->changes;
            }
          } else if (norm(r.ddl) != norm(it->second)) {
            report->diffs.push_back({StructDiffKind::RoutineChanged, r.name,
                                     "", r.type, "", "定义不同"});
            std::string ddl = r.ddl;
            if (dst_sess_.backend() == "mysql" || dst_sess_.backend() == "mariadb")
              script << "DROP " << r.type << " IF EXISTS "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(r.name) << ";\n";
            else if (dst_sess_.backend() == "postgres")
              script << "DROP " << r.type << " IF EXISTS "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(r.name) << ";\n";
            script << ddl << ";\n";
            ++report->changes;
          }
        }
        if (opt.include_drops) {
          for (const auto& r : dr) {
            bool in_src = false;
            for (const auto& x : sr) if (x.name == r.name) { in_src = true; break; }
            if (!in_src) {
              report->diffs.push_back({StructDiffKind::RoutineExtra, r.name,
                                       "", r.type, "", "目标多出" + r.type});
              script << "DROP " << r.type << " "
                     << dst_meta_.quote_ident(dst_schema) << "."
                     << dst_meta_.quote_ident(r.name) << ";\n";
              ++report->changes;
            }
          }
        }
      }
    }
  }

  report->ddl_script = script.str();
  return true;
}

bool StructSyncService::apply(const std::string& ddl_script,
                              std::vector<std::string>* failures,
                              std::string* err) {
  (void)err;
  // 按分号切分语句（够用于生成脚本的结构）
  std::istringstream in(ddl_script);
  std::string line, stmt;
  while (std::getline(in, line)) {
    // 跳过注释行
    size_t p = line.find_first_not_of(" \t");
    if (p != std::string::npos && line.compare(p, 2, "--") == 0) continue;
    stmt += line + "\n";
    if (!line.empty() && line.back() == ';') {
      ResultSet rs = dst_sess_.query(stmt);
      if (!rs.ok) failures->push_back("执行失败: " + rs.error);
      stmt.clear();
    }
  }
  return failures->empty();
}

// ==================== 数据同步 ====================

bool DataSyncService::diff(const std::string& src_schema,
                           const std::string& dst_schema,
                           const DataSyncOptions& opt,
                           DataSyncReport* report, std::string* err) {
  std::vector<TableInfo> src_tables;
  if (!src_meta_.list_tables(src_schema, &src_tables, err)) return false;

  std::ostringstream script;

  for (const auto& t : src_tables) {
    if (t.type != "BASE TABLE") continue;
    if (!opt.tables.empty() &&
        std::find(opt.tables.begin(), opt.tables.end(), t.name) == opt.tables.end())
      continue;

    auto keys = primary_key_columns(src_meta_, src_schema, t.name);
    if (keys.empty()) {
      report->warnings.push_back("表 " + t.name + " 无主键，跳过数据比较");
      continue;
    }

    std::vector<ColumnInfo> cols;
    if (!src_meta_.list_columns(src_schema, t.name, &cols, err)) continue;

    // 读源表
    std::ostringstream sq;
    sq << "SELECT ";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) sq << ", ";
      sq << src_meta_.quote_ident(cols[i].name);
    }
    sq << " FROM " << src_meta_.quote_ident(src_schema) << "."
       << src_meta_.quote_ident(t.name) << " LIMIT " << opt.max_rows;

    ResultSet src_rs = src_sess_.query(sq.str());
    if (!src_rs.ok) {
      report->warnings.push_back("读源表 " + t.name + " 失败: " + src_rs.error);
      continue;
    }

    // 读目标表
    std::ostringstream dq;
    dq << "SELECT ";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) dq << ", ";
      dq << dst_meta_.quote_ident(cols[i].name);
    }
    dq << " FROM " << dst_meta_.quote_ident(dst_schema) << "."
       << dst_meta_.quote_ident(t.name) << " LIMIT " << opt.max_rows;

    ResultSet dst_rs = dst_sess_.query(dq.str());
    const bool dst_table_missing = !dst_rs.ok;
    if (dst_table_missing) {
      // 目标表还不存在（如 dry-run 未应用结构同步）→ 视为所有行都缺失，
      // 这样生成的 INSERT 在结构同步执行后可直接使用。
      report->warnings.push_back("目标表 " + t.name + " 不存在，全部行按新增处理");
      dst_rs.ok = true;        // 空结果集
      dst_rs.rows.clear();
    }

    // 找主键列索引
    std::vector<size_t> key_idx;
    for (const auto& k : keys) {
      for (size_t i = 0; i < cols.size(); ++i) {
        if (cols[i].name == k) { key_idx.push_back(i); break; }
      }
    }

    auto make_key = [&](const std::vector<std::string>& row) {
      std::string k;
      for (size_t i = 0; i < key_idx.size(); ++i) {
        if (i) k += "\x1f";
        k += (key_idx[i] < row.size()) ? row[key_idx[i]] : "";
      }
      return k;
    };

    std::map<std::string, std::vector<std::string>> dst_rows;
    for (const auto& r : dst_rs.rows) dst_rows[make_key(r)] = r;

    std::set<std::string> seen;
    for (const auto& r : src_rs.rows) {
      ++report->rows_compared;
      const std::string k = make_key(r);
      seen.insert(k);
      auto it = dst_rows.find(k);
      if (it == dst_rows.end()) {
        report->diffs.push_back({RowDiffKind::MissingInTarget, t.name, k, r, {}});
        ++report->inserts;
        script << "INSERT INTO " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(t.name) << " (";
        for (size_t i = 0; i < cols.size(); ++i) {
          if (i) script << ", ";
          script << dst_meta_.quote_ident(cols[i].name);
        }
        script << ") VALUES (";
        for (size_t i = 0; i < r.size(); ++i) {
          if (i) script << ", ";
          if (r[i] == "\\N") script << "NULL";
          else script << dst_meta_.quote_literal(r[i]);
        }
        script << ");\n";
      } else if (it->second != r) {
        report->diffs.push_back({RowDiffKind::ValueDiff, t.name, k, r, it->second});
        ++report->updates;

        auto emit_insert = [&]() {
          script << "INSERT INTO " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(t.name) << " (";
          for (size_t i = 0; i < cols.size(); ++i) {
            if (i) script << ", ";
            script << dst_meta_.quote_ident(cols[i].name);
          }
          script << ") VALUES (";
          for (size_t i = 0; i < r.size(); ++i) {
            if (i) script << ", ";
            if (r[i] == "\\N") script << "NULL";
            else script << dst_meta_.quote_literal(r[i]);
          }
          script << ");\n";
        };

        if (opt.conflict == ConflictMode::DeleteInsert) {
          // 先删后插：兼容触发器、生成列等 UPDATE 处理不了的场景
          script << "DELETE FROM " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(t.name) << " WHERE ";
          for (size_t i = 0; i < key_idx.size(); ++i) {
            if (i) script << " AND ";
            script << dst_meta_.quote_ident(cols[key_idx[i]].name) << " = "
                   << dst_meta_.quote_literal(r[key_idx[i]]);
          }
          script << ";\n";
          emit_insert();
          continue;
        }

        script << "UPDATE " << dst_meta_.quote_ident(dst_schema) << "."
               << dst_meta_.quote_ident(t.name) << " SET ";
        bool first_set = true;
        for (size_t i = 0; i < cols.size(); ++i) {
          if (std::find(key_idx.begin(), key_idx.end(), i) != key_idx.end()) continue;
          if (!first_set) script << ", ";
          first_set = false;
          script << dst_meta_.quote_ident(cols[i].name) << " = ";
          if (r[i] == "\\N") script << "NULL";
          else script << dst_meta_.quote_literal(r[i]);
        }
        script << " WHERE ";
        for (size_t i = 0; i < key_idx.size(); ++i) {
          if (i) script << " AND ";
          script << dst_meta_.quote_ident(cols[key_idx[i]].name) << " = "
                 << dst_meta_.quote_literal(r[key_idx[i]]);
        }
        script << ";\n";
      }
    }

    if (opt.include_deletes) {
      for (const auto& kv : dst_rows) {
      const auto& k = kv.first;
      const auto& r = kv.second;
        if (seen.find(k) == seen.end()) {
          report->diffs.push_back({RowDiffKind::ExtraInTarget, t.name, k, {}, r});
          ++report->deletes;
          script << "DELETE FROM " << dst_meta_.quote_ident(dst_schema) << "."
                 << dst_meta_.quote_ident(t.name) << " WHERE ";
          for (size_t i = 0; i < key_idx.size(); ++i) {
            if (i) script << " AND ";
            script << dst_meta_.quote_ident(cols[key_idx[i]].name) << " = "
                   << dst_meta_.quote_literal(r[key_idx[i]]);
          }
          script << ";\n";
        }
      }
    }
    report->warnings.push_back("表 " + t.name + ": 比较 " + std::to_string(src_rs.rows.size()) +
                               " 行");
  }

  report->sql_script = script.str();
  return true;
}

bool DataSyncService::apply(const std::string& sql_script,
                            std::vector<std::string>* failures,
                            std::string* err, size_t commit_batch) {
  (void)err;
  std::istringstream in(sql_script);
  std::string line, stmt;
  size_t stmts_in_tx = 0;
  bool tx_open = false;

  auto exec = [&](const std::string& sql) {
    ResultSet rs = dst_sess_.query(sql);
    if (!rs.ok) {
      failures->push_back("执行失败: " + rs.error +
                          " | SQL: " + sql.substr(0, 120));
      return false;
    }
    return true;
  };

  auto begin = [&]() { if (!tx_open) { exec("BEGIN"); tx_open = true; } };
  auto commit = [&]() {
    if (tx_open) { exec("COMMIT"); tx_open = false; stmts_in_tx = 0; }
  };

  // 分批提交：每 commit_batch 条语句一个事务（0 = 全部一个事务）
  const size_t batch = commit_batch ? commit_batch : SIZE_MAX;

  while (std::getline(in, line)) {
    size_t p = line.find_first_not_of(" \t");
    if (p != std::string::npos && line.compare(p, 2, "--") == 0) continue;
    stmt += line + "\n";
    if (!line.empty() && line.back() == ';') {
      if (!tx_open) begin();
      bool ok_stmt = exec(stmt);
      stmt.clear();
      ++stmts_in_tx;
      if (!ok_stmt) {
        // 一条失败 → 回滚本批，继续下一批（让其余数据仍能同步）
        if (tx_open) { exec("ROLLBACK"); tx_open = false; stmts_in_tx = 0; }
        continue;
      }
      if (stmts_in_tx >= batch) commit();
    }
  }
  commit();
  return failures->empty();
}

}  // namespace uvcat

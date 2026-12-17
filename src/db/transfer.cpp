#include "uvcat/db/transfer.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>

#include "uvcat/db/masking.h"
#include "uvcat/db/paging.h"
#include "uvcat/db/pseudonymize.h"
#include "uvcat/db/type_map.h"

namespace uvcat {
namespace {

double now_ms() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration<double, std::milli>(now).count();
}

std::string lower_s(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool ieq(const std::string& a, const std::string& b) {
  return lower_s(a) == lower_s(b);
}

std::string norm_name(const std::string& s) {
  std::string out;
  for (unsigned char c : s)
    if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string trim_s(std::string s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
  return s;
}

std::string qtable(const std::string& backend, MetadataProvider& dst_meta,
                   const std::string& schema, const std::string& table) {
  if (backend == "sqlite") return dst_meta.quote_ident(table);
  return dst_meta.quote_ident(schema) + "." + dst_meta.quote_ident(table);
}

std::string unique_index_name(const std::string& backend, const std::string& table,
                              const std::string& name, std::set<std::string>* used) {
  const size_t max_len = (backend == "oracle") ? 30 : 63;
  auto norm = [](std::string x) { return lower_s(x); };
  std::string cand = name.empty() ? "idx" : name;
  bool conflict = used->count(norm(cand)) > 0 || cand.size() > max_len;
  if (conflict) {
    std::string base = table + "_" + name;
    size_t h = 1469598103934665603ULL;
    for (char c : base) {
      h ^= static_cast<unsigned char>(c);
      h *= 1099511628211ULL;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%08x", static_cast<unsigned>(h & 0xffffffffULL));
    std::string suffix = "_" + std::string(buf);
    if (base.size() + suffix.size() > max_len)
      base = base.substr(0, max_len - suffix.size());
    cand = base + suffix;
    int n = 2;
    while (used->count(norm(cand)) > 0) cand = base + "_" + std::to_string(n++);
  }
  used->insert(norm(cand));
  return cand;
}

const std::string* map_find_ci(const std::map<std::string, std::string>& m,
                               const std::string& key) {
  auto it = m.find(key);
  if (it != m.end()) return &it->second;
  for (auto i = m.begin(); i != m.end(); ++i)
    if (ieq(i->first, key)) return &i->second;
  return nullptr;
}

bool pick_target_dst_table(MetadataProvider& dst_meta, const std::string& dst_schema,
                           const std::string& wanted, std::string* actual) {
  std::vector<TableInfo> ts;
  std::string err;
  if (!dst_meta.list_tables(dst_schema, &ts, &err)) return false;
  for (size_t i = 0; i < ts.size(); ++i)
    if (ts[i].name == wanted) { *actual = ts[i].name; return true; }
  for (size_t i = 0; i < ts.size(); ++i)
    if (ieq(ts[i].name, wanted)) { *actual = ts[i].name; return true; }
  return false;
}

std::string truncate_sql(const std::string& backend, MetadataProvider& dst_meta,
                         const std::string& schema, const std::string& table) {
  if (backend == "sqlite") return "DELETE FROM " + dst_meta.quote_ident(table);
  return "TRUNCATE TABLE " + qtable(backend, dst_meta, schema, table);
}

// 生成 CREATE TABLE / CREATE INDEX 语句列表（不执行）。
std::vector<std::string> build_table_ddl_stmts(
    DbKind src_kind, MetadataProvider& src_meta, DbKind dst_kind,
    MetadataProvider& dst_meta, const TransferTemplate& tmpl,
    const TransferTableSpec& table, std::set<std::string>* used_index_names,
    std::vector<std::string>* warnings) {
  (void)src_kind;
  std::vector<std::string> out;
  const std::string backend = tmpl.target_backend;
  std::vector<ColumnInfo> scols;
  std::string err;
  if (!src_meta.list_columns(tmpl.source_schema, table.source_table, &scols, &err)) {
    if (warnings) warnings->push_back("读取源表列失败: " + table.source_table + ": " + err);
    return out;
  }
  std::map<std::string, ColumnInfo> col_by_src;
  for (size_t i = 0; i < scols.size(); ++i)
    col_by_src[lower_s(scols[i].name)] = scols[i];

  std::set<std::string> pk_src_names;
  for (size_t i = 0; i < scols.size(); ++i)
    if (scols[i].column_key == "PRI") pk_src_names.insert(lower_s(scols[i].name));
  std::ostringstream o;
  o << "CREATE TABLE " << qtable(backend, dst_meta, tmpl.target_schema, table.target_table)
    << " (\n";
  std::vector<std::string> pk;
  for (size_t i = 0; i < table.columns.size(); ++i) {
    const auto& c = table.columns[i];
    if (c.target_column.empty()) continue;
    if (i) o << ",\n";
    auto it = col_by_src.find(lower_s(c.source_column));
    const std::string src_type =
        it != col_by_src.end() ? it->second.column_type : c.source_type;
    const std::string dst_type = translate_column_type(dst_kind, src_type);
    o << "  " << dst_meta.quote_ident(c.target_column) << " " << dst_type;
    if (it != col_by_src.end() && it->second.is_nullable == "NO")
      o << " NOT NULL";
    if (it != col_by_src.end() && it->second.column_key == "PRI")
      pk.push_back(c.target_column);
  }
  if (!pk.empty()) {
    o << ",\n  PRIMARY KEY (";
    for (size_t i = 0; i < pk.size(); ++i) {
      if (i) o << ", ";
      o << dst_meta.quote_ident(pk[i]);
    }
    o << ")";
  }
  o << "\n)";
  if (backend == "mysql" || backend == "mariadb") o << " ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
  out.push_back(o.str() + ";");

  // 索引
  if (used_index_names) {
    std::vector<IndexInfo> idxs;
    std::string ierr;
    if (src_meta.list_indexes(tmpl.source_schema, table.source_table, &idxs, &ierr)) {
      std::map<std::string, std::vector<std::pair<uint32_t, std::string>>> by_name;
      std::map<std::string, bool> uniq;
      for (size_t i = 0; i < idxs.size(); ++i) {
        if (idxs[i].name == "PRIMARY") continue;
        by_name[idxs[i].name].push_back({idxs[i].seq, idxs[i].column});
        uniq[idxs[i].name] = idxs[i].unique;
      }
      // 同表内相同列集合的索引（含与主键同列）在 Oracle 会报 ORA-01408，
      // MySQL 常见冗余 idx_id 与 PRIMARY(id) 重复；这里统一跳过重复列集合。
      std::set<std::string> seen_col_sets;
      if (!pk_src_names.empty()) {
        std::vector<std::string> pkv(pk_src_names.begin(), pk_src_names.end());
        std::sort(pkv.begin(), pkv.end());
        std::string sig;
        for (size_t k = 0; k < pkv.size(); ++k) {
          if (k) sig += "\x1f";
          sig += pkv[k];
        }
        seen_col_sets.insert(sig);
      }
      for (auto it = by_name.begin(); it != by_name.end(); ++it) {
        std::vector<std::pair<uint32_t, std::string>> cols = it->second;
        std::sort(cols.begin(), cols.end());
        std::vector<std::string> colnames;
        for (size_t k = 0; k < cols.size(); ++k) colnames.push_back(lower_s(cols[k].second));
        std::sort(colnames.begin(), colnames.end());
        std::string sig;
        for (size_t k = 0; k < colnames.size(); ++k) {
          if (k) sig += "\x1f";
          sig += colnames[k];
        }
        if (!seen_col_sets.insert(sig).second) continue;
        bool ok = true;
        std::vector<std::string> mapped;
        for (size_t k = 0; k < cols.size(); ++k) {
          std::string tcol;
          for (size_t c = 0; c < table.columns.size(); ++c) {
            if (table.columns[c].target_column.empty()) continue;
            if (ieq(table.columns[c].source_column, cols[k].second)) {
              tcol = table.columns[c].target_column;
              break;
            }
          }
          if (tcol.empty()) { ok = false; break; }
          mapped.push_back(tcol);
        }
        if (!ok) continue;
        const std::string iname =
            unique_index_name(backend, table.target_table, it->first, used_index_names);
        std::ostringstream io;
        io << "CREATE " << (uniq[it->first] ? "UNIQUE " : "") << "INDEX ";
        if (backend == "oracle")
          io << dst_meta.quote_ident(tmpl.target_schema) << ".";
        io << dst_meta.quote_ident(iname) << " ON "
           << qtable(backend, dst_meta, tmpl.target_schema, table.target_table)
           << " (";
        for (size_t k = 0; k < mapped.size(); ++k) {
          if (k) io << ", ";
          io << dst_meta.quote_ident(mapped[k]);
        }
        io << ");";
        out.push_back(io.str());
      }
    }
  }
  return out;
}

}  // namespace

std::string build_transfer_table_ddl(DbKind src_kind, MetadataProvider& src_meta,
                                     DbKind dst_kind, MetadataProvider& dst_meta,
                                     const TransferTemplate& tmpl,
                                     const TransferTableSpec& table,
                                     std::set<std::string>* used_index_names,
                                     std::vector<std::string>* warnings) {
  std::vector<std::string> stmts = build_table_ddl_stmts(
      src_kind, src_meta, dst_kind, dst_meta, tmpl, table, used_index_names, warnings);
  std::ostringstream o;
  for (size_t i = 0; i < stmts.size(); ++i) {
    if (i) o << "\n";
    o << stmts[i];
  }
  return o.str();
}

void collect_existing_index_names(MetadataProvider& meta, const std::string& schema,
                                  std::set<std::string>* used) {
  std::vector<TableInfo> ts;
  std::string err;
  if (!meta.list_tables(schema, &ts, &err)) return;
  for (size_t i = 0; i < ts.size(); ++i) {
    std::vector<IndexInfo> idxs;
    if (!meta.list_indexes(schema, ts[i].name, &idxs, &err)) continue;
    for (size_t k = 0; k < idxs.size(); ++k)
      used->insert(lower_s(idxs[k].name));
  }
}

std::string tf_canon_numeric(const std::string& in) {
  std::string s;
  for (char c : in) if (!std::isspace(static_cast<unsigned char>(c))) s.push_back(c);
  if (s.empty()) return s;
  bool neg = false;
  size_t i = 0;
  if (s[0] == '+' || s[0] == '-') { neg = (s[0] == '-'); i = 1; }
  std::string digits, frac;
  while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])))
    digits.push_back(s[i++]);
  if (i < s.size() && s[i] == '.') {
    ++i;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])))
      frac.push_back(s[i++]);
  }
  if (i != s.size() || (digits.empty() && frac.empty())) return s;  // 非普通数字
  while (!digits.empty() && digits.front() == '0') digits.erase(digits.begin());
  while (!frac.empty() && frac.back() == '0') frac.pop_back();
  if (digits.empty() && frac.empty()) return "0";
  std::string out = (neg ? "-" : "") + (digits.empty() ? "0" : digits);
  if (!frac.empty()) out += "." + frac;
  return out;
}

std::string tf_canon_value(const std::string& v, const std::string& type) {
  const std::string tt = lower_s(type);
  if (tt == "date" || tt.rfind("date", 0) == 0) return normalize_date_text(v);
  if (tt.rfind("timestamp", 0) == 0 || tt.rfind("datetime", 0) == 0)
    return normalize_datetime_text(v);
  if (tt.find("int") != std::string::npos || tt.find("decimal") != std::string::npos ||
      tt.find("numeric") != std::string::npos || tt.find("number") != std::string::npos ||
      tt.find("float") != std::string::npos || tt.find("double") != std::string::npos ||
      tt.find("real") != std::string::npos)
    return tf_canon_numeric(v);
  if (tt.find("json") != std::string::npos) {
    try {
      nlohmann::json j = nlohmann::json::parse(v);
      return j.dump();
    } catch (...) {
      return v;
    }
  }
  return v;
}

TransferTemplate build_transfer_template(DbKind src_kind, MetadataProvider& src_meta,
                                         DbKind dst_kind, MetadataProvider& dst_meta,
                                         const TransferPlanOptions& opt,
                                         std::string* err) {
  TransferTemplate tmpl;
  tmpl.source_schema = opt.source_schema;
  tmpl.target_schema = opt.target_schema;
  tmpl.source_backend = to_string(src_kind);
  tmpl.target_backend = to_string(dst_kind);
  if (src_kind == DbKind::MySQL || src_kind == DbKind::MariaDB)
    tmpl.source_backend = "mysql";
  if (dst_kind == DbKind::MySQL || dst_kind == DbKind::MariaDB)
    tmpl.target_backend = "mysql";
  if (src_kind == DbKind::PostgreSQL) tmpl.source_backend = "postgres";
  if (dst_kind == DbKind::PostgreSQL) tmpl.target_backend = "postgres";
  if (src_kind == DbKind::SQLServer) tmpl.source_backend = "sqlserver";
  if (dst_kind == DbKind::SQLServer) tmpl.target_backend = "sqlserver";
  if (src_kind == DbKind::Oracle) tmpl.source_backend = "oracle";
  if (dst_kind == DbKind::Oracle) tmpl.target_backend = "oracle";
  if (src_kind == DbKind::SQLite) tmpl.source_backend = "sqlite";
  if (dst_kind == DbKind::SQLite) tmpl.target_backend = "sqlite";
  tmpl.include_structure = opt.include_structure;
  tmpl.include_data = opt.include_data;
  tmpl.auto_map = opt.auto_map;
  tmpl.create_tables = opt.create_tables;
  tmpl.truncate = opt.truncate;
  tmpl.mask_enabled = opt.mask_enabled;
  tmpl.mask_salt = opt.mask_salt.empty() ? "uvcat-transfer" : opt.mask_salt;
  tmpl.conflict = opt.conflict.empty() ? "insert" : opt.conflict;
  tmpl.verify_content = opt.verify_content;
  tmpl.verify_sample_rows = opt.verify_sample_rows ? opt.verify_sample_rows : 20;
  tmpl.where = opt.where;
  tmpl.max_rows = opt.max_rows;
  tmpl.batch_rows = opt.batch_rows ? opt.batch_rows : 1000;

  std::vector<TableInfo> src_tables;
  if (!src_meta.list_tables(opt.source_schema, &src_tables, err)) return tmpl;
  std::vector<TableInfo> dst_tables;
  std::string derr;
  if (!dst_meta.list_tables(opt.target_schema, &dst_tables, &derr)) {
    if (err) *err = derr;
    return tmpl;
  }
  std::map<std::string, TableInfo> dst_map;
  for (size_t i = 0; i < dst_tables.size(); ++i)
    dst_map[lower_s(dst_tables[i].name)] = dst_tables[i];

  std::set<std::string> used_index_names;
  collect_existing_index_names(dst_meta, opt.target_schema, &used_index_names);
  for (size_t ti = 0; ti < src_tables.size(); ++ti) {
    const TableInfo& st = src_tables[ti];
    if (st.type.find("BASE TABLE") == std::string::npos) continue;
    if (!opt.tables.empty() &&
        std::find(opt.tables.begin(), opt.tables.end(), st.name) == opt.tables.end())
      continue;

    TransferTableSpec t;
    t.source_table = st.name;
    t.rows_estimate = st.rows_estimate;
    std::string wanted = st.name;
    const std::string* tm = map_find_ci(opt.table_map, st.name);
    if (tm && !tm->empty()) wanted = *tm;
    auto dit = dst_map.find(lower_s(wanted));
    if (dit != dst_map.end()) {
      t.target_exists = true;
      t.target_table = dit->second.name;
    } else {
      t.target_exists = false;
      t.target_table = wanted;
    }
    t.create_table = !t.target_exists && opt.create_tables;

    std::vector<ColumnInfo> scols, dcols;
    std::string cerr;
    if (!src_meta.list_columns(opt.source_schema, st.name, &scols, &cerr)) {
      t.warnings.push_back("读取源列失败: " + cerr);
      tmpl.tables.push_back(std::move(t));
      continue;
    }
    const bool have_dcols = t.target_exists &&
        dst_meta.list_columns(opt.target_schema, t.target_table, &dcols, &cerr);

    const std::map<std::string, std::string>* tmap = nullptr;
    auto cm_it = opt.column_maps.find(st.name);
    if (cm_it == opt.column_maps.end()) {
      for (auto i = opt.column_maps.begin(); i != opt.column_maps.end(); ++i)
        if (ieq(i->first, st.name)) { cm_it = i; break; }
    }
    if (cm_it != opt.column_maps.end()) tmap = &cm_it->second;
    if (!tmap && !opt.global_column_map.empty()) tmap = &opt.global_column_map;

    // 脱敏类别
    std::map<std::string, std::string> mask_cats;
    if (opt.mask_enabled) {
      if (opt.mask_auto_rules) {
        std::vector<MaskColumnOptions> mo =
            infer_mask_columns(st.name, scols, tmpl.mask_salt);
        for (size_t i = 0; i < mo.size(); ++i) {
          if (!mo[i].technique.empty() && mo[i].technique != "pseudonymize") continue;
          mask_cats[lower_s(mo[i].name)] = mo[i].category;
        }
      }
      auto mit = opt.mask_categories.find(st.name);
      if (mit == opt.mask_categories.end()) {
        for (auto i = opt.mask_categories.begin(); i != opt.mask_categories.end(); ++i)
          if (ieq(i->first, st.name)) { mit = i; break; }
      }
      if (mit != opt.mask_categories.end()) {
        for (auto i = mit->second.begin(); i != mit->second.end(); ++i)
          mask_cats[lower_s(i->first)] = i->second;
      }
    }

    std::vector<bool> used_dst(dcols.size(), false);
    auto pick_dst_col = [&](const std::string& src_name, const std::string& want)
        -> int {
      for (size_t i = 0; i < dcols.size(); ++i)
        if (!used_dst[i] && dcols[i].name == want) return static_cast<int>(i);
      for (size_t i = 0; i < dcols.size(); ++i)
        if (!used_dst[i] && ieq(dcols[i].name, want)) return static_cast<int>(i);
      if (opt.auto_map) {
        const std::string nw = norm_name(want);
        if (!nw.empty()) {
          for (size_t i = 0; i < dcols.size(); ++i)
            if (!used_dst[i] && norm_name(dcols[i].name) == nw)
              return static_cast<int>(i);
        }
      }
      return -1;
    };
    auto pick_unused_dst = [&](const std::string& src_name) -> int {
      for (size_t i = 0; i < dcols.size(); ++i)
        if (!used_dst[i] && dcols[i].name == src_name) return static_cast<int>(i);
      for (size_t i = 0; i < dcols.size(); ++i)
        if (!used_dst[i] && ieq(dcols[i].name, src_name)) return static_cast<int>(i);
      const std::string nn = norm_name(src_name);
      if (!nn.empty()) {
        for (size_t i = 0; i < dcols.size(); ++i)
          if (!used_dst[i] && norm_name(dcols[i].name) == nn)
            return static_cast<int>(i);
      }
      return -1;
    };

    for (size_t si = 0; si < scols.size(); ++si) {
      const ColumnInfo& sc = scols[si];
      TransferColumnSpec cs;
      cs.source_column = sc.name;
      cs.source_type = sc.column_type;
      cs.target_type = translate_column_type(dst_kind, sc.column_type);
      auto mc = mask_cats.find(lower_s(sc.name));
      if (mc != mask_cats.end()) cs.mask_category = mc->second;

      const std::string* explicit_tgt = tmap ? map_find_ci(*tmap, sc.name) : nullptr;
      if (explicit_tgt) {
        cs.auto_mapped = false;
        if (t.target_exists && have_dcols) {
          int idx = pick_dst_col(sc.name, *explicit_tgt);
          if (idx < 0) {
            t.warnings.push_back("显式列映射的目标列不存在: " + sc.name + " -> " + *explicit_tgt);
            t.unmapped_source.push_back(sc.name);
            continue;
          }
          used_dst[static_cast<size_t>(idx)] = true;
          cs.target_column = dcols[static_cast<size_t>(idx)].name;
          cs.target_type = translate_column_type(dst_kind, dcols[static_cast<size_t>(idx)].column_type);
        } else {
          cs.target_column = *explicit_tgt;
        }
        t.columns.push_back(cs);
      } else if (!t.target_exists || (opt.auto_map && have_dcols)) {
        if (!t.target_exists) {
          cs.auto_mapped = true;
          cs.target_column = sc.name;
          t.columns.push_back(cs);
        } else {
          int idx = pick_unused_dst(sc.name);
          if (idx >= 0) {
            used_dst[static_cast<size_t>(idx)] = true;
            cs.auto_mapped = true;
            cs.target_column = dcols[static_cast<size_t>(idx)].name;
            cs.target_type = translate_column_type(
                dst_kind, dcols[static_cast<size_t>(idx)].column_type);
            t.columns.push_back(cs);
          } else {
            t.unmapped_source.push_back(sc.name);
          }
        }
      } else {
        t.unmapped_source.push_back(sc.name);
      }
    }
    if (t.target_exists && have_dcols) {
      for (size_t i = 0; i < dcols.size(); ++i)
        if (!used_dst[i]) t.unmapped_target.push_back(dcols[i].name);
    }
    if (!t.unmapped_source.empty()) {
      t.warnings.push_back("有 " + std::to_string(t.unmapped_source.size()) +
                           " 个源列未映射到目标列");
    }
    if (t.columns.empty()) {
      t.warnings.push_back("没有任何列可映射，执行时该表会被跳过");
    }
    if (t.target_exists && !t.unmapped_target.empty()) {
      t.warnings.push_back("目标表有 " + std::to_string(t.unmapped_target.size()) +
                           " 个未映射列（保持默认/NULL）");
    }
    for (size_t si = 0; si < scols.size(); ++si) {
      if (scols[si].column_key != "PRI") continue;
      for (size_t c = 0; c < t.columns.size(); ++c)
        if (t.columns[c].source_column == scols[si].name &&
            !t.columns[c].target_column.empty())
          t.primary_key.push_back(t.columns[c].target_column);
    }
    if (!t.target_exists && t.create_table) {
      std::vector<std::string> dwarn;
      t.create_ddl = build_transfer_table_ddl(
          src_kind, src_meta, dst_kind, dst_meta, tmpl, t, &used_index_names, &dwarn);
      for (size_t i = 0; i < dwarn.size(); ++i) t.warnings.push_back(dwarn[i]);
    }
    tmpl.tables.push_back(std::move(t));
  }
  if (tmpl.tables.empty()) {
    if (err) *err = "源库没有可传输的表（或全部被 tables 过滤掉）";
  }
  return tmpl;
}

TransferApplyReport apply_transfer(DbKind src_kind, DbSession& src_sess,
                                   MetadataProvider& src_meta, DbKind dst_kind,
                                   DbSession& dst_sess, MetadataProvider& dst_meta,
                                   const TransferTemplate& tmpl,
                                   bool include_structure, bool include_data,
                                   bool continue_on_error, bool verify,
                                   std::string* ddl_out,
                                   TransferRunControl* ctrl) {
  TransferApplyReport rep;
  rep.source_schema = tmpl.source_schema;
  rep.target_schema = tmpl.target_schema;
  rep.source_backend = tmpl.source_backend;
  rep.target_backend = tmpl.target_backend;
  rep.tables_total = tmpl.tables.size();
  rep.warnings = tmpl.warnings;
  const double t_start = now_ms();
  const std::string backend = tmpl.target_backend;
  const std::string src_be = tmpl.source_backend;
  std::set<std::string> used_index_names;
  collect_existing_index_names(dst_meta, tmpl.target_schema, &used_index_names);
  std::ostringstream ddl_script;

  uint64_t total_rows_estimate = 0;
  for (size_t i = 0; i < tmpl.tables.size(); ++i)
    total_rows_estimate += tmpl.tables[i].rows_estimate;

  std::map<std::string, TransferTableCheckpoint> cps;
  for (size_t i = 0; i < tmpl.tables.size(); ++i) {
    TransferTableCheckpoint cp;
    if (ctrl) {
      auto it = ctrl->checkpoint_in.find(tmpl.tables[i].source_table);
      if (it != ctrl->checkpoint_in.end()) cp = it->second;
    }
    cps[tmpl.tables[i].source_table] = cp;
  }
  if (ctrl) {
    for (auto it = cps.begin(); it != cps.end(); ++it)
      ctrl->checkpoint_out[it->first] = it->second;
  }
  auto canceled = [&]() -> bool {
    return ctrl && ctrl->is_cancelled && ctrl->is_cancelled();
  };

  // 目标表现有表（用于断点续传时判断表是否已创建）
  std::map<std::string, std::string> dst_existing;
  {
    std::vector<TableInfo> dts;
    std::string derr;
    if (dst_meta.list_tables(tmpl.target_schema, &dts, &derr))
      for (size_t i = 0; i < dts.size(); ++i)
        dst_existing[lower_s(dts[i].name)] = dts[i].name;
  }

  size_t tables_done = 0;
  auto report_progress = [&](const std::string& cur_table, size_t ti,
                             uint64_t cur_read, uint64_t cur_written,
                             bool table_done) {
    if (!ctrl) return;
    if (!cur_table.empty())
      ctrl->checkpoint_out[cur_table] = cps[cur_table];
    if (ctrl->on_progress) {
      ctrl->on_progress(cur_table, ti, tables_done,
                        rep.rows_read + cur_read,
                        rep.rows_written + cur_written,
                        total_rows_estimate, table_done);
    }
  };

  for (size_t ti = 0; ti < tmpl.tables.size(); ++ti) {
    const TransferTableSpec& ts = tmpl.tables[ti];
    TransferTableCheckpoint& cp = cps[ts.source_table];
    TransferTableResult tr;
    tr.source_table = ts.source_table;
    tr.target_table = ts.target_table;
    tr.columns_covered = ts.columns.size();
    tr.warnings = ts.warnings;
    tr.created_table = cp.created_table;
    tr.truncated = cp.truncated;
    tr.rows_read = cp.rows_read;
    tr.rows_written = cp.rows_written;
    tr.rows_inserted = cp.rows_written;
    const double tt0 = now_ms();
    bool table_ok = true;
    bool table_cancelled = false;

    // 断点续传：已完成的表直接跳过
    if (cp.done) {
      tr.ok = true;
      tr.verified = true;
      tr.verify_skipped = true;
      tr.elapsed_ms = 0;
      ++tables_done;
      ++rep.tables_ok;
      rep.rows_read += tr.rows_read;
      rep.rows_written += tr.rows_written;
      rep.tables.push_back(tr);
      report_progress(ts.source_table, ti, 0, 0, true);
      continue;
    }

    if (canceled()) {
      rep.cancelled = true;
      break;
    }

    auto fail_table = [&](const std::string& code, const std::string& msg) {
      table_ok = false;
      tr.ok = false;
      if (tr.code.empty()) tr.code = code;
      if (tr.error.empty()) tr.error = msg;
      tr.errors.push_back(msg);
      rep.failures.push_back("表 " + ts.source_table + ": " + msg);
    };

    // 1) 结构：目标缺失且允许建表
    bool target_exists_now =
        dst_existing.count(lower_s(ts.target_table)) > 0 || ts.target_exists ||
        cp.created_table;
    if (include_structure && !target_exists_now && ts.create_table) {
      std::vector<std::string> stmts = build_table_ddl_stmts(
          src_kind, src_meta, dst_kind, dst_meta, tmpl, ts, &used_index_names, nullptr);
      for (size_t si = 0; si < stmts.size(); ++si) {
        ddl_script << stmts[si] << "\n";
        ResultSet rs = dst_sess.query(stmts[si]);
        if (!rs.ok) {
          fail_table("create_failed",
                     "建表/索引失败: " + rs.error + " | SQL: " + stmts[si].substr(0, 160));
          break;
        }
      }
      if (table_ok) {
        target_exists_now = true;
        tr.created_table = true;
        cp.created_table = true;
        report_progress(ts.source_table, ti, 0, 0, false);
      }
    }
    if (table_ok && include_structure && !target_exists_now) {
      fail_table("target_missing", "目标表不存在且未允许建表: " + ts.target_table);
    }

    // 2) 数据
    std::vector<const TransferColumnSpec*> mapped;
    for (size_t i = 0; i < ts.columns.size(); ++i)
      if (!ts.columns[i].target_column.empty())
        mapped.push_back(&ts.columns[i]);

    if (table_ok && include_data) {
      if (mapped.empty()) {
        fail_table("no_columns", "没有可映射的列");
      } else if (tmpl.truncate && target_exists_now && !cp.truncated) {
        ResultSet rs = dst_sess.query(truncate_sql(backend, dst_meta, tmpl.target_schema,
                                                  ts.target_table));
        if (!rs.ok) {
          fail_table("truncate_failed", "清空目标表失败: " + rs.error);
        } else {
          tr.truncated = true;
          cp.truncated = true;
          report_progress(ts.source_table, ti, 0, 0, false);
        }
      }
    }

    if (table_ok && include_data) {
      std::vector<ColumnInfo> scols;
      std::string err;
      if (!src_meta.list_columns(tmpl.source_schema, ts.source_table, &scols, &err)) {
        fail_table("meta_failed", "读取源列失败: " + err);
      } else {
        std::vector<std::string> read_cols;
        std::vector<size_t> col_read_idx;
        std::map<std::string, size_t> read_pos;
        for (size_t i = 0; i < mapped.size(); ++i) {
          const std::string& sn = mapped[i]->source_column;
          if (read_pos.find(lower_s(sn)) == read_pos.end()) {
            read_pos[lower_s(sn)] = read_cols.size();
            read_cols.push_back(sn);
          }
          col_read_idx.push_back(read_pos[lower_s(sn)]);
        }
        std::vector<std::string> pk_src;
        for (size_t i = 0; i < scols.size(); ++i)
          if (scols[i].column_key == "PRI") pk_src.push_back(scols[i].name);
        int single_pk_idx = -1;
        if (pk_src.size() == 1) {
          auto pit = read_pos.find(lower_s(pk_src[0]));
          if (pit != read_pos.end()) {
            single_pk_idx = static_cast<int>(pit->second);
          } else {
            read_pos[lower_s(pk_src[0])] = read_cols.size();
            single_pk_idx = static_cast<int>(read_cols.size());
            read_cols.push_back(pk_src[0]);
          }
        }
        auto build_select_cols = [&]() {
          std::ostringstream s;
          for (size_t i = 0; i < read_cols.size(); ++i) {
            if (i) s << ", ";
            s << src_meta.quote_ident(read_cols[i]);
          }
          return s.str();
        };
        const std::string from_sql =
            src_meta.quote_ident(tmpl.source_schema) + "." +
            src_meta.quote_ident(ts.source_table);
        const std::string where_base =
            tmpl.where.empty() ? std::string() : ("(" + tmpl.where + ")");

        const std::string conflict = tmpl.conflict.empty() ? "insert" : tmpl.conflict;
        if (conflict != "insert" && conflict != "skip" && conflict != "upsert" &&
            conflict != "replace") {
          fail_table("bad_conflict",
                     "conflict 必须是 insert / skip / upsert / replace");
        }
        // 冲突策略所需的（源）主键 -> mapped 列下标
        std::vector<size_t> pk_mapped_idx;
        if (conflict != "insert" && table_ok) {
          if (pk_src.empty()) {
            fail_table("conflict_needs_pk", "conflict 策略需要源表有主键");
          } else {
            for (size_t k = 0; k < pk_src.size() && table_ok; ++k) {
              bool found = false;
              for (size_t c = 0; c < mapped.size(); ++c) {
                if (ieq(mapped[c]->source_column, pk_src[k])) {
                  pk_mapped_idx.push_back(c);
                  found = true;
                  break;
                }
              }
              if (!found) {
                fail_table("conflict_needs_pk",
                           "主键列未映射到目标列: " + pk_src[k]);
                break;
              }
            }
          }
        }
        const size_t batch_rows = tmpl.batch_rows ? tmpl.batch_rows : 1000;
        const std::string tgt_q =
            qtable(backend, dst_meta, tmpl.target_schema, ts.target_table);
        std::string cols_q;
        for (size_t i = 0; i < mapped.size(); ++i) {
          if (i) cols_q += ", ";
          cols_q += dst_meta.quote_ident(mapped[i]->target_column);
        }
        const size_t ncols = mapped.size();
        size_t chunk_cap = 5000;
        if (backend == "oracle") chunk_cap = 500;
        else if (backend == "sqlite") chunk_cap = std::max<size_t>(1, 900 / std::max<size_t>(1, ncols));
        else if (backend == "sqlserver") chunk_cap = std::max<size_t>(1, 2000 / std::max<size_t>(1, ncols));
        else chunk_cap = std::max<size_t>(1, 60000 / std::max<size_t>(1, ncols));
        chunk_cap = std::min<size_t>(chunk_cap, 5000);
        if (chunk_cap < 1) chunk_cap = 1;

        // 一次 execute_batch 写入一块（不超过单语句占位符上限）
        auto insert_chunk = [&](const std::vector<std::vector<DbSession::BatchValue>>& vals)
            -> bool {
          if (vals.empty()) return true;
          // SQL Server：字面量多行 INSERT（避开 ODBC 参数绑定与 2100 参数上限）
          // 条件：值不含 NUL；按行数与字节数拆分语句。
          if (backend == "sqlserver") {
            bool lit_ok = true;
            for (size_t r = 0; r < vals.size() && lit_ok; ++r)
              for (size_t c = 0; c < vals[r].size(); ++c)
                if (!vals[r][c].is_null &&
                    vals[r][c].text.find('\0') != std::string::npos) {
                  lit_ok = false;
                  break;
                }
            if (lit_ok) {
              const size_t max_rows_stmt = 1000;
              const size_t max_bytes = 512 * 1024;
              size_t start = 0;
              while (start < vals.size()) {
                std::string sql = "INSERT INTO " + tgt_q + " (" + cols_q + ") VALUES ";
                size_t r = start;
                size_t cur_bytes = sql.size();
                for (; r < vals.size(); ++r) {
                  std::string row_s = "(";
                  for (size_t c = 0; c < ncols; ++c) {
                    if (c) row_s += ", ";
                    if (vals[r][c].is_null) {
                      row_s += "NULL";
                    } else {
                      const std::string& v = vals[r][c].text;
                      const std::string tt = lower_s(mapped[c]->target_type);
                      bool numeric_type =
                          tt.find("int") != std::string::npos ||
                          tt.find("decimal") != std::string::npos ||
                          tt.find("numeric") != std::string::npos ||
                          tt.find("float") != std::string::npos ||
                          tt.find("double") != std::string::npos ||
                          tt.find("real") != std::string::npos;
                      bool plain_num = false;
                      if (numeric_type && !v.empty()) {
                        plain_num = true;
                        bool dot = false, exp = false, digit = false;
                        for (size_t zi = 0; zi < v.size(); ++zi) {
                          char ch = v[zi];
                          if ((ch == '+' || ch == '-') && zi == 0) continue;
                          if ((ch == '+' || ch == '-') && zi > 0 && (v[zi-1]=='e'||v[zi-1]=='E')) continue;
                          if (ch >= '0' && ch <= '9') { digit = true; continue; }
                          if (ch == '.' && !dot && !exp) { dot = true; continue; }
                          if ((ch == 'e' || ch == 'E') && !exp && digit) { exp = true; continue; }
                          plain_num = false;
                          break;
                        }
                        if (!digit) plain_num = false;
                      }
                      bool temporal = (tt == "date" || tt.rfind("timestamp", 0) == 0 ||
                                       tt.rfind("datetime", 0) == 0 || tt == "time");
                      if (plain_num) {
                        row_s += v;
                      } else if (temporal) {
                        row_s += "'";
                        for (char ch : v) { if (ch == '\'') row_s += "''"; else row_s += ch; }
                        row_s += "'";
                      } else {
                        row_s += dst_meta.quote_literal(v);
                      }
                    }
                  }
                  row_s += ")";
                  if (r > start &&
                      (r - start >= max_rows_stmt ||
                       cur_bytes + row_s.size() > max_bytes))
                    break;
                  if (r > start) sql += ", ";
                  sql += row_s;
                  cur_bytes += row_s.size();
                }
                ResultSet rs = dst_sess.query(sql);
                if (!rs.ok) {
                  fail_table("insert_failed", "写入失败: " + rs.error);
                  return false;
                }
                start = r;
              }
              return true;
            }
          }
          if (backend == "oracle") {
            std::string sql = "INSERT INTO " + tgt_q + " (" + cols_q + ") VALUES (";
            for (size_t c = 0; c < ncols; ++c) {
              if (c) sql += ", ";
              const std::string ph = dst_meta.placeholder(c + 1);
              const std::string tt = lower_s(mapped[c]->target_type);
              if (tt == "date") sql += "TO_DATE(" + ph + ",'YYYY-MM-DD')";
              else if (tt.rfind("timestamp", 0) == 0)
                sql += "TO_TIMESTAMP(" + ph + ",'YYYY-MM-DD HH24:MI:SS.FF')";
              else sql += ph;
            }
            sql += ")";
            DbSession::BatchWriteResult r = dst_sess.execute_batch(sql, vals, true);
            if (!r.ok) {
              fail_table("insert_failed", "写入失败: " + r.error);
              return false;
            }
            return true;
          }
          std::string sql = "INSERT INTO " + tgt_q + " (" + cols_q + ") VALUES ";
          std::vector<DbSession::BatchValue> flat;
          flat.reserve(vals.size() * ncols);
          for (size_t r = 0; r < vals.size(); ++r) {
            if (r) sql += ", ";
            sql += "(";
            for (size_t c = 0; c < ncols; ++c) {
              if (c) sql += ", ";
              sql += dst_meta.placeholder(r * ncols + c + 1);
            }
            sql += ")";
            for (size_t c = 0; c < ncols; ++c) flat.push_back(vals[r][c]);
          }
          std::vector<std::vector<DbSession::BatchValue>> one;
          one.push_back(std::move(flat));
          DbSession::BatchWriteResult r = dst_sess.execute_batch(sql, one, true);
          if (!r.ok) {
            fail_table("insert_failed", "写入失败: " + r.error);
            return false;
          }
          return true;
        };

        auto transform_value = [&](const TransferColumnSpec* cs, const std::string& sv,
                                   bool* is_null) -> std::string {
          if (sv == "\\N") { *is_null = true; return std::string(); }
          *is_null = false;
          std::string v = sv;
          if (!cs->mask_category.empty() && !v.empty())
            v = pseudonymize_value(cs->mask_category, tmpl.mask_salt, v);
          const std::string tt = lower_s(cs->target_type);
          if (tt == "date") {
            v = normalize_date_text(v);
          } else if (backend == "oracle" &&
                     (tt.rfind("timestamp", 0) == 0 || tt.rfind("datetime", 0) == 0)) {
            v = normalize_datetime_text(v);
          }
          return v;
        };
        auto make_values = [&](const std::vector<std::string>& row) {
          std::vector<DbSession::BatchValue> vals;
          vals.reserve(mapped.size());
          for (size_t c = 0; c < mapped.size(); ++c) {
            bool is_null = false;
            std::string v = transform_value(mapped[c], row[col_read_idx[c]], &is_null);
            if (is_null) vals.push_back(DbSession::BatchValue());
            else vals.push_back(DbSession::BatchValue(std::move(v)));
          }
          return vals;
        };
        auto oracle_ph = [&](size_t col_idx, size_t ord) -> std::string {
          const std::string ph = dst_meta.placeholder(ord);
          if (backend != "oracle") return ph;
          const std::string tt = lower_s(mapped[col_idx]->target_type);
          if (tt == "date") return "TO_DATE(" + ph + ",'YYYY-MM-DD')";
          if (tt.rfind("timestamp", 0) == 0)
            return "TO_TIMESTAMP(" + ph + ",'YYYY-MM-DD HH24:MI:SS.FF')";
          return ph;
        };
        auto row_key = [&](const std::vector<DbSession::BatchValue>& vals) -> std::string {
          std::string key;
          for (size_t k = 0; k < pk_mapped_idx.size(); ++k) {
            if (k) key.push_back('\x1f');
            const size_t c = pk_mapped_idx[k];
            if (vals[c].is_null) key += "<NULL>";
            else key += tf_canon_value(vals[c].text, mapped[c]->target_type);
          }
          return key;
        };
        auto pk_where = [&](const std::vector<DbSession::BatchValue>& vals) -> std::string {
          std::string cond;
          for (size_t k = 0; k < pk_mapped_idx.size(); ++k) {
            if (k) cond += " AND ";
            const size_t c = pk_mapped_idx[k];
            cond += dst_meta.quote_ident(mapped[c]->target_column) + " = " +
                    (vals[c].is_null ? std::string("NULL")
                                     : dst_meta.quote_literal(vals[c].text));
          }
          return cond;
        };
        auto fetch_existing_keys = [&](const std::vector<std::vector<DbSession::BatchValue>>& vals,
                                       std::set<std::string>* out) -> bool {
          out->clear();
          if (vals.empty()) return true;
          std::string cols, where;
          for (size_t k = 0; k < pk_mapped_idx.size(); ++k) {
            const size_t c = pk_mapped_idx[k];
            if (k) cols += ", ";
            cols += dst_meta.quote_ident(mapped[c]->target_column);
          }
          if (pk_mapped_idx.size() == 1) {
            const size_t c = pk_mapped_idx[0];
            where = dst_meta.quote_ident(mapped[c]->target_column) + " IN (";
            std::set<std::string> seen;
            bool first_lit = true;
            for (size_t r = 0; r < vals.size(); ++r) {
              if (vals[r][c].is_null) continue;
              if (!seen.insert(vals[r][c].text).second) continue;
              if (!first_lit) where += ", ";
              first_lit = false;
              where += dst_meta.quote_literal(vals[r][c].text);
            }
            where += ")";
            if (first_lit) return true;
          } else {
            bool first_row = true;
            for (size_t r = 0; r < vals.size(); ++r) {
              if (!first_row) where += " OR ";
              first_row = false;
              where += "(" + pk_where(vals[r]) + ")";
            }
          }
          if (where.empty()) return true;
          ResultSet rs = dst_sess.query("SELECT " + cols + " FROM " + tgt_q +
                                        " WHERE " + where);
          if (!rs.ok) {
            fail_table("conflict_read_failed", "读取目标已有主键失败: " + rs.error);
            return false;
          }
          for (size_t r = 0; r < rs.rows.size(); ++r) {
            std::string key;
            for (size_t k = 0; k < pk_mapped_idx.size(); ++k) {
              if (k) key.push_back('\x1f');
              const size_t c = pk_mapped_idx[k];
              std::string v = k < rs.rows[r].size() ? rs.rows[r][k] : std::string();
              if (v == "\\N") key += "<NULL>";
              else key += tf_canon_value(v, mapped[c]->target_type);
            }
            out->insert(key);
          }
          return true;
        };
        auto delete_rows_by_pk = [&](const std::vector<size_t>& idxs,
                                     const std::vector<std::vector<DbSession::BatchValue>>& vals) -> bool {
          if (idxs.empty()) return true;
          std::string sql = "DELETE FROM " + tgt_q + " WHERE ";
          for (size_t k = 0; k < pk_mapped_idx.size(); ++k) {
            if (k) sql += " AND ";
            const size_t c = pk_mapped_idx[k];
            sql += dst_meta.quote_ident(mapped[c]->target_column) + " = " +
                   oracle_ph(c, k + 1);
          }
          std::vector<std::vector<DbSession::BatchValue>> rows;
          rows.reserve(idxs.size());
          for (size_t i = 0; i < idxs.size(); ++i) {
            std::vector<DbSession::BatchValue> row;
            for (size_t k = 0; k < pk_mapped_idx.size(); ++k)
              row.push_back(vals[idxs[i]][pk_mapped_idx[k]]);
            rows.push_back(std::move(row));
          }
          DbSession::BatchWriteResult r = dst_sess.execute_batch(sql, rows, true);
          if (!r.ok) {
            fail_table("delete_failed", "删除冲突行失败: " + r.error);
            return false;
          }
          return true;
        };
        auto update_rows_by_pk = [&](const std::vector<size_t>& idxs,
                                     const std::vector<std::vector<DbSession::BatchValue>>& vals) -> bool {
          if (idxs.empty()) return true;
          std::vector<size_t> upd_cols;
          for (size_t c = 0; c < mapped.size(); ++c)
            if (std::find(pk_mapped_idx.begin(), pk_mapped_idx.end(), c) ==
                pk_mapped_idx.end())
              upd_cols.push_back(c);
          if (upd_cols.empty()) return true;
          std::string sql = "UPDATE " + tgt_q + " SET ";
          size_t ord = 0;
          for (size_t i = 0; i < upd_cols.size(); ++i) {
            if (i) sql += ", ";
            const size_t c = upd_cols[i];
            sql += dst_meta.quote_ident(mapped[c]->target_column) + " = " +
                   oracle_ph(c, ++ord);
          }
          sql += " WHERE ";
          for (size_t k = 0; k < pk_mapped_idx.size(); ++k) {
            if (k) sql += " AND ";
            const size_t c = pk_mapped_idx[k];
            sql += dst_meta.quote_ident(mapped[c]->target_column) + " = " +
                   oracle_ph(c, ++ord);
          }
          std::vector<std::vector<DbSession::BatchValue>> rows;
          rows.reserve(idxs.size());
          for (size_t i = 0; i < idxs.size(); ++i) {
            std::vector<DbSession::BatchValue> row;
            for (size_t q = 0; q < upd_cols.size(); ++q)
              row.push_back(vals[idxs[i]][upd_cols[q]]);
            for (size_t k = 0; k < pk_mapped_idx.size(); ++k)
              row.push_back(vals[idxs[i]][pk_mapped_idx[k]]);
            rows.push_back(std::move(row));
          }
          DbSession::BatchWriteResult r = dst_sess.execute_batch(sql, rows, true);
          if (!r.ok) {
            fail_table("update_failed", "更新冲突行失败: " + r.error);
            return false;
          }
          return true;
        };

        // 处理一批源行：按 chunk_cap 分块写入，每块成功后保存 checkpoint。
        auto process_rows = [&](const std::vector<std::vector<std::string>>& rows,
                                size_t pk_col_idx, bool keyset,
                                uint64_t* offset, std::string* last_pk) -> bool {
          for (size_t start = 0; start < rows.size(); start += chunk_cap) {
            if (canceled()) { table_cancelled = true; return true; }
            const size_t end = std::min(rows.size(), start + chunk_cap);
            std::vector<std::vector<DbSession::BatchValue>> vals;
            vals.reserve(end - start);
            for (size_t r = start; r < end; ++r) vals.push_back(make_values(rows[r]));
            uint64_t n_ins = 0, n_upd = 0, n_skip = 0, n_written = 0;
            if (conflict == "insert" || !table_ok) {
              if (!insert_chunk(vals)) return false;
              n_ins = vals.size();
              n_written = vals.size();
            } else if (!table_ok) {
              return false;
            } else {
              std::set<std::string> existing;
              if (!fetch_existing_keys(vals, &existing)) return false;
              if (conflict == "skip") {
                std::vector<std::vector<DbSession::BatchValue>> ins;
                for (size_t r = 0; r < vals.size(); ++r) {
                  if (existing.count(row_key(vals[r]))) ++n_skip;
                  else ins.push_back(vals[r]);
                }
                if (!ins.empty() && !insert_chunk(ins)) return false;
                n_ins = ins.size();
                n_written = n_ins;
              } else if (conflict == "upsert") {
                std::vector<std::vector<DbSession::BatchValue>> ins;
                std::vector<size_t> upd;
                for (size_t r = 0; r < vals.size(); ++r) {
                  if (existing.count(row_key(vals[r]))) upd.push_back(r);
                  else ins.push_back(vals[r]);
                }
                if (!upd.empty() && !update_rows_by_pk(upd, vals)) return false;
                if (!ins.empty() && !insert_chunk(ins)) return false;
                n_upd = upd.size();
                n_ins = ins.size();
                n_written = n_upd + n_ins;
              } else {  // replace
                std::vector<size_t> del;
                for (size_t r = 0; r < vals.size(); ++r)
                  if (existing.count(row_key(vals[r]))) del.push_back(r);
                if (!del.empty() && !delete_rows_by_pk(del, vals)) return false;
                if (!insert_chunk(vals)) return false;
                n_upd = del.size();
                n_ins = vals.size() - del.size();
                n_written = vals.size();
              }
            }
            tr.rows_read += (end - start);
            tr.rows_written += n_written;
            tr.rows_inserted += n_ins;
            tr.rows_updated += n_upd;
            tr.rows_skipped += n_skip;
            cp.rows_read = tr.rows_read;
            cp.rows_written = tr.rows_written;
            if (keyset && pk_col_idx < rows[end - 1].size()) {
              cp.has_last_pk = true;
              cp.last_pk = rows[end - 1][pk_col_idx];
              if (last_pk) *last_pk = cp.last_pk;
            } else if (!keyset && offset) {
              cp.offset = *offset + (end - start);
              *offset = cp.offset;
            }
            report_progress(ts.source_table, ti, tr.rows_read, tr.rows_written, false);
          }
          return true;
        };

        if (single_pk_idx >= 0) {
          std::string last_pk = cp.has_last_pk ? cp.last_pk : std::string();
          bool first = !cp.has_last_pk;
          for (;;) {
            if (canceled()) { table_cancelled = true; break; }
            if (tmpl.max_rows > 0 && tr.rows_read >= tmpl.max_rows) break;
            size_t fetch = batch_rows;
            if (tmpl.max_rows > 0)
              fetch = static_cast<size_t>(std::min<uint64_t>(fetch, tmpl.max_rows - tr.rows_read));
            if (fetch == 0) break;
            std::string cond = where_base;
            if (!first) {
              std::string pk_cond = src_meta.quote_ident(pk_src[0]) + " > " +
                                    src_meta.quote_literal(last_pk);
              if (!cond.empty()) cond += " AND (" + pk_cond + ")";
              else cond = pk_cond;
            }
            const std::string w = cond.empty() ? std::string() : (" WHERE " + cond);
            std::ostringstream q;
            if (src_be == "oracle") {
              q << "SELECT * FROM (SELECT " << build_select_cols() << " FROM " << from_sql
                << w << " ORDER BY " << src_meta.quote_ident(pk_src[0])
                << ") WHERE ROWNUM <= " << fetch;
            } else if (src_be == "sqlserver") {
              q << "SELECT TOP " << fetch << " " << build_select_cols() << " FROM "
                << from_sql << w << " ORDER BY " << src_meta.quote_ident(pk_src[0]);
            } else {
              q << "SELECT " << build_select_cols() << " FROM " << from_sql << w
                << " ORDER BY " << src_meta.quote_ident(pk_src[0]) << " LIMIT " << fetch;
            }
            ResultSet rs = src_sess.query(q.str());
            if (!rs.ok) {
              fail_table("read_failed", "读源表失败: " + rs.error);
              break;
            }
            if (rs.rows.empty()) break;
            if (!process_rows(rs.rows, static_cast<size_t>(single_pk_idx), true,
                              nullptr, &last_pk))
              break;
            if (table_cancelled) break;
            if (rs.rows.size() < fetch) break;
            first = false;
          }
        } else {
          std::string order;
          if (!pk_src.empty()) {
            for (size_t i = 0; i < pk_src.size(); ++i) {
              if (i) order += ", ";
              order += src_meta.quote_ident(pk_src[i]);
            }
          } else {
            order = src_meta.quote_ident(read_cols[0]);
          }
          std::string base = "SELECT " + build_select_cols() + " FROM " + from_sql;
          if (!where_base.empty()) base += " WHERE " + where_base;
          base += " ORDER BY " + order;
          uint64_t offset = cp.offset;
          for (;;) {
            if (canceled()) { table_cancelled = true; break; }
            if (tmpl.max_rows > 0 && tr.rows_read >= tmpl.max_rows) break;
            size_t fetch = batch_rows;
            if (tmpl.max_rows > 0)
              fetch = static_cast<size_t>(std::min<uint64_t>(fetch, tmpl.max_rows - tr.rows_read));
            if (fetch == 0) break;
            PagingSql page;
            std::string perr;
            if (!build_page_sql(src_kind, base, {}, offset, fetch, &page, &perr)) {
              fail_table("read_failed", "生成分页 SQL 失败: " + perr);
              break;
            }
            ResultSet rs = src_sess.query(page.sql, page.params);
            if (!rs.ok) {
              fail_table("read_failed", "读源表失败: " + rs.error);
              break;
            }
            if (src_kind == DbKind::Oracle) strip_oracle_page_helper(&rs);
            if (rs.rows.empty()) break;
            if (!process_rows(rs.rows, 0, false, &offset, nullptr)) break;
            if (table_cancelled) break;
            if (rs.rows.size() < fetch) break;
          }
        }
      }
    }

    if (table_cancelled) {
      tr.ok = false;
      tr.code = "cancelled";
      tr.error = "传输任务已取消";
      tr.elapsed_ms = now_ms() - tt0;
      rep.tables.push_back(tr);
      rep.cancelled = true;
      break;
    }

    // 3) 校验 COUNT
    if (table_ok && include_data && verify) {
      ResultSet cr = dst_sess.query("SELECT COUNT(*) FROM " +
                                    qtable(backend, dst_meta, tmpl.target_schema,
                                           ts.target_table));
      if (cr.ok && !cr.rows.empty() && !cr.rows[0].empty()) {
        tr.target_count = std::strtoull(cr.rows[0][0].c_str(), nullptr, 10);
        tr.source_count = tr.rows_read;
        if (tr.created_table || tr.truncated) {
          tr.verified = (tr.target_count == tr.rows_written);
        } else {
          tr.verified = (tr.target_count >= tr.rows_written);
        }
        if (!tr.verified) {
          fail_table("verify_failed",
                     "COUNT 校验不一致: 源读取 " + std::to_string(tr.rows_read) +
                     "，写入 " + std::to_string(tr.rows_written) +
                     "，目标总数 " + std::to_string(tr.target_count));
        }
      } else {
        tr.verify_skipped = true;
      }
    } else if (table_ok && include_data && !verify) {
      tr.verify_skipped = true;
    }

    // 3b) 内容级抽样校验（默认关闭；verify_content=true 时启用）
    if (table_ok && include_data && tmpl.verify_content) {
      const size_t sample_n = tmpl.verify_sample_rows ? tmpl.verify_sample_rows : 20;
      {
        std::vector<ColumnInfo> svcols;
        std::string verr;
        if (!src_meta.list_columns(tmpl.source_schema, ts.source_table, &svcols, &verr)) {
          tr.content_verify_skipped = true;
        } else {
          const std::string tgt_q_ci =
              qtable(backend, dst_meta, tmpl.target_schema, ts.target_table);
          const std::string from_sql_ci =
              src_meta.quote_ident(tmpl.source_schema) + "." +
              src_meta.quote_ident(ts.source_table);
          std::vector<std::string> pk_src;
          for (size_t i = 0; i < svcols.size(); ++i)
            if (svcols[i].column_key == "PRI") pk_src.push_back(svcols[i].name);
          if (pk_src.empty()) {
            tr.content_verify_skipped = true;
            tr.content_detail = "无主键，跳过内容抽样校验";
          } else {
          auto transform_value = [&](const TransferColumnSpec* cs,
                                     const std::string& sv,
                                     bool* is_null) -> std::string {
            if (sv == "\\N") { *is_null = true; return std::string(); }
            *is_null = false;
            std::string v = sv;
            if (!cs->mask_category.empty() && !v.empty())
              v = pseudonymize_value(cs->mask_category, tmpl.mask_salt, v);
            const std::string tt = lower_s(cs->target_type);
            if (tt == "date") {
              v = normalize_date_text(v);
            } else if (backend == "oracle" &&
                       (tt.rfind("timestamp", 0) == 0 ||
                        tt.rfind("datetime", 0) == 0)) {
              v = normalize_datetime_text(v);
            }
            return v;
          };
          // 选源端样本（按源主键排序；sorted columns 顺序 = mapped 顺序）
          std::string scols_q;
          for (size_t c = 0; c < mapped.size(); ++c) {
            if (c) scols_q += ", ";
            scols_q += src_meta.quote_ident(mapped[c]->source_column);
          }
          std::string ord_src;
          for (size_t k = 0; k < pk_src.size(); ++k) {
            if (k) ord_src += ", ";
            ord_src += src_meta.quote_ident(pk_src[k]);
          }
          std::string where_s = tmpl.where.empty() ? std::string()
                                                    : (" WHERE (" + tmpl.where + ")");
          std::ostringstream sq;
          if (src_be == "sqlserver") sq << "SELECT TOP " << sample_n << " ";
          else sq << "SELECT ";
          sq << scols_q << " FROM " << from_sql_ci << where_s << " ORDER BY " << ord_src;
          if (src_be == "oracle") sq << " FETCH FIRST " << sample_n << " ROWS ONLY";
          else if (src_be != "sqlserver") sq << " LIMIT " << sample_n;
          ResultSet srs = src_sess.query(sq.str());
          if (!srs.ok) {
            tr.content_verify_skipped = true;
            tr.content_detail = "读取源样本失败: " + srs.error;
          } else if (srs.rows.empty()) {
            tr.content_verified = true;
            tr.content_rows_checked = 0;
          } else {
            // 找源 pk 在 mapped 中下标（即样本行下标）
            std::vector<size_t> pk_midxs;
            bool pk_ok = true;
            for (size_t k = 0; k < pk_src.size(); ++k) {
              bool found = false;
              for (size_t c = 0; c < mapped.size(); ++c)
                if (ieq(mapped[c]->source_column, pk_src[k])) {
                  pk_midxs.push_back(c);
                  found = true;
                  break;
                }
              if (!found) { pk_ok = false; break; }
            }
            if (!pk_ok) {
              tr.content_verify_skipped = true;
              tr.content_detail = "主键列未映射，跳过内容抽样校验";
            } else {
              struct SrcRow { std::vector<bool> is_null;
                              std::vector<std::string> canon; };
              std::map<std::string, SrcRow> srows;
              for (size_t r = 0; r < srs.rows.size(); ++r) {
                SrcRow sr;
                sr.is_null.assign(mapped.size(), false);
                sr.canon.assign(mapped.size(), std::string());
                for (size_t c = 0; c < mapped.size(); ++c) {
                  bool isnull = false;
                  std::string v = transform_value(mapped[c], srs.rows[r][c], &isnull);
                  sr.is_null[c] = isnull;
                  if (!isnull) sr.canon[c] = tf_canon_value(v, mapped[c]->target_type);
                }
                std::string key;
                for (size_t k = 0; k < pk_midxs.size(); ++k) {
                  if (k) key.push_back('\x1f');
                  key += sr.is_null[pk_midxs[k]] ? "<NULL>" : sr.canon[pk_midxs[k]];
                }
                srows[key] = std::move(sr);
              }
              // 目标端按主键 IN/OR 查询相同样本
              std::string tcols_q;
              for (size_t c = 0; c < mapped.size(); ++c) {
                if (c) tcols_q += ", ";
                tcols_q += dst_meta.quote_ident(mapped[c]->target_column);
              }
              std::string pkcond;
              if (pk_midxs.size() == 1) {
                const size_t c = pk_midxs[0];
                pkcond = dst_meta.quote_ident(mapped[c]->target_column) + " IN (";
                for (size_t r = 0; r < srs.rows.size(); ++r) {
                  if (r) pkcond += ", ";
                  bool isnull = false;
                  std::string v = transform_value(
                      mapped[c], srs.rows[r][c], &isnull);
                  pkcond += dst_meta.quote_literal(v);
                }
                pkcond += ")";
              } else {
                for (size_t r = 0; r < srs.rows.size(); ++r) {
                  if (r) pkcond += " OR ";
                  pkcond += "(";
                  for (size_t k = 0; k < pk_midxs.size(); ++k) {
                    if (k) pkcond += " AND ";
                    bool isnull = false;
                    std::string v = transform_value(
                        mapped[pk_midxs[k]], srs.rows[r][pk_midxs[k]], &isnull);
                    pkcond += dst_meta.quote_ident(mapped[pk_midxs[k]]->target_column) +
                              " = " + dst_meta.quote_literal(v);
                  }
                  pkcond += ")";
                }
              }
              ResultSet trs = dst_sess.query("SELECT " + tcols_q + " FROM " + tgt_q_ci +
                                             " WHERE " + pkcond);
              if (!trs.ok) {
                tr.content_verify_skipped = true;
                tr.content_detail = "读取目标样本失败: " + trs.error;
              } else {
                std::map<std::string, std::vector<std::pair<bool, std::string>>> trows;
                for (size_t r = 0; r < trs.rows.size(); ++r) {
                  std::vector<std::pair<bool, std::string>> tv(mapped.size());
                  for (size_t c = 0; c < mapped.size(); ++c) {
                    bool isnull = (c >= trs.rows[r].size() ||
                                   trs.rows[r][c] == "\\N");
                    tv[c].first = isnull;
                    if (!isnull)
                      tv[c].second = tf_canon_value(trs.rows[r][c],
                                                    mapped[c]->target_type);
                  }
                  std::string key;
                  for (size_t k = 0; k < pk_midxs.size(); ++k) {
                    if (k) key.push_back('\x1f');
                    key += tv[pk_midxs[k]].first ? "<NULL>"
                                                 : tv[pk_midxs[k]].second;
                  }
                  trows[key] = std::move(tv);
                }
                uint64_t mism = 0, checked = 0;
                std::string first_detail;
                for (auto it = srows.begin(); it != srows.end(); ++it) {
                  const auto& key = it->first;
                  const SrcRow& sr = it->second;
                  ++checked;
                  auto tit = trows.find(key);
                  if (tit == trows.end()) {
                    ++mism;
                    if (first_detail.empty())
                      first_detail = "目标缺少样本行 key=" + key;
                    continue;
                  }
                  for (size_t c = 0; c < mapped.size(); ++c) {
                    const bool s_null = sr.is_null[c];
                    const bool t_null = tit->second[c].first;
                    bool same = (s_null == t_null);
                    if (same && !s_null)
                      same = (sr.canon[c] == tit->second[c].second);
                    if (!same) {
                      ++mism;
                      if (first_detail.empty()) {
                        first_detail = "列 " + mapped[c]->target_column +
                                       " 不一致 key=" + key + " src=" +
                                       (s_null ? "NULL" : sr.canon[c].substr(0, 60)) +
                                       " dst=" +
                                       (t_null ? "NULL"
                                               : tit->second[c].second.substr(0, 60));
                      }
                      break;
                    }
                  }
                }
                tr.content_verified = (mism == 0);
                tr.content_rows_checked = checked;
                tr.content_mismatches = mism;
                tr.content_detail = first_detail;
                if (mism > 0) {
                  fail_table("verify_content_failed",
                             "内容抽样校验不一致: " + first_detail);
                }
              }
            }
          }
        }
      }
      }
    }

    tr.ok = table_ok;
    tr.elapsed_ms = now_ms() - tt0;
    if (tr.ok) {
      cp.done = true;
      cp.rows_read = tr.rows_read;
      cp.rows_written = tr.rows_written;
      ++tables_done;
      ++rep.tables_ok;
      rep.rows_read += tr.rows_read;
      rep.rows_written += tr.rows_written;
      rep.rows_inserted += tr.rows_inserted;
      rep.rows_updated += tr.rows_updated;
      rep.rows_skipped += tr.rows_skipped;
      report_progress(ts.source_table, ti, 0, 0, true);
    } else {
      report_progress(ts.source_table, ti, 0, 0, false);
    }
    rep.tables.push_back(tr);
    if (!table_ok && !continue_on_error) break;
  }

  if (ddl_out) *ddl_out = ddl_script.str();
  if (rep.cancelled) {
    rep.ok = false;
    rep.code = "cancelled";
    rep.error = "传输任务已取消，可调用 /api/transfer/resume 断点续传";
  } else {
    rep.ok = rep.failures.empty();
    if (!rep.ok) {
      rep.code = rep.tables.empty() ? "failed" : rep.tables.back().code;
      rep.error = rep.failures.empty() ? "传输失败" : rep.failures[0];
    }
  }
  rep.elapsed_ms = now_ms() - t_start;
  return rep;
}

// ==================== TransferTemplate JSON 序列化 ====================

namespace {
std::string tj_str(const nlohmann::json& j, const char* k, const std::string& def = "") {
  auto it = j.find(k);
  return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
}
bool tj_bool(const nlohmann::json& j, const char* k, bool def) {
  auto it = j.find(k);
  return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
}
long long tj_num(const nlohmann::json& j, const char* k, long long def) {
  auto it = j.find(k);
  if (it != j.end() && it->is_number()) {
    if (it->is_number_unsigned()) return static_cast<long long>(it->get<unsigned long long>());
    return static_cast<long long>(it->get<double>());
  }
  return def;
}
}

std::string transfer_template_serialize(const TransferTemplate& t) {
  nlohmann::json j;
  j["source_schema"] = t.source_schema;
  j["target_schema"] = t.target_schema;
  j["source_backend"] = t.source_backend;
  j["target_backend"] = t.target_backend;
  j["include_structure"] = t.include_structure;
  j["include_data"] = t.include_data;
  j["auto_map"] = t.auto_map;
  j["create_tables"] = t.create_tables;
  j["truncate"] = t.truncate;
  j["mask_enabled"] = t.mask_enabled;
  j["mask_salt"] = t.mask_salt;
  j["conflict"] = t.conflict;
  j["verify_content"] = t.verify_content;
  j["verify_sample_rows"] = t.verify_sample_rows;
  j["where"] = t.where;
  j["max_rows"] = t.max_rows;
  j["batch_rows"] = t.batch_rows;
  j["warnings"] = t.warnings;
  nlohmann::json arr = nlohmann::json::array();
  for (size_t i = 0; i < t.tables.size(); ++i) {
    const TransferTableSpec& s = t.tables[i];
    nlohmann::json tj;
    tj["source_table"] = s.source_table;
    tj["target_table"] = s.target_table;
    tj["target_exists"] = s.target_exists;
    tj["create_table"] = s.create_table;
    tj["rows_estimate"] = s.rows_estimate;
    tj["primary_key"] = s.primary_key;
    tj["warnings"] = s.warnings;
    tj["unmapped_source"] = s.unmapped_source;
    tj["unmapped_target"] = s.unmapped_target;
    tj["create_ddl"] = s.create_ddl;
    nlohmann::json cols = nlohmann::json::array();
    for (size_t c = 0; c < s.columns.size(); ++c) {
      const TransferColumnSpec& cs = s.columns[c];
      cols.push_back({{"source_column", cs.source_column},
                      {"target_column", cs.target_column},
                      {"source_type", cs.source_type},
                      {"target_type", cs.target_type},
                      {"auto_mapped", cs.auto_mapped},
                      {"mask_category", cs.mask_category}});
    }
    tj["columns"] = std::move(cols);
    arr.push_back(std::move(tj));
  }
  j["tables"] = std::move(arr);
  return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool transfer_template_deserialize(const std::string& json, TransferTemplate* t,
                                   std::string* err) {
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(json);
  } catch (const std::exception& e) {
    if (err) *err = std::string("JSON 解析失败: ") + e.what();
    return false;
  }
  if (!j.is_object()) {
    if (err) *err = "模板必须是 JSON 对象";
    return false;
  }
  t->source_schema = tj_str(j, "source_schema");
  t->target_schema = tj_str(j, "target_schema");
  t->source_backend = tj_str(j, "source_backend");
  t->target_backend = tj_str(j, "target_backend");
  t->include_structure = tj_bool(j, "include_structure", true);
  t->include_data = tj_bool(j, "include_data", true);
  t->auto_map = tj_bool(j, "auto_map", true);
  t->create_tables = tj_bool(j, "create_tables", true);
  t->truncate = tj_bool(j, "truncate", false);
  t->mask_enabled = tj_bool(j, "mask_enabled", false);
  t->mask_salt = tj_str(j, "mask_salt", "uvcat-transfer");
  t->conflict = tj_str(j, "conflict", "insert");
  t->verify_content = tj_bool(j, "verify_content", false);
  t->verify_sample_rows = static_cast<size_t>(std::max<long long>(
      1, std::min<long long>(10000, tj_num(j, "verify_sample_rows", 20))));
  t->where = tj_str(j, "where");
  if (t->where.find(';') != std::string::npos) {
    if (err) *err = "where 不能包含分号";
    return false;
  }
  t->max_rows = static_cast<uint64_t>(std::max<long long>(0, tj_num(j, "max_rows", 0)));
  t->batch_rows = static_cast<size_t>(std::max<long long>(
      1, std::min<long long>(10000, tj_num(j, "batch_rows", 1000))));
  auto tit = j.find("tables");
  if (tit == j.end() || !tit->is_array()) {
    if (err) *err = "tables 必须是数组";
    return false;
  }
  t->tables.clear();
  for (auto it = tit->begin(); it != tit->end(); ++it) {
    if (!it->is_object()) continue;
    TransferTableSpec s;
    s.source_table = tj_str(*it, "source_table");
    s.target_table = tj_str(*it, "target_table", s.source_table);
    if (s.source_table.empty()) {
      if (err) *err = "表映射缺少 source_table";
      return false;
    }
    s.target_exists = tj_bool(*it, "target_exists", false);
    s.create_table = tj_bool(*it, "create_table", !s.target_exists);
    s.rows_estimate = static_cast<uint64_t>(std::max<long long>(0, tj_num(*it, "rows_estimate", 0)));
    auto cit = it->find("columns");
    if (cit != it->end() && cit->is_array()) {
      for (auto ci = cit->begin(); ci != cit->end(); ++ci) {
        if (!ci->is_object()) continue;
        TransferColumnSpec cs;
        cs.source_column = tj_str(*ci, "source_column");
        cs.target_column = tj_str(*ci, "target_column");
        cs.source_type = tj_str(*ci, "source_type");
        cs.target_type = tj_str(*ci, "target_type");
        cs.auto_mapped = tj_bool(*ci, "auto_mapped", true);
        cs.mask_category = tj_str(*ci, "mask_category");
        if (cs.source_column.empty()) continue;
        if (cs.target_column.empty()) cs.target_column = cs.source_column;
        s.columns.push_back(std::move(cs));
      }
    }
    auto pit = it->find("primary_key");
    if (pit != it->end() && pit->is_array())
      for (auto pi = pit->begin(); pi != pit->end(); ++pi)
        if (pi->is_string()) s.primary_key.push_back(pi->get<std::string>());
    auto ws = it->find("warnings");
    if (ws != it->end() && ws->is_array())
      for (auto wi = ws->begin(); wi != ws->end(); ++wi)
        if (wi->is_string()) s.warnings.push_back(wi->get<std::string>());
    t->tables.push_back(std::move(s));
  }
  return true;
}

}  // namespace uvcat

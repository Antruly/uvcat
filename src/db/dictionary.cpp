/**
 * 数据字典实现 —— 见 include/uvcat/db/dictionary.h。
 *
 * 先通过 MetadataProvider 把整个 schema 的对象（表/视图/列/索引/外键/
 * 存储过程/触发器）收集到内存模型，再渲染成 Markdown 或 HTML。这样两种
 * 输出共享同一份数据与转义逻辑，不会各写一套分页截断之类的差异。
 */
#include "uvcat/db/dictionary.h"

#include <chrono>
#include <map>
#include <ctime>
#include <sstream>

#include <nlohmann/json.hpp>

namespace uvcat {

namespace {

struct TableDoc {
  TableInfo info;
  std::vector<ColumnInfo> columns;
  std::vector<IndexInfo> indexes;
  std::vector<ForeignKeyInfo> fks;
  std::string cols_err;
  std::string idx_err;
  std::string fk_err;
};

struct ViewDoc {
  ViewInfo info;
  std::vector<ColumnInfo> columns;
  std::string cols_err;
};

struct DocModel {
  DbKind kind = DbKind::MySQL;
  std::string schema;
  std::string generated_at;
  std::vector<TableDoc> tables;
  std::vector<ViewDoc> views;
  std::vector<RoutineInfo> routines;
  std::vector<TriggerInfo> triggers;
  std::string views_err;
  std::string routines_err;
  std::string triggers_err;
  bool include_views = true;
  bool include_routines = true;
  bool include_triggers = true;
  bool include_indexes = true;
  bool include_foreign_keys = true;
  size_t column_count = 0;
  size_t index_count = 0;
  size_t fk_count = 0;
};

std::string now_string() {
  std::time_t t = std::time(nullptr);
  std::tm tm{};
  localtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  return buf;
}

/// Markdown 表格单元格：转义竖线、把换行压成空格。
std::string md_cell(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '|') out += "\\|";
    else if (c == '\r') continue;
    else if (c == '\n') out += ' ';
    else out += c;
  }
  return out;
}

/// 代码块围栏：内容里若含 ``` 则用更长的围栏，避免提前闭合。
std::string md_fence(const std::string& text) {
  std::string fence = "```";
  while (text.find(fence) != std::string::npos) fence += "`";
  return fence;
}

std::string html_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out += c; break;
    }
  }
  return out;
}

std::string yn(bool b) { return b ? "是" : "否"; }

std::string nullable_text(const std::string& v) {
  if (v == "YES" || v == "yes" || v == "Y") return "是";
  if (v == "NO" || v == "no" || v == "N") return "否";
  return v;
}

// ---------------- Markdown ----------------

void md_columns(std::ostringstream& o, const std::vector<ColumnInfo>& cols,
                const std::string& err, const char* heading) {
  if (!heading) heading = "列";
  o << "#### " << heading << "\n\n";
  if (!err.empty()) {
    o << "> 列信息获取失败: " << md_cell(err) << "\n\n";
    return;
  }
  if (cols.empty()) {
    o << "（无列）\n\n";
    return;
  }
  o << "| # | 列名 | 数据类型 | 列类型 | 可空 | 键 | 默认值 | 额外 | 注释 |\n";
  o << "|---:|---|---|---|---|---|---|---|---|\n";
  for (const auto& c : cols) {
    o << "| " << c.ordinal
      << " | " << md_cell(c.name)
      << " | " << md_cell(c.data_type)
      << " | " << md_cell(c.column_type)
      << " | " << md_cell(nullable_text(c.is_nullable))
      << " | " << md_cell(c.column_key)
      << " | " << md_cell(c.column_default)
      << " | " << md_cell(c.extra)
      << " | " << md_cell(c.comment) << " |\n";
  }
  o << "\n";
}

std::string render_markdown(const DocModel& m) {
  std::ostringstream o;
  o << "# 数据字典 · " << m.schema << "\n\n";
  o << "- **数据库类型**: " << to_string(m.kind) << "\n";
  o << "- **Schema**: " << m.schema << "\n";
  o << "- **生成时间**: " << m.generated_at << "\n";
  o << "- **表**: " << m.tables.size()
    << " · **视图**: " << m.views.size()
    << " · **存储过程/函数**: " << m.routines.size()
    << " · **触发器**: " << m.triggers.size() << "\n";
  o << "- **列**: " << m.column_count
    << " · **索引**: " << m.index_count
    << " · **外键**: " << m.fk_count << "\n\n";

  if (!m.tables.empty() || !m.views.empty()) {
    o << "## 目录\n\n";
    if (!m.tables.empty()) {
      o << "### 表\n\n";
      for (const auto& t : m.tables) o << "- " << t.info.name << "\n";
      o << "\n";
    }
    if (!m.views.empty()) {
      o << "### 视图\n\n";
      for (const auto& v : m.views) o << "- " << v.info.name << "\n";
      o << "\n";
    }
  }

  if (!m.tables.empty()) {
    o << "## 表\n\n";
    for (const auto& t : m.tables) {
      o << "### " << t.info.name << "\n\n";
      o << "- **类型**: " << (t.info.type.empty() ? "BASE TABLE" : t.info.type) << "\n";
      if (!t.info.engine.empty()) o << "- **引擎**: " << md_cell(t.info.engine) << "\n";
      if (!t.info.collation.empty())
        o << "- **排序规则**: " << md_cell(t.info.collation) << "\n";
      o << "- **估算行数**: " << t.info.rows_estimate << "\n";
      if (t.info.data_length || t.info.index_length) {
        o << "- **数据大小**: " << t.info.data_length
          << " 字节 · **索引大小**: " << t.info.index_length << " 字节\n";
      }
      if (!t.info.comment.empty())
        o << "- **注释**: " << md_cell(t.info.comment) << "\n";
      o << "\n";

      md_columns(o, t.columns, t.cols_err, "列");

      if (m.include_indexes) {
        o << "#### 索引\n\n";
        if (!t.idx_err.empty()) {
          o << "> 索引信息获取失败: " << md_cell(t.idx_err) << "\n\n";
        } else if (t.indexes.empty()) {
          o << "（无索引）\n\n";
        } else {
          o << "| 索引名 | 唯一 | 列 | 序号 | 类型 |\n";
          o << "|---|---|---|---:|---|\n";
          for (const auto& ix : t.indexes) {
            o << "| " << md_cell(ix.name)
              << " | " << yn(ix.unique)
              << " | " << md_cell(ix.column)
              << " | " << ix.seq
              << " | " << md_cell(ix.index_type) << " |\n";
          }
          o << "\n";
        }
      }

      if (m.include_foreign_keys) {
        o << "#### 外键\n\n";
        if (!t.fk_err.empty()) {
          o << "> 外键信息获取失败: " << md_cell(t.fk_err) << "\n\n";
        } else if (t.fks.empty()) {
          o << "（无外键）\n\n";
        } else {
          o << "| 约束名 | 列 | 引用 Schema | 引用表 | 引用列 | ON UPDATE | ON DELETE |\n";
          o << "|---|---|---|---|---|---|---|\n";
          for (const auto& fk : t.fks) {
            o << "| " << md_cell(fk.name)
              << " | " << md_cell(fk.column)
              << " | " << md_cell(fk.ref_schema)
              << " | " << md_cell(fk.ref_table)
              << " | " << md_cell(fk.ref_column)
              << " | " << md_cell(fk.on_update)
              << " | " << md_cell(fk.on_delete) << " |\n";
          }
          o << "\n";
        }
      }
    }
  }

  if (m.include_views) {
    o << "## 视图\n\n";
    if (!m.views_err.empty()) {
      o << "> 视图列表获取失败: " << md_cell(m.views_err) << "\n\n";
    } else if (m.views.empty()) {
      o << "（无视图）\n\n";
    } else {
      for (const auto& v : m.views) {
        o << "### " << v.info.name << "\n\n";
        if (!v.info.is_updatable.empty())
          o << "- **可更新**: " << md_cell(v.info.is_updatable) << "\n";
        o << "\n";
        md_columns(o, v.columns, v.cols_err, "列");
        if (!v.info.definition.empty()) {
          o << "#### 定义\n\n";
          const std::string fence = md_fence(v.info.definition);
          o << fence << "sql\n" << v.info.definition;
          if (!v.info.definition.empty() && v.info.definition.back() != '\n')
            o << "\n";
          o << fence << "\n\n";
        }
      }
    }
  }

  if (m.include_routines) {
    o << "## 存储过程与函数\n\n";
    if (!m.routines_err.empty()) {
      o << "> 存储过程/函数列表获取失败: " << md_cell(m.routines_err) << "\n\n";
    } else if (m.routines.empty()) {
      o << "（无存储过程或函数）\n\n";
    } else {
      for (const auto& r : m.routines) {
        o << "### " << r.name << "\n\n";
        if (!r.type.empty()) o << "- **类型**: " << md_cell(r.type) << "\n";
        if (!r.signature.empty())
          o << "- **签名**: " << md_cell(r.signature) << "\n";
        o << "\n";
        if (!r.ddl.empty()) {
          const std::string fence = md_fence(r.ddl);
          o << fence << "sql\n" << r.ddl;
          if (r.ddl.back() != '\n') o << "\n";
          o << fence << "\n\n";
        }
      }
    }
  }

  if (m.include_triggers) {
    o << "## 触发器\n\n";
    if (!m.triggers_err.empty()) {
      o << "> 触发器列表获取失败: " << md_cell(m.triggers_err) << "\n\n";
    } else if (m.triggers.empty()) {
      o << "（无触发器）\n\n";
    } else {
      for (const auto& t : m.triggers) {
        o << "### " << t.name << "\n\n";
        if (!t.timing.empty()) o << "- **时机**: " << md_cell(t.timing) << "\n";
        if (!t.event.empty()) o << "- **事件**: " << md_cell(t.event) << "\n";
        if (!t.table.empty()) o << "- **表**: " << md_cell(t.table) << "\n";
        o << "\n";
        if (!t.statement.empty()) {
          const std::string fence = md_fence(t.statement);
          o << fence << "sql\n" << t.statement;
          if (t.statement.back() != '\n') o << "\n";
          o << fence << "\n\n";
        }
      }
    }
  }
  return o.str();
}

// ---------------- HTML ----------------

void html_columns(std::ostringstream& o, const std::vector<ColumnInfo>& cols,
                  const std::string& err, const char* heading) {
  o << "<h4>" << html_escape(heading) << "</h4>\n";
  if (!err.empty()) {
    o << "<p class=\"note\">列信息获取失败: " << html_escape(err) << "</p>\n";
    return;
  }
  if (cols.empty()) {
    o << "<p class=\"note\">（无列）</p>\n";
    return;
  }
  o << "<table><thead><tr>"
       "<th>#</th><th>列名</th><th>数据类型</th><th>列类型</th>"
       "<th>可空</th><th>键</th><th>默认值</th><th>额外</th><th>注释</th>"
       "</tr></thead><tbody>\n";
  for (const auto& c : cols) {
    o << "<tr><td class=\"num\">" << c.ordinal
      << "</td><td class=\"mono\">" << html_escape(c.name)
      << "</td><td>" << html_escape(c.data_type)
      << "</td><td>" << html_escape(c.column_type)
      << "</td><td>" << html_escape(nullable_text(c.is_nullable))
      << "</td><td>" << html_escape(c.column_key)
      << "</td><td>" << html_escape(c.column_default)
      << "</td><td>" << html_escape(c.extra)
      << "</td><td>" << html_escape(c.comment) << "</td></tr>\n";
  }
  o << "</tbody></table>\n";
}

std::string render_html(const DocModel& m) {
  std::ostringstream o;
  o << "<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n"
       "<meta charset=\"utf-8\">\n"
       "<title>数据字典 · " << html_escape(m.schema) << "</title>\n"
       "<style>\n"
       "body{font-family:-apple-system,'Segoe UI','PingFang SC',sans-serif;"
       "margin:32px auto;max-width:1080px;padding:0 20px;color:#1f2328;"
       "line-height:1.55;}\n"
       "h1{font-size:26px;border-bottom:2px solid #d0d7de;padding-bottom:8px;}\n"
       "h2{font-size:21px;margin-top:36px;border-bottom:1px solid #d0d7de;"
       "padding-bottom:4px;}\n"
       "h3{font-size:17px;margin-top:26px;}\n"
       "h4{font-size:14px;margin:16px 0 6px;color:#57606a;}\n"
       "table{border-collapse:collapse;width:100%;margin:8px 0 14px;"
       "font-size:13px;}\n"
       "th,td{border:1px solid #d0d7de;padding:5px 8px;text-align:left;"
       "vertical-align:top;}\n"
       "th{background:#f6f8fa;}\n"
       "tr:nth-child(even) td{background:#fbfcfd;}\n"
       "td.num{text-align:right;}\n"
       ".mono,pre,code{font-family:ui-monospace,'SFMono-Regular',Menlo,"
       "Consolas,monospace;}\n"
       "pre{background:#f6f8fa;border:1px solid #d0d7de;border-radius:6px;"
       "padding:10px;overflow:auto;font-size:12px;white-space:pre-wrap;}\n"
       ".meta{color:#57606a;font-size:13px;margin:4px 0 12px;}\n"
       ".note{color:#9a6700;}\n"
       "nav.toc{background:#f6f8fa;border:1px solid #d0d7de;border-radius:6px;"
       "padding:10px 16px;}\n"
       "nav.toc ul{margin:4px 0;padding-left:20px;}\n"
       "</style>\n</head>\n<body>\n";
  o << "<h1>数据字典 · " << html_escape(m.schema) << "</h1>\n";
  o << "<p class=\"meta\">数据库类型: " << html_escape(to_string(m.kind))
    << " ｜ Schema: " << html_escape(m.schema)
    << " ｜ 生成时间: " << html_escape(m.generated_at)
    << " ｜ 表 " << m.tables.size()
    << " · 视图 " << m.views.size()
    << " · 存储过程/函数 " << m.routines.size()
    << " · 触发器 " << m.triggers.size()
    << " · 列 " << m.column_count
    << " · 索引 " << m.index_count
    << " · 外键 " << m.fk_count << "</p>\n";

  if (!m.tables.empty() || !m.views.empty()) {
    o << "<nav class=\"toc\"><strong>目录</strong><ul>\n";
    if (!m.tables.empty()) {
      o << "<li>表<ul>\n";
      size_t n = 0;
      for (const auto& t : m.tables) {
        o << "<li><a href=\"#t" << n++ << "\">"
          << html_escape(t.info.name) << "</a></li>\n";
      }
      o << "</ul></li>\n";
    }
    if (!m.views.empty()) {
      o << "<li>视图<ul>\n";
      size_t n = 0;
      for (const auto& v : m.views) {
        o << "<li><a href=\"#v" << n++ << "\">"
          << html_escape(v.info.name) << "</a></li>\n";
      }
      o << "</ul></li>\n";
    }
    o << "</ul></nav>\n";
  }

  if (!m.tables.empty()) {
    o << "<h2>表</h2>\n";
    size_t n = 0;
    for (const auto& t : m.tables) {
      o << "<h3 id=\"t" << n++ << "\">" << html_escape(t.info.name)
        << "</h3>\n";
      o << "<p class=\"meta\">";
      bool first = true;
      auto sep = [&]() { if (!first) o << " ｜ "; first = false; };
      o << "类型: " << html_escape(t.info.type.empty() ? "BASE TABLE"
                                                        : t.info.type);
      if (!t.info.engine.empty()) {
        sep(); o << "引擎: " << html_escape(t.info.engine);
      }
      if (!t.info.collation.empty()) {
        sep(); o << "排序规则: " << html_escape(t.info.collation);
      }
      sep(); o << "估算行数: " << t.info.rows_estimate;
      if (t.info.data_length || t.info.index_length) {
        sep(); o << "数据大小: " << t.info.data_length
                 << " 字节 · 索引大小: " << t.info.index_length << " 字节";
      }
      if (!t.info.comment.empty()) {
        sep(); o << "注释: " << html_escape(t.info.comment);
      }
      o << "</p>\n";

      html_columns(o, t.columns, t.cols_err, "列");

      if (m.include_indexes) {
        o << "<h4>索引</h4>\n";
        if (!t.idx_err.empty()) {
          o << "<p class=\"note\">索引信息获取失败: "
            << html_escape(t.idx_err) << "</p>\n";
        } else if (t.indexes.empty()) {
          o << "<p class=\"note\">（无索引）</p>\n";
        } else {
          o << "<table><thead><tr><th>索引名</th><th>唯一</th><th>列</th>"
               "<th>序号</th><th>类型</th></tr></thead><tbody>\n";
          for (const auto& ix : t.indexes) {
            o << "<tr><td class=\"mono\">" << html_escape(ix.name)
              << "</td><td>" << yn(ix.unique)
              << "</td><td>" << html_escape(ix.column)
              << "</td><td class=\"num\">" << ix.seq
              << "</td><td>" << html_escape(ix.index_type)
              << "</td></tr>\n";
          }
          o << "</tbody></table>\n";
        }
      }

      if (m.include_foreign_keys) {
        o << "<h4>外键</h4>\n";
        if (!t.fk_err.empty()) {
          o << "<p class=\"note\">外键信息获取失败: "
            << html_escape(t.fk_err) << "</p>\n";
        } else if (t.fks.empty()) {
          o << "<p class=\"note\">（无外键）</p>\n";
        } else {
          o << "<table><thead><tr><th>约束名</th><th>列</th>"
               "<th>引用 Schema</th><th>引用表</th><th>引用列</th>"
               "<th>ON UPDATE</th><th>ON DELETE</th></tr></thead><tbody>\n";
          for (const auto& fk : t.fks) {
            o << "<tr><td class=\"mono\">" << html_escape(fk.name)
              << "</td><td>" << html_escape(fk.column)
              << "</td><td>" << html_escape(fk.ref_schema)
              << "</td><td>" << html_escape(fk.ref_table)
              << "</td><td>" << html_escape(fk.ref_column)
              << "</td><td>" << html_escape(fk.on_update)
              << "</td><td>" << html_escape(fk.on_delete)
              << "</td></tr>\n";
          }
          o << "</tbody></table>\n";
        }
      }
    }
  }

  if (m.include_views) {
    o << "<h2>视图</h2>\n";
    if (!m.views_err.empty()) {
      o << "<p class=\"note\">视图列表获取失败: "
        << html_escape(m.views_err) << "</p>\n";
    } else if (m.views.empty()) {
      o << "<p class=\"note\">（无视图）</p>\n";
    } else {
      size_t n = 0;
      for (const auto& v : m.views) {
        o << "<h3 id=\"v" << n++ << "\">" << html_escape(v.info.name)
          << "</h3>\n";
        if (!v.info.is_updatable.empty()) {
          o << "<p class=\"meta\">可更新: "
            << html_escape(v.info.is_updatable) << "</p>\n";
        }
        html_columns(o, v.columns, v.cols_err, "列");
        if (!v.info.definition.empty()) {
          o << "<h4>定义</h4>\n<pre>"
            << html_escape(v.info.definition) << "</pre>\n";
        }
      }
    }
  }

  if (m.include_routines) {
    o << "<h2>存储过程与函数</h2>\n";
    if (!m.routines_err.empty()) {
      o << "<p class=\"note\">存储过程/函数列表获取失败: "
        << html_escape(m.routines_err) << "</p>\n";
    } else if (m.routines.empty()) {
      o << "<p class=\"note\">（无存储过程或函数）</p>\n";
    } else {
      for (const auto& r : m.routines) {
        o << "<h3>" << html_escape(r.name) << "</h3>\n";
        if (!r.type.empty() || !r.signature.empty()) {
          o << "<p class=\"meta\">";
          if (!r.type.empty()) o << "类型: " << html_escape(r.type);
          if (!r.type.empty() && !r.signature.empty()) o << " ｜ ";
          if (!r.signature.empty())
            o << "签名: " << html_escape(r.signature);
          o << "</p>\n";
        }
        if (!r.ddl.empty()) {
          o << "<pre>" << html_escape(r.ddl) << "</pre>\n";
        }
      }
    }
  }

  if (m.include_triggers) {
    o << "<h2>触发器</h2>\n";
    if (!m.triggers_err.empty()) {
      o << "<p class=\"note\">触发器列表获取失败: "
        << html_escape(m.triggers_err) << "</p>\n";
    } else if (m.triggers.empty()) {
      o << "<p class=\"note\">（无触发器）</p>\n";
    } else {
      for (const auto& t : m.triggers) {
        o << "<h3>" << html_escape(t.name) << "</h3>\n";
        o << "<p class=\"meta\">";
        bool first = true;
        auto sep = [&]() { if (!first) o << " ｜ "; first = false; };
        if (!t.timing.empty()) { sep(); o << "时机: " << html_escape(t.timing); }
        if (!t.event.empty()) { sep(); o << "事件: " << html_escape(t.event); }
        if (!t.table.empty()) { sep(); o << "表: " << html_escape(t.table); }
        o << "</p>\n";
        if (!t.statement.empty()) {
          o << "<pre>" << html_escape(t.statement) << "</pre>\n";
        }
      }
    }
  }

  o << "</body>\n</html>\n";
  return o.str();
}

}  // namespace

std::string csv_escape(const std::string& s) {
  bool need = false;
  for (char c : s)
    if (c == ',' || c == '"' || c == '\n' || c == '\r') { need = true; break; }
  if (!need) return s;
  std::string out = "\"";
  for (char c : s) {
    if (c == '"') out += "\"\"";
    else out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string render_csv(const DocModel& m) {
  std::ostringstream o;
  o << "object_type,object_name,sub_type,sub_name,data_type,nullable,key,"
       "default_value,extra,comment_or_detail\r\n";
  auto row = [&o](const std::string& a, const std::string& b,
                  const std::string& c, const std::string& d,
                  const std::string& e, const std::string& f,
                  const std::string& g, const std::string& h,
                  const std::string& i, const std::string& j) {
    o << csv_escape(a) << ',' << csv_escape(b) << ',' << csv_escape(c) << ','
      << csv_escape(d) << ',' << csv_escape(e) << ',' << csv_escape(f) << ','
      << csv_escape(g) << ',' << csv_escape(h) << ',' << csv_escape(i) << ','
      << csv_escape(j) << "\r\n";
  };
  for (const auto& t : m.tables) {
    row("table", t.info.name, "", "", t.info.type, "", "", "", "",
        t.info.comment);
    for (const auto& c : t.columns) {
      row("column", t.info.name, "column", c.name,
          c.column_type.empty() ? c.data_type : c.column_type,
          nullable_text(c.is_nullable), c.column_key, c.column_default,
          c.extra, c.comment);
    }
    for (const auto& ix : t.indexes) {
      row("index", t.info.name, ix.unique ? "unique_index" : "index", ix.name,
          ix.column, "", "UNIQUE", "", ix.index_type, "");
    }
    for (const auto& fk : t.fks) {
      row("foreign_key", t.info.name, "foreign_key", fk.name, fk.column, "", "FK",
          "", "", fk.ref_schema + "." + fk.ref_table + "." + fk.ref_column +
                    (fk.on_delete.empty() ? "" : " ON DELETE " + fk.on_delete));
    }
  }
  for (const auto& v : m.views) {
    row("view", v.info.name, "view", "", v.info.is_updatable, "", "", "", "",
        v.info.definition);
    for (const auto& c : v.columns) {
      row("view_column", v.info.name, "column", c.name,
          c.column_type.empty() ? c.data_type : c.column_type,
          nullable_text(c.is_nullable), c.column_key, c.column_default,
          c.extra, c.comment);
    }
  }
  for (const auto& r : m.routines) {
    row("routine", r.name, r.type, "", "", "", "", "", "", r.ddl);
  }
  for (const auto& tr : m.triggers) {
    row("trigger", tr.name, tr.timing + " " + tr.event, tr.table, tr.timing, "",
        "", "", "", tr.statement);
  }
  return o.str();
}

std::string render_json(const DocModel& m) {
  nlohmann::json j;
  j["format"] = "uvcat-dictionary";
  j["version"] = 1;
  j["schema"] = m.schema;
  j["backend"] = to_string(m.kind);
  j["generated_at"] = m.generated_at;
  nlohmann::json tables = nlohmann::json::array();
  for (const auto& t : m.tables) {
    nlohmann::json tj;
    tj["name"] = t.info.name;
    tj["type"] = t.info.type;
    tj["engine"] = t.info.engine;
    tj["collation"] = t.info.collation;
    tj["comment"] = t.info.comment;
    if (!t.cols_err.empty()) tj["columns_error"] = t.cols_err;
    nlohmann::json cols = nlohmann::json::array();
    for (const auto& c : t.columns) {
      nlohmann::json cj;
      cj["name"] = c.name;
      cj["data_type"] = c.data_type;
      cj["column_type"] = c.column_type;
      cj["nullable"] = c.is_nullable;
      cj["key"] = c.column_key;
      cj["default"] = c.column_default;
      cj["extra"] = c.extra;
      cj["comment"] = c.comment;
      cols.push_back(std::move(cj));
    }
    tj["columns"] = std::move(cols);
    std::vector<std::string> idx_order;
    std::map<std::string, std::pair<std::vector<std::string>, bool>> idx_map;
    for (const auto& ix : t.indexes) {
      if (!idx_map.count(ix.name)) idx_order.push_back(ix.name);
      auto& e = idx_map[ix.name];
      if (!ix.column.empty()) e.first.push_back(ix.column);
      e.second = ix.unique;
    }
    nlohmann::json ijs = nlohmann::json::array();
    for (const auto& name : idx_order) {
      nlohmann::json ij;
      ij["name"] = name;
      ij["unique"] = idx_map[name].second;
      ij["columns"] = idx_map[name].first;
      ijs.push_back(std::move(ij));
    }
    tj["indexes"] = std::move(ijs);
    std::vector<std::string> fk_order;
    std::map<std::string, nlohmann::json> fk_map;
    for (const auto& fk : t.fks) {
      if (!fk_map.count(fk.name)) {
        fk_order.push_back(fk.name);
        nlohmann::json fj;
        fj["name"] = fk.name;
        fj["columns"] = nlohmann::json::array();
        fj["ref_columns"] = nlohmann::json::array();
        fj["ref_schema"] = fk.ref_schema;
        fj["ref_table"] = fk.ref_table;
        if (!fk.on_update.empty()) fj["on_update"] = fk.on_update;
        if (!fk.on_delete.empty()) fj["on_delete"] = fk.on_delete;
        fk_map[fk.name] = fj;
      }
      fk_map[fk.name]["columns"].push_back(fk.column);
      fk_map[fk.name]["ref_columns"].push_back(fk.ref_column);
    }
    nlohmann::json fjs = nlohmann::json::array();
    for (const auto& name : fk_order) fjs.push_back(fk_map[name]);
    tj["foreign_keys"] = std::move(fjs);
    tables.push_back(std::move(tj));
  }
  j["tables"] = std::move(tables);
  nlohmann::json views = nlohmann::json::array();
  for (const auto& v : m.views) {
    nlohmann::json vj;
    vj["name"] = v.info.name;
    vj["updatable"] = v.info.is_updatable;
    vj["definition"] = v.info.definition;
    nlohmann::json cols = nlohmann::json::array();
    for (const auto& c : v.columns) {
      nlohmann::json cj;
      cj["name"] = c.name;
      cj["data_type"] = c.data_type;
      cj["column_type"] = c.column_type;
      cols.push_back(std::move(cj));
    }
    vj["columns"] = std::move(cols);
    views.push_back(std::move(vj));
  }
  j["views"] = std::move(views);
  nlohmann::json routines = nlohmann::json::array();
  for (const auto& r : m.routines) {
    nlohmann::json rj;
    rj["name"] = r.name;
    rj["type"] = r.type;
    rj["ddl"] = r.ddl;
    routines.push_back(std::move(rj));
  }
  j["routines"] = std::move(routines);
  nlohmann::json triggers = nlohmann::json::array();
  for (const auto& tr : m.triggers) {
    nlohmann::json tj;
    tj["name"] = tr.name;
    tj["event"] = tr.event;
    tj["table"] = tr.table;
    tj["timing"] = tr.timing;
    tj["statement"] = tr.statement;
    triggers.push_back(std::move(tj));
  }
  j["triggers"] = std::move(triggers);
  return j.dump(2) + "\n";
}

DictionaryResult build_dictionary(DbKind kind, DbSession& session,
                                  MetadataProvider& meta,
                                  const DictionaryOptions& opt) {
  const auto t0 = std::chrono::steady_clock::now();
  DictionaryResult res;
  res.format = opt.format.empty() ? "markdown" : opt.format;
  if (res.format == "md") res.format = "markdown";
  if (res.format != "markdown" && res.format != "html" &&
      res.format != "json" && res.format != "csv") {
    res.code = "bad_request";
    res.error = "format 只支持 markdown / html / json / csv";
    return res;
  }
  std::string schema = opt.schema;
  if (schema.empty()) schema = session.database_name();
  res.schema = schema;

  DocModel m;
  m.kind = kind;
  m.schema = schema;
  m.generated_at = now_string();
  m.include_views = opt.include_views;
  m.include_routines = opt.include_routines;
  m.include_triggers = opt.include_triggers;
  m.include_indexes = opt.include_indexes;
  m.include_foreign_keys = opt.include_foreign_keys;

  std::vector<TableInfo> all_tables;
  std::string err;
  if (!meta.list_tables(schema, &all_tables, &err)) {
    res.code = "failed";
    res.error = "获取表列表失败: " + err;
    return res;
  }
  // 各后端的 list_tables 会把视图一起返回（TABLE_TYPE = VIEW），这里按类型
  // 拆开，避免视图在「表」和「视图」两节里各出现一次。
  std::vector<TableInfo> tables;
  std::vector<std::string> view_names_from_tables;
  for (auto& t : all_tables) {
    std::string ty = t.type;
    for (char& c : ty) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    if (ty.find("VIEW") != std::string::npos) {
      view_names_from_tables.push_back(t.name);
    } else {
      tables.push_back(std::move(t));
    }
  }
  std::vector<ViewInfo> views;
  if (opt.include_views) {
    if (!meta.list_views(schema, &views, &err)) {
      m.views_err = err;
      views.clear();
    } else {
      // 个别后端 list_views 可能没列全，用 list_tables 里带 VIEW 类型的补上
      for (const auto& vn : view_names_from_tables) {
        bool exists = false;
        for (const auto& v : views) {
          if (v.name == vn) { exists = true; break; }
        }
        if (!exists) {
          ViewInfo vi;
          vi.name = vn;
          views.push_back(std::move(vi));
        }
      }
    }
  }

  // 请求指定了表名：只保留指定对象，未知名字明确报错。
  if (!opt.tables.empty()) {
    for (const auto& want : opt.tables) {
      bool found = false;
      for (const auto& t : tables) {
        if (t.name == want) { found = true; break; }
      }
      if (!found && opt.include_views) {
        for (const auto& v : views) {
          if (v.name == want) { found = true; break; }
        }
      }
      if (!found) {
        for (const auto& vn : view_names_from_tables) {
          if (vn == want) { found = true; break; }
        }
      }
      if (!found) {
        res.code = "not_found";
        res.error = "未找到表或视图: " + want;
        return res;
      }
    }
    std::vector<TableInfo> kept;
    for (const auto& t : tables) {
      for (const auto& want : opt.tables) {
        if (t.name == want) { kept.push_back(t); break; }
      }
    }
    tables.swap(kept);
    std::vector<ViewInfo> kept_v;
    for (const auto& v : views) {
      for (const auto& want : opt.tables) {
        if (v.name == want) { kept_v.push_back(v); break; }
      }
    }
    views.swap(kept_v);
  }

  for (const auto& t : tables) {
    TableDoc td;
    td.info = t;
    std::string e;
    if (!meta.list_columns(schema, t.name, &td.columns, &e)) {
      td.cols_err = e;
      td.columns.clear();
    }
    m.column_count += td.columns.size();
    if (opt.include_indexes) {
      if (!meta.list_indexes(schema, t.name, &td.indexes, &e)) {
        td.idx_err = e;
        td.indexes.clear();
      }
      m.index_count += td.indexes.size();
    }
    if (opt.include_foreign_keys) {
      if (!meta.list_foreign_keys(schema, t.name, &td.fks, &e)) {
        td.fk_err = e;
        td.fks.clear();
      }
      m.fk_count += td.fks.size();
    }
    m.tables.push_back(std::move(td));
  }

  if (opt.include_views) {
    for (const auto& v : views) {
      ViewDoc vd;
      vd.info = v;
      std::string e;
      if (!meta.list_columns(schema, v.name, &vd.columns, &e)) {
        vd.cols_err = e;
        vd.columns.clear();
      }
      m.column_count += vd.columns.size();
      m.views.push_back(std::move(vd));
    }
  }

  if (opt.include_routines) {
    if (!meta.list_routines(schema, &m.routines, &err)) {
      m.routines_err = err;
      m.routines.clear();
    }
  }
  if (opt.include_triggers) {
    if (!meta.list_triggers(schema, &m.triggers, &err)) {
      m.triggers_err = err;
      m.triggers.clear();
    }
  }

  if (res.format == "html") res.content = render_html(m);
  else if (res.format == "json") res.content = render_json(m);
  else if (res.format == "csv") res.content = render_csv(m);
  else res.content = render_markdown(m);
  res.tables = m.tables.size();
  res.views = m.views.size();
  res.routines = m.routines.size();
  res.triggers = m.triggers.size();
  res.columns = m.column_count;
  res.indexes = m.index_count;
  res.foreign_keys = m.fk_count;
  res.bytes = res.content.size();
  res.ok = true;
  const auto t1 = std::chrono::steady_clock::now();
  res.elapsed_ms = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());
  return res;
}

}  // namespace uvcat

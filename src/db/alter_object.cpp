/**
 * 对象定义编辑实现 —— 见 include/uvcat/db/alter_object.h。
 */
#include "uvcat/db/alter_object.h"

#include <cctype>
#include <cstring>
#include <sstream>

namespace uvcat {

namespace {

std::string trim_ws(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string upper_ascii(std::string s) {
  for (char& c : s)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

bool starts_ci(const std::string& s, const std::string& prefix) {
  if (s.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(s[i]);
    const unsigned char b = static_cast<unsigned char>(prefix[i]);
    if (std::toupper(a) != std::toupper(b)) return false;
  }
  return true;
}

std::string qtable(MetadataProvider& meta, const std::string& schema,
                   const std::string& name) {
  if (schema.empty()) return meta.quote_ident(name);
  return meta.quote_ident(schema) + "." + meta.quote_ident(name);
}

std::string backend_of(DbSession& sess) {
  return upper_ascii(sess.backend());
}

AlterObjectResult fail(AlterObjectResult r, const std::string& code,
                       const std::string& msg, bool unsupported = false) {
  r.ok = false;
  r.code = code;
  r.error = msg;
  r.unsupported = unsupported;
  return r;
}

/// CREATE xxx 前面按方言插入 OR REPLACE / OR ALTER。
std::string inject_after_create(const std::string& def, const std::string& words) {
  const std::string d = trim_ws(def);
  // "CREATE <words> <rest>"
  if (!starts_ci(d, "CREATE ")) return d;
  return "CREATE " + words + " " + d.substr(7);
}

// ---- EVENT 定义里的 schema 限定 ----
// MySQL 的 SHOW CREATE EVENT 给出的是未限定事件名（EVENT `name`），而
// ALTER EVENT / CREATE EVENT 会按连接的默认库解析；请求里的 schema 可能
// 不是默认库，所以生成 SQL 前要把未限定事件名补成 `schema`.`name`。

bool is_ident_char(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$' || c >= 0x80;
}

/// 跳过空白以及 SQL 注释（/* */、--、#），返回下一个有效字符位置。
size_t skip_ws_comments(const std::string& s, size_t i) {
  const size_t n = s.size();
  for (;;) {
    while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i >= n) return n;
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
      const size_t e = s.find("*/", i + 2);
      if (e == std::string::npos) return n;
      i = e + 2;
      continue;
    }
    if (i + 1 < n && s[i] == '-' && s[i + 1] == '-') {
      const size_t e = s.find('\n', i + 2);
      if (e == std::string::npos) return n;
      i = e + 1;
      continue;
    }
    if (s[i] == '#') {
      const size_t e = s.find('\n', i + 1);
      if (e == std::string::npos) return n;
      i = e + 1;
      continue;
    }
    return i;
  }
}

/// 跳过反引号/单引号/双引号包围的内容（支持反斜杠与双写转义）。
size_t skip_quoted(const std::string& s, size_t i) {
  const char q = s[i];
  ++i;
  while (i < s.size()) {
    if (s[i] == '\\') { i += 2; continue; }
    if (s[i] == q) {
      if (i + 1 < s.size() && s[i + 1] == q) { i += 2; continue; }
      return i + 1;
    }
    ++i;
  }
  return s.size();
}

/// 当前位置是否是完整的（区分大小写不敏感）关键字 word。
bool read_word_ci(const std::string& s, size_t i, const char* word,
                  size_t* end) {
  const size_t n = s.size();
  const size_t len = std::strlen(word);
  if (i + len > n) return false;
  for (size_t k = 0; k < len; ++k) {
    const unsigned char a = static_cast<unsigned char>(s[i + k]);
    const unsigned char b = static_cast<unsigned char>(word[k]);
    if (std::toupper(a) != std::toupper(b)) return false;
  }
  if (i + len < n && is_ident_char(static_cast<unsigned char>(s[i + len])))
    return false;
  *end = i + len;
  return true;
}

/// 把 CREATE/ALTER ... EVENT 后面的未限定事件名限定为请求 schema。
/// 已写成 schema.name / `schema`.`name` 的原样返回；解析不出事件名时
/// 也原样返回，让后端报原始错误。
std::string qualify_event_name(const std::string& def, const std::string& schema,
                               MetadataProvider& meta) {
  if (schema.empty()) return def;
  const size_t n = def.size();

  // 找第一个作关键字用的 EVENT（跳过引号/注释里的内容；DEFINER 用户值
  // 紧跟 = / @ / . 的也跳过）。
  size_t i = 0;
  size_t after_event = n;
  while (i < n) {
    i = skip_ws_comments(def, i);
    if (i >= n) break;
    const char c = def[i];
    if (c == '`' || c == '\'' || c == '"') {
      i = skip_quoted(def, i);
      continue;
    }
    if (!is_ident_char(static_cast<unsigned char>(c))) {
      ++i;
      continue;
    }
    const size_t b = i;
    while (i < n && is_ident_char(static_cast<unsigned char>(def[i]))) ++i;
    if (upper_ascii(def.substr(b, i - b)) == "EVENT") {
      const size_t j = skip_ws_comments(def, i);
      if (j < n && (def[j] == '=' || def[j] == '@' || def[j] == '.'))
        continue;
      after_event = i;
      break;
    }
  }
  if (after_event >= n) return def;

  // EVENT 后可带 IF [NOT] EXISTS（CREATE 用 IF NOT EXISTS，ALTER 可带 IF EXISTS）。
  size_t p = skip_ws_comments(def, after_event);
  size_t e = p;
  if (read_word_ci(def, p, "IF", &e)) {
    p = skip_ws_comments(def, e);
    if (read_word_ci(def, p, "NOT", &e)) p = skip_ws_comments(def, e);
    if (read_word_ci(def, p, "EXISTS", &e)) p = skip_ws_comments(def, e);
  }

  if (p >= n) return def;
  const size_t name_start = p;
  size_t name_end = p;
  if (def[p] == '`') {
    name_end = skip_quoted(def, p);
    if (name_end == n && (n == 0 || def[n - 1] != '`')) return def;
  } else if (is_ident_char(static_cast<unsigned char>(def[p]))) {
    while (name_end < n &&
           is_ident_char(static_cast<unsigned char>(def[name_end])))
      ++name_end;
  } else {
    return def;
  }

  // 已经带 schema（name 后有 '.'）就不重复限定。
  const size_t dot = skip_ws_comments(def, name_end);
  if (dot < n && def[dot] == '.') return def;

  return def.substr(0, name_start) + meta.quote_ident(schema) + "." +
         def.substr(name_start);
}

}  // namespace

AlterObjectResult ObjectAlterer::run_steps(const AlterObjectResult& base,
                                           bool transactional) {
  if (!base.ok || base.preview) return base;
  AlterObjectResult r = base;
  if (r.sql.empty()) return fail(r, "invalid_request", "没有可执行的 SQL");
  if (transactional && r.sql.size() > 1) {
    std::string terr;
    if (sess_.begin(&terr) != TxStatus::Ok)
      return fail(r, "failed", "开启事务失败: " + terr);
    for (size_t i = 0; i < r.sql.size(); ++i) {
      ResultSet rs = sess_.query(r.sql[i]);
      if (!rs.ok) {
        std::string rerr;
        sess_.rollback(&rerr);
        return fail(r, "failed", "第 " + std::to_string(i + 1) +
                                     " 条语句执行失败: " + rs.error);
      }
    }
    if (sess_.commit(&terr) != TxStatus::Ok) {
      std::string rerr;
      sess_.rollback(&rerr);
      return fail(r, "failed", "提交事务失败: " + terr);
    }
    return r;
  }
  for (size_t i = 0; i < r.sql.size(); ++i) {
    ResultSet rs = sess_.query(r.sql[i]);
    if (!rs.ok) {
      return fail(r, "failed", "第 " + std::to_string(i + 1) +
                                   " 条语句执行失败: " + rs.error);
    }
  }
  return r;
}

AlterObjectResult ObjectAlterer::alter_view(const AlterViewOptions& opt) {
  AlterObjectResult r;
  r.object = "view";
  r.schema = opt.schema;
  r.name = opt.name;
  const std::string backend = backend_of(sess_);
  if (backend == "SQLITE") {
    // SQLite 没有 CREATE OR REPLACE VIEW；事务内 DROP + CREATE。
  } else if (backend != "MYSQL" && backend != "MARIADB" &&
             backend != "POSTGRES" && backend != "SQLSERVER" &&
             backend != "ORACLE") {
    return fail(r, "UNSUPPORTED", backend + " 不支持视图编辑", true);
  }
  if (opt.schema.empty()) return fail(r, "invalid_request", "schema 不能为空");
  if (opt.name.empty()) return fail(r, "invalid_request", "name 不能为空");
  if (trim_ws(opt.select_sql).empty())
    return fail(r, "invalid_request", "select 不能为空（视图需要 SELECT 定义）");

  // 确认视图存在并解析实际名字（Oracle 元数据大写）。
  std::vector<ViewInfo> views;
  std::string err;
  if (!meta_.list_views(opt.schema, &views, &err))
    return fail(r, "failed", "读取视图列表失败: " + err);
  std::string actual;
  for (const auto& v : views) {
    if (upper_ascii(v.name) == upper_ascii(opt.name)) { actual = v.name; break; }
  }
  if (actual.empty())
    return fail(r, "not_found", "视图不存在: " + opt.name);
  r.name = actual;
  const std::string qn = qtable(meta_, opt.schema, actual);
  const std::string sel = trim_ws(opt.select_sql);

  if (backend == "SQLITE") {
    r.sql.push_back("DROP VIEW IF EXISTS " + qn);
    r.sql.push_back("CREATE VIEW " + qn + " AS " + sel);
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, true);
  }
  std::string sql;
  if (backend == "SQLSERVER")
    sql = "CREATE OR ALTER VIEW " + qn + " AS " + sel;
  else
    sql = "CREATE OR REPLACE VIEW " + qn + " AS " + sel;
  r.sql.push_back(sql);
  r.ok = true;
  r.preview = opt.preview;
  return run_steps(r, false);
}

AlterObjectResult ObjectAlterer::alter_routine(const AlterRoutineOptions& opt) {
  AlterObjectResult r;
  r.object = "routine";
  r.schema = opt.schema;
  r.name = opt.name;
  const std::string backend = backend_of(sess_);
  if (backend == "SQLITE" || backend == "MONGODB" || backend == "REDIS")
    return fail(r, "UNSUPPORTED", backend + " 不支持存储过程/函数", true);
  if (backend != "MYSQL" && backend != "MARIADB" && backend != "POSTGRES" &&
      backend != "SQLSERVER" && backend != "ORACLE")
    return fail(r, "UNSUPPORTED", backend + " 不支持存储过程/函数", true);
  if (opt.schema.empty()) return fail(r, "invalid_request", "schema 不能为空");
  if (opt.name.empty()) return fail(r, "invalid_request", "name 不能为空");

  std::string rtype = upper_ascii(trim_ws(opt.routine_type));
  std::string actual = opt.name;
  std::string err;
  std::vector<RoutineInfo> routines;
  const bool can_list = meta_.list_routines(opt.schema, &routines, &err);
  if (backend == "SQLSERVER") {
    // SQL Server 的元数据 provider 尚未列出例程；直接按定义执行。
    if (rtype.empty()) rtype = "PROCEDURE";
  } else {
    if (!can_list)
      return fail(r, "failed", "读取例程列表失败: " + err);
    bool found = false;
    for (const auto& x : routines) {
      if (upper_ascii(x.name) == upper_ascii(opt.name) &&
          (rtype.empty() || upper_ascii(x.type) == rtype)) {
        actual = x.name;
        if (rtype.empty()) rtype = upper_ascii(x.type);
        found = true;
        break;
      }
    }
    if (!found) return fail(r, "not_found", "例程不存在: " + opt.name);
  }
  if (rtype != "PROCEDURE" && rtype != "FUNCTION")
    return fail(r, "invalid_request",
                "routine_type 只支持 PROCEDURE / FUNCTION");
  r.name = actual;
  const std::string qn = qtable(meta_, opt.schema, actual);

  std::string sql;
  const std::string def = trim_ws(opt.definition);
  if (!def.empty()) {
    const std::string up = upper_ascii(def);
    if (backend == "MYSQL" || backend == "MARIADB") {
      if (starts_ci(up, "ALTER "))
        sql = def;
      else if (starts_ci(up, "CREATE "))
        sql = def;  // 下面拼成 drop + create
      else
        return fail(r, "invalid_request",
                    "definition 必须以 CREATE 或 ALTER 开头");
      if (starts_ci(up, "CREATE ")) {
        r.sql.push_back("DROP " + rtype + " IF EXISTS " + qn);
        r.sql.push_back(def);
      } else {
        r.sql.push_back(sql);
      }
    } else {
      if (!starts_ci(up, "CREATE ") && !starts_ci(up, "ALTER "))
        return fail(r, "invalid_request",
                    "definition 必须以 CREATE 或 ALTER 开头");
      if (starts_ci(up, "CREATE ") &&
          !starts_ci(up, "CREATE OR REPLACE ") &&
          !starts_ci(up, "CREATE OR ALTER ")) {
        if (backend == "POSTGRES")
          sql = inject_after_create(def, "OR REPLACE");
        else if (backend == "SQLSERVER")
          sql = inject_after_create(def, "OR ALTER");
        else  // Oracle
          sql = inject_after_create(def, "OR REPLACE");
      } else {
        sql = def;
      }
      r.sql.push_back(sql);
    }
  } else {
    if (trim_ws(opt.body).empty())
      return fail(r, "invalid_request",
                  "需要 definition（完整 CREATE 语句）或 body");
    std::string params = trim_ws(opt.params);
    if (!params.empty() && params.front() != '(') params = "(" + params + ")";
    if (params.empty()) params = "()";
    std::string head;
    if (backend == "POSTGRES")
      head = "CREATE OR REPLACE " + rtype + " " + qn + params;
    else if (backend == "SQLSERVER")
      head = "CREATE OR ALTER " + rtype + " " + qn +
             (opt.params.empty() ? "" : " " + opt.params);
    else if (backend == "ORACLE")
      head = "CREATE OR REPLACE " + rtype + " " + qn + params;
    else
      head = "CREATE " + rtype + " " + qn + params;
    if (rtype == "FUNCTION") {
      if (trim_ws(opt.returns).empty())
        return fail(r, "invalid_request", "FUNCTION 需要 returns");
      head += " RETURNS " + trim_ws(opt.returns);
    }
    if (!trim_ws(opt.characteristics).empty())
      head += " " + trim_ws(opt.characteristics);
    head += " " + trim_ws(opt.body);
    if (backend == "MYSQL" || backend == "MARIADB") {
      r.sql.push_back("DROP " + rtype + " IF EXISTS " + qn);
      r.sql.push_back(head);
    } else {
      r.sql.push_back(head);
    }
  }
  r.ok = true;
  r.preview = opt.preview;
  return run_steps(r, false);
}

AlterObjectResult ObjectAlterer::alter_trigger(const AlterTriggerOptions& opt) {
  AlterObjectResult r;
  r.object = "trigger";
  r.schema = opt.schema;
  r.name = opt.name;
  const std::string backend = backend_of(sess_);
  if (backend != "MYSQL" && backend != "MARIADB" && backend != "POSTGRES" &&
      backend != "SQLSERVER" && backend != "ORACLE" && backend != "SQLITE")
    return fail(r, "UNSUPPORTED", backend + " 不支持触发器编辑", true);
  if (opt.schema.empty()) return fail(r, "invalid_request", "schema 不能为空");
  if (opt.name.empty()) return fail(r, "invalid_request", "name 不能为空");

  std::vector<TriggerInfo> triggers;
  std::string err;
  if (!meta_.list_triggers(opt.schema, &triggers, &err))
    return fail(r, "failed", "读取触发器列表失败: " + err);
  const TriggerInfo* cur = nullptr;
  for (const auto& t : triggers) {
    if (upper_ascii(t.name) == upper_ascii(opt.name)) { cur = &t; break; }
  }
  const std::string action = upper_ascii(trim_ws(opt.action));
  std::string def = trim_ws(opt.definition);

  // 结构化字段 → 按方言拼 CREATE TRIGGER。返回 false 时 out_err 写清原因。
  auto build_structured = [&](const std::string& name_for_sql,
                              std::string* out_def,
                              std::string* out_err) -> bool {
    std::string timing = trim_ws(opt.timing);
    std::string event = trim_ws(opt.event);
    std::string table = trim_ws(opt.table);
    std::string stmt = trim_ws(opt.statement);
    if (table.empty() || stmt.empty()) {
      *out_err = "需要 table 和 statement（或完整 definition）";
      return false;
    }
    if (timing.empty()) timing = "BEFORE";
    if (event.empty()) event = "INSERT";
    const std::string qn_loc = qtable(meta_, opt.schema, name_for_sql);
    const std::string qt = qtable(meta_, opt.schema, table);
    if (backend == "POSTGRES") {
      *out_err = "PostgreSQL 创建触发器需要完整 definition（含 EXECUTE FUNCTION）";
      return false;
    }
    if (backend == "SQLSERVER") {
      *out_def = "CREATE TRIGGER " + qn_loc + " ON " + qt + " " + timing +
                 " " + event + " AS " + stmt;
    } else if (backend == "SQLITE") {
      std::string body = stmt;
      if (!starts_ci(body, "BEGIN")) {
        if (!body.empty() && body[body.size() - 1] != ';') body += ";";
        body = "BEGIN " + body + " END";
      }
      *out_def = "CREATE TRIGGER " + qn_loc + " " + timing + " " + event +
                 " ON " + qt + " FOR EACH ROW " + body;
    } else if (backend == "ORACLE") {
      *out_def = "CREATE OR REPLACE TRIGGER " + qn_loc + " " + timing + " " +
                 event + " ON " + qt + " FOR EACH ROW\n" + stmt;
    } else {
      *out_def = "CREATE TRIGGER " + qn_loc + " " + timing + " " + event +
                 " ON " + qt + " FOR EACH ROW " + stmt;
    }
    return true;
  };

  if (action == "CREATE") {
    if (cur) return fail(r, "invalid_request", "触发器已存在: " + opt.name);
    if (def.empty()) {
      std::string berr;
      if (!build_structured(opt.name, &def, &berr))
        return fail(r, "invalid_request", berr);
    } else if (!starts_ci(upper_ascii(def), "CREATE ")) {
      return fail(r, "invalid_request",
                  "触发器 definition 必须以 CREATE 开头");
    }
    r.sql.push_back(def);
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, backend == "SQLITE");
  }

  if (action == "DROP") {
    if (!def.empty() || !trim_ws(opt.statement).empty())
      return fail(r, "invalid_request",
                  "action=drop 不能与 definition/statement 同时使用");
    if (!cur) return fail(r, "not_found", "触发器不存在: " + opt.name);
    r.name = cur->name;
    if (backend == "POSTGRES") {
      r.sql.push_back("DROP TRIGGER IF EXISTS " + meta_.quote_ident(cur->name) +
                      " ON " + qtable(meta_, opt.schema, cur->table));
    } else if (backend == "MYSQL" || backend == "MARIADB" ||
               backend == "SQLITE") {
      r.sql.push_back("DROP TRIGGER IF EXISTS " +
                      qtable(meta_, opt.schema, cur->name));
    } else {
      r.sql.push_back("DROP TRIGGER " + qtable(meta_, opt.schema, cur->name));
    }
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, false);
  }

  if (!cur) return fail(r, "not_found", "触发器不存在: " + opt.name);
  r.name = cur->name;
  const std::string qn = qtable(meta_, opt.schema, cur->name);

  if (def.empty()) {
    std::string timing = trim_ws(opt.timing);
    std::string event = trim_ws(opt.event);
    std::string table = trim_ws(opt.table);
    std::string stmt = trim_ws(opt.statement);
    if (timing.empty()) timing = cur->timing;
    if (event.empty()) event = cur->event;
    if (table.empty()) table = cur->table;
    if (stmt.empty()) stmt = cur->statement;
    if (table.empty())
      return fail(r, "invalid_request", "需要 table 或完整 definition");
    if (stmt.empty())
      return fail(r, "invalid_request", "需要 statement 或完整 definition");
    if (trim_ws(timing).empty()) timing = "BEFORE";
    if (trim_ws(event).empty()) event = "INSERT";
    std::string qt = qtable(meta_, opt.schema, table);
    if (backend == "SQLSERVER") {
      def = "CREATE TRIGGER " + qn + " ON " + qt + " " + timing + " " +
            event + " AS " + stmt;
    } else {
      def = "CREATE TRIGGER " + qn + " " + timing + " " + event + " ON " +
            qt + " FOR EACH ROW " + stmt;
    }
  }
  const std::string up = upper_ascii(def);
  if (!starts_ci(up, "CREATE ") && !starts_ci(up, "ALTER "))
    return fail(r, "invalid_request", "触发器 definition 必须以 CREATE 或 ALTER 开头");

  if (backend == "MYSQL" || backend == "MARIADB") {
    if (!starts_ci(up, "CREATE "))
      return fail(r, "invalid_request",
                  "MySQL 不支持 ALTER TRIGGER；请给完整 CREATE TRIGGER 定义");
    r.sql.push_back("DROP TRIGGER IF EXISTS " + qn);
    r.sql.push_back(def);
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, false);
  }
  if (backend == "SQLITE") {
    if (!starts_ci(up, "CREATE "))
      return fail(r, "invalid_request",
                  "SQLite 触发器编辑需要完整 CREATE TRIGGER 定义");
    r.sql.push_back("DROP TRIGGER IF EXISTS " + qn);
    r.sql.push_back(def);
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, true);
  }
  std::string sql;
  if (starts_ci(up, "CREATE TRIGGER ")) {
    if (backend == "POSTGRES")
      sql = inject_after_create(def, "OR REPLACE");
    else if (backend == "SQLSERVER")
      sql = inject_after_create(def, "OR ALTER");
    else  // Oracle
      sql = inject_after_create(def, "OR REPLACE");
  } else {
    sql = def;
  }
  r.sql.push_back(sql);
  r.ok = true;
  r.preview = opt.preview;
  return run_steps(r, false);
}

AlterObjectResult ObjectAlterer::alter_event(const AlterEventOptions& opt) {
  AlterObjectResult r;
  r.object = "event";
  r.schema = opt.schema;
  r.name = opt.name;
  const std::string backend = backend_of(sess_);
  if (backend != "MYSQL" && backend != "MARIADB")
    return fail(r, "UNSUPPORTED", backend + " 不支持 EVENT（仅 MySQL/MariaDB）", true);
  if (opt.schema.empty()) return fail(r, "invalid_request", "schema 不能为空");
  if (opt.name.empty()) return fail(r, "invalid_request", "name 不能为空");

  const std::string action = upper_ascii(trim_ws(opt.action));
  const std::string def = trim_ws(opt.definition);
  const std::string schedule = trim_ws(opt.schedule);
  const std::string body = trim_ws(opt.body);
  const bool has_comment = opt.has_comment || !trim_ws(opt.comment).empty();

  std::vector<EventInfo> events;
  std::string err;
  if (!meta_.list_events(opt.schema, &events, &err))
    return fail(r, "failed", "读取事件列表失败: " + err);
  const EventInfo* cur = nullptr;
  for (const auto& e : events) {
    if (upper_ascii(e.name) == upper_ascii(opt.name)) { cur = &e; break; }
  }

  if (action == "CREATE") {
    if (!def.empty() && (!schedule.empty() || !body.empty() ||
                         opt.has_enabled || has_comment))
      return fail(r, "invalid_request",
                  "action=create 时 definition 不能与 schedule/body/comment/"
                  "enabled 同时使用");
    if (cur) return fail(r, "invalid_request", "事件已存在: " + opt.name);
    const std::string qn_new = qtable(meta_, opt.schema, opt.name);
    if (!def.empty()) {
      if (!starts_ci(upper_ascii(def), "CREATE "))
        return fail(r, "invalid_request",
                    "事件 definition 必须以 CREATE 开头");
      r.sql.push_back(qualify_event_name(def, opt.schema, meta_));
    } else {
      if (schedule.empty() || body.empty())
        return fail(r, "invalid_request",
                    "创建事件需要 schedule 和 body（或完整 definition）");
      std::string sql = "CREATE EVENT " + qn_new + " ON SCHEDULE " + schedule;
      if (opt.has_enabled) sql += opt.enabled ? " ENABLE" : " DISABLE";
      if (has_comment) sql += " COMMENT " + meta_.quote_literal(opt.comment);
      sql += " DO " + body;
      r.sql.push_back(sql);
    }
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, false);
  }

  if (action == "DROP") {
    if (!def.empty() || !schedule.empty() || !body.empty() ||
        opt.has_enabled || has_comment)
      return fail(r, "invalid_request",
                  "action=drop 不能与 definition/schedule/body/comment/"
                  "enabled 同时使用");
    if (!cur) return fail(r, "not_found", "事件不存在: " + opt.name);
    r.name = cur->name;
    r.sql.push_back("DROP EVENT " + qtable(meta_, opt.schema, cur->name));
    r.ok = true;
    r.preview = opt.preview;
    return run_steps(r, false);
  }

  if (!cur) return fail(r, "not_found", "事件不存在: " + opt.name);
  r.name = cur->name;
  const std::string qn = qtable(meta_, opt.schema, cur->name);

  if (!action.empty()) {
    if (!def.empty() || !schedule.empty() || !body.empty() ||
        opt.has_enabled || has_comment)
      return fail(r, "invalid_request",
                  "action 不能与 definition/schedule/body/comment/enabled 同时使用");
    if (action != "ENABLE" && action != "DISABLE")
      return fail(r, "invalid_request",
                  "action 只支持 enable / disable / create / drop");
    r.sql.push_back("ALTER EVENT " + qn + " " + action);
  } else if (!def.empty()) {
    const std::string up = upper_ascii(def);
    std::string sql;
    if (starts_ci(up, "CREATE "))
      sql = "ALTER " + def.substr(7);
    else if (starts_ci(up, "ALTER "))
      sql = def;
    else
      return fail(r, "invalid_request",
                  "事件 definition 必须以 CREATE 或 ALTER 开头");
    r.sql.push_back(qualify_event_name(sql, opt.schema, meta_));
  } else {
    if (schedule.empty() && body.empty() && !opt.has_enabled && !has_comment)
      return fail(r, "invalid_request",
                  "没有变更项（给 action / definition / schedule / body / "
                  "enabled / comment 之一）");
    std::string sql = "ALTER EVENT " + qn;
    if (!schedule.empty()) sql += " ON SCHEDULE " + schedule;
    if (opt.has_enabled) sql += opt.enabled ? " ENABLE" : " DISABLE";
    if (has_comment) sql += " COMMENT " + meta_.quote_literal(opt.comment);
    if (!body.empty()) sql += " DO " + body;
    r.sql.push_back(sql);
  }
  r.ok = true;
  r.preview = opt.preview;
  return run_steps(r, false);
}

}  // namespace uvcat

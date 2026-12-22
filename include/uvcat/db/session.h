#pragma once
/**
 * uvcat 数据库抽象层 —— 所有后端共享的契约。
 *
 * 设计目标
 * --------
 * 1. **MySQL 只是第一个实现**。Web 层、元数据 API、前端都只依赖这里，
 *    不出现任何 mysql 特有的东西。
 * 2. 后端之间能力不同（Redis 没有表、MongoDB 没有 SQL），所以用
 *    `capabilities()` 声明支持范围，上层据此决定展示什么。
 * 3. 同步接口 + 调用方负责切线程（与 libuvcpp 的 DB 客户端一致）。
 *    异步包装在 Web 层统一做（uvcpp_work），后端不必关心。
 *
 * 新增后端要做的
 * --------------
 *   1. 继承 DbSession，实现下面所有纯虚函数
 *   2. 在 make_session() 里加一个 case
 *   3. （可选）继承 MetadataProvider 实现该库的元数据查询
 * 不需要动 Web 层、不需要动前端。
 */
#include <cctype>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "uvcat/db/sql_split.h"
#include "uvcat/types.h"

namespace uvcat {

/// 会话级事务操作的结果。路由层据此决定 HTTP 响应：
///   - `Ok`          → `{ok:true}`；
///   - `Unsupported` → `{ok:false, code:"unsupported"}`（Mongo / Redis 等）；
///   - `Misuse`      → `{ok:false, code:"misuse"}`（重复 begin / 无事务时 commit）；
///   - `Failed`      → `{ok:false, code:"failed"}`，原因在传入的 err 里。
enum class TxStatus {
  Ok,
  Unsupported,
  Misuse,
  Failed,
};

/// 事务控制动作。不含「设置 autocommit」—— 那是会话状态，由 TxControl 统一
/// 模拟，不落到服务器（PostgreSQL / SQLite 没有会话级 autocommit 变量）。
enum class TxOp {
  Begin,
  Commit,
  Rollback,
};

/// 识别语句开头是否是事务控制语句。用户仍可直接发 `BEGIN` / `COMMIT` /
/// `ROLLBACK`；会话据此同步内部状态，避免 `status` 在手动事务后说谎。
enum class TxStatement {
  None,
  Begin,
  Commit,
  Rollback,
};

inline TxStatement classify_tx_statement(const std::string& sql) {
  size_t i = 0;
  auto skip_space = [&] {
    while (i < sql.size() &&
           (std::isspace(static_cast<unsigned char>(sql[i])) || sql[i] == '('))
      ++i;
  };
  // 跳过空白与注释，再读一个词（大写）。
  auto next_word = [&] {
    for (;;) {
      skip_space();
      if (i + 1 < sql.size() && sql[i] == '-' && sql[i + 1] == '-') {
        while (i < sql.size() && sql[i] != '\n') ++i;
        continue;
      }
      if (i + 1 < sql.size() && sql[i] == '/' && sql[i + 1] == '*') {
        i += 2;
        while (i + 1 < sql.size() && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
        if (i + 1 < sql.size()) i += 2;
        continue;
      }
      break;
    }
    std::string w;
    while (i < sql.size() && std::isalpha(static_cast<unsigned char>(sql[i])))
      w += static_cast<char>(std::toupper(static_cast<unsigned char>(sql[i++])));
    return w;
  };
  const std::string kw = next_word();
  if (kw == "BEGIN") return TxStatement::Begin;
  if (kw == "START") {
    return next_word() == "TRANSACTION" ? TxStatement::Begin
                                        : TxStatement::None;
  }
  // COMMIT [WORK] [AND [NO] CHAIN]；PG 的 END 是 COMMIT 的别名。
  if (kw == "COMMIT" || kw == "END") {
    std::string w = next_word();
    if (w == "WORK") w = next_word();
    if (w == "AND") {
      const std::string n = next_word();
      if (n == "NO") return TxStatement::Commit;    // AND NO CHAIN：结束事务
      if (n == "CHAIN") return TxStatement::Begin;  // AND CHAIN：新事务接着开
    }
    return TxStatement::Commit;
  }
  // ROLLBACK [WORK] [TO [SAVEPOINT] name | AND [NO] CHAIN]；PG 的 ABORT 是别名。
  if (kw == "ROLLBACK" || kw == "ABORT") {
    std::string w = next_word();
    if (w == "WORK") w = next_word();
    if (w == "TO") return TxStatement::None;        // 只回滚到保存点
    if (w == "AND") {
      const std::string n = next_word();
      if (n == "NO") return TxStatement::Rollback;
      if (n == "CHAIN") return TxStatement::Begin;
    }
    return TxStatement::Rollback;
  }
  return TxStatement::None;
}

/// 会话级事务状态机（不含驱动细节）。
///
/// 四个 SQL 后端（MySQL / PostgreSQL / SQLite / ODBC）共用这一套语义，后端
/// 只需给出「开 / 提交 / 回滚」三个动作的执行方式：
///   - `begin()` 时已有事务 → `Misuse`；`commit()` / `rollback()` 时没有事务
///     → `Misuse`（与 `MISUSE` 语义一致，路由层如实回 `ok:false`）；
///   - `autocommit=false` 时，每条普通语句执行前自动 `BEGIN`（等价于 MySQL 的
///     `SET autocommit=0`）；提交/回滚后下一条语句会重新开一个事务；
///   - `set_autocommit(true)` 会提交当前未完成的事务（与 MySQL
///     `SET autocommit=1` 的行为一致）；
///   - 用户手写 `BEGIN` / `COMMIT` / `ROLLBACK` 时，执行后同步状态。
///
/// 线程安全：内部用一把互斥量保护状态。它**不**替代连接的串行锁 —— 真正的
/// 语句执行仍按后端驱动自己的锁排队。
class TxControl {
 public:
  using ExecFn = std::function<bool(TxOp op, std::string* err)>;

  TxStatus begin(const ExecFn& exec, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (in_tx_) {
      if (err) *err = "事务已经开启";
      return TxStatus::Misuse;
    }
    if (!exec(TxOp::Begin, err)) return TxStatus::Failed;
    in_tx_ = true;
    since_ = now_ms();
    return TxStatus::Ok;
  }

  TxStatus commit(const ExecFn& exec, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!in_tx_) {
      if (err) *err = "当前没有开启的事务";
      return TxStatus::Misuse;
    }
    const bool ok = exec(TxOp::Commit, err);
    // 无论成败都认为事务结束（与驱动一致）：提交失败（例如连接已断）时事务
    // 已经不在，继续把它当作“在事务里”只会让后续语句白等。
    in_tx_ = false;
    since_ = 0;
    return ok ? TxStatus::Ok : TxStatus::Failed;
  }

  TxStatus rollback(const ExecFn& exec, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!in_tx_) {
      if (err) *err = "当前没有开启的事务";
      return TxStatus::Misuse;
    }
    const bool ok = exec(TxOp::Rollback, err);
    in_tx_ = false;
    since_ = 0;
    return ok ? TxStatus::Ok : TxStatus::Failed;
  }

  TxStatus set_autocommit(bool enabled, const ExecFn& exec, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (enabled && in_tx_) {
      const bool ok = exec(TxOp::Commit, err);
      in_tx_ = false;
      since_ = 0;
      autocommit_ = true;
      return ok ? TxStatus::Ok : TxStatus::Failed;
    }
    autocommit_ = enabled;
    return TxStatus::Ok;
  }

  /// 普通语句执行前的钩子：`autocommit=false` 且当前无事务时先开事务。
  /// 事务控制语句本身不自动开事务（否则用户手写的 `BEGIN` 会撞上自动开的那层）。
  bool prepare_statement(const std::string& sql, const ExecFn& exec,
                         std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (classify_tx_statement(sql) != TxStatement::None) return true;
    if (autocommit_ || in_tx_) return true;
    if (!exec(TxOp::Begin, err)) return false;
    in_tx_ = true;
    since_ = now_ms();
    return true;
  }

  /// 语句执行完后同步手写事务控制语句的状态。
  void after_statement(const std::string& sql, bool ok) {
    if (!ok) return;
    const TxStatement st = classify_tx_statement(sql);
    if (st == TxStatement::None) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (st == TxStatement::Begin) {
      // MySQL 的 START TRANSACTION 会隐式提交前一个事务并开新事务。
      in_tx_ = true;
      since_ = now_ms();
    } else {
      in_tx_ = false;
      since_ = 0;
    }
  }

  /// 关闭连接前调用：若有未提交事务先回滚。返回 true 表示确实回滚过。
  bool rollback_if_open(const ExecFn& exec, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!in_tx_) return false;
    exec(TxOp::Rollback, err);
    in_tx_ = false;
    since_ = 0;
    return true;
  }

  /// 连接被驱动重连后调用：旧连接上的事务已经不存在。
  void reset() {
    std::lock_guard<std::mutex> lk(mu_);
    in_tx_ = false;
    since_ = 0;
  }

  bool in_transaction() const {
    std::lock_guard<std::mutex> lk(mu_);
    return in_tx_;
  }
  bool autocommit() const {
    std::lock_guard<std::mutex> lk(mu_);
    return autocommit_;
  }
  /// 当前事务已经持续的毫秒数；无事务时为 0。
  uint64_t transaction_since_ms() const {
    std::lock_guard<std::mutex> lk(mu_);
    if (!in_tx_ || since_ == 0) return 0;
    const uint64_t now = now_ms();
    return now >= since_ ? now - since_ : 0;
  }

 private:
  static uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
  }

  mutable std::mutex mu_;
  bool autocommit_ = true;
  bool in_tx_ = false;
  uint64_t since_ = 0;
};

/// 后端能力位掩码。上层据此决定 UI 展示哪些节点。
enum class DbCapability : uint32_t {
  None       = 0,
  Sql        = 1u << 0,   ///< 支持 SQL 语句
  Schemas    = 1u << 1,   ///< 有「库/命名空间」概念
  Tables     = 1u << 2,   ///< 有表和视图
  Columns    = 1u << 3,   ///< 能读列定义
  Indexes    = 1u << 4,   ///< 能读索引
  ForeignKeys= 1u << 5,   ///< 能读外键
  Triggers   = 1u << 6,   ///< 有触发器
  Views      = 1u << 7,   ///< 有视图
  Routines   = 1u << 8,   ///< 有存储过程/函数
  Ddl        = 1u << 9,   ///< 能取建表语句
  KeyValue   = 1u << 10,  ///< 键值模型（Redis 等）
  Documents  = 1u << 11,  ///< 文档模型（MongoDB 等）
  Transactions = 1u << 12,///< 支持事务
  Cancellable  = 1u << 13,///< 支持从另一条连接取消正在执行的查询
  Tablespaces  = 1u << 14,///< 能列出表空间
  Partitions   = 1u << 15,///< 能列出表/索引的分区
};

inline DbCapability operator|(DbCapability a, DbCapability b) {
  return static_cast<DbCapability>(static_cast<uint32_t>(a) |
                                   static_cast<uint32_t>(b));
}
inline bool has_cap(DbCapability set, DbCapability bit) {
  return (static_cast<uint32_t>(set) & static_cast<uint32_t>(bit)) != 0;
}

/// 数据库会话：代表一个到数据库的连接。
class DbSession {
 public:
  virtual ~DbSession() = default;

  // ---- 生命周期 ----

  /// 建立连接。失败时返回 false，错误信息在 last_error()。
  virtual bool open(const ConnectionSpec& spec) = 0;
  virtual void close() = 0;
  virtual bool is_open() const = 0;

  /// 连通性探测
  virtual bool ping() = 0;

  // ---- 查询 ----

  /// 执行一条语句（同步；调用方负责放到工作线程）。
  /// 对 Redis 等非 SQL 后端，传入的是原生命令文本。
  virtual ResultSet query(const std::string& sql) = 0;

  /// 执行一条带参数的语句（预处理语句，防注入）。
  /// 不支持参数化的后端可返回带 error 的 ResultSet。
  virtual ResultSet query(const std::string& sql,
                          const std::vector<std::string>& params) = 0;

  // ---- 流式查询（超大结果集逐行回调，不整包缓冲）----
  struct StreamQueryResult {
    bool ok = false;
    bool unsupported = false;
    bool stopped = false;  ///< 回调返回 false 提前停止
    std::string error;
    std::vector<ColumnMeta> columns;
    uint64_t elapsed_ms = 0;
    uint64_t row_count = 0;
  };
  /// 每行回调：columns 在首行确定后固定；row 单元格已转为展示文本（NULL 为 "\\N"）。
  /// 回调返回 false 表示提前停止（客户端断开 / 用户取消）。
  using StreamRowCallback = std::function<bool(
      const std::vector<ColumnMeta>&, const std::vector<std::string>&)>;
  virtual bool supports_stream_query() const { return false; }
  virtual StreamQueryResult query_stream(
      const std::string& sql, const std::vector<std::string>& params,
      const StreamRowCallback& on_row) {
    (void)sql; (void)params; (void)on_row;
    StreamQueryResult r;
    r.unsupported = true;
    r.error = "stream query unsupported";
    return r;
  }

  // ---- 会话级事务 ----
  //
  // 默认实现返回 `Unsupported`，与「不支持就以 `ok:false` 明说」的约定一致；
  // 支持事务的后端覆写这些方法。实现方负责：
  //   - 重复 `begin` / 无事务时 `commit`/`rollback` 返回 `Misuse`；
  //   - 普通语句执行前调用 `tx_.prepare_statement(...)`，执行后调用
  //     `tx_.after_statement(...)`，让 `autocommit=false` 与手写事务状态生效；
  //   - 在 `close()` 里对未提交事务执行回滚（并记一行日志）。
  //
  // 事务进行中，同一连接上的其它请求仍按驱动自身的串行锁排队；不改变并发模型。

  virtual TxStatus begin(std::string* err) {
    (void)err;
    return TxStatus::Unsupported;
  }
  virtual TxStatus commit(std::string* err) {
    (void)err;
    return TxStatus::Unsupported;
  }
  virtual TxStatus rollback(std::string* err) {
    (void)err;
    return TxStatus::Unsupported;
  }
  virtual TxStatus set_autocommit(bool enabled, std::string* err) {
    (void)enabled;
    (void)err;
    return TxStatus::Unsupported;
  }

  /// 当前会话的事务状态。不支持的实现返回 `supported=false`。
  struct TxState {
    bool supported = false;
    bool in_transaction = false;
    bool autocommit = true;
    /// 当前事务持续的毫秒数；无事务时为 0。
    uint64_t since_ms = 0;
  };
  virtual TxState tx_state() const { return TxState{}; }

  // ---- 元数据（未实现的后端返回空并置 error）----

  virtual const std::string& last_error() const = 0;

  /// 后端标识："mysql" / "postgres" / "sqlite" / "redis" ...
  virtual std::string backend() const = 0;

  /// 当前连接的数据库名（`.uvb`/`.nb3` 的 Catalog 字段用它）
  virtual std::string database_name() const { return std::string(); }

  /// 切换当前会话的默认数据库/模式（MySQL: USE db；前端在对象树选中库时调用，
  /// 让视图里的 DATABASE() 与数据库功能页默认库都跟随当前选中的库）。
  virtual bool use_database(const std::string& db, std::string* err) {
    (void)db;
    if (err) *err = "该后端不支持切换默认数据库";
    return false;
  }

  /// 会话在服务器侧的标识（MySQL: CONNECTION_ID()，PG: pg_backend_pid()）
  /// 用于取消正在执行的查询。不支持时返回 0。
  virtual uint64_t server_session_id() { return 0; }

  /// 取消该会话上正在跑的查询（从**另一个**连接执行）
  /// 返回 false 表示不支持或失败。
  virtual bool cancel_query(uint64_t session_id, std::string* err) {
    (void)session_id; (void)err; return false;
  }

  // ---- 超时钩子 ----
  //
  // `--connect-timeout` / `--query-timeout` 与请求里的 `timeout_ms` 都经由
  // `src/db/timeout.cpp` 落到下面三个钩子上。后端只要覆写它们，超时机制
  // 对它即生效；能力位见 `DbCapability::Cancellable`。
  //
  // 查询中断的语义：到点后用**一条独立连接**执行取消语句
  // （MySQL `KILL QUERY <id>` / PG `pg_cancel_backend(<pid>)`）。取消只中断
  // 当前语句，连接本身必须仍然可用。
  //
  // 当前只有 MySQL / MariaDB / PostgreSQL 支持；SQLite / ODBC / Redis /
  // MongoDB 没有可跨连接取消的服务器侧会话标识，`supports_cancel()` 返回
  // false，显式请求超时时路由会如实回「该后端不支持查询超时」。

  /// 该后端是否支持协作取消（含「有服务器侧会话标识」这一前提）。
  virtual bool supports_cancel() const { return false; }

  /// 用一条独立连接取消该会话上正在执行的语句。成功后连接仍可继续使用。
  /// `sql_used` 非空时写回实际执行的取消语句（`/api/cancel` 会回给调用方）。
  virtual bool cancel_running_query(std::string* err,
                                    std::string* sql_used = nullptr) {
    (void)err;
    (void)sql_used;
    return false;
  }

  /// 执行 INSERT 并取会话侧的自增值。
  ///
  /// `query(sql, params)` 只回影响行数，拿不到自增主键；需要「插入后回填 id」
  /// 的调用方用这个。语义：
  ///   - 成功返回 true；
  ///   - `id` 驱动/后端拿不到时清空（**不要**把它编成 "0"）；
  ///   - 默认实现退回 `query(sql, params)`，`id` 留空，行为与不支持的后端一致。
  virtual bool insert_and_get_id(const std::string& sql,
                                 const std::vector<std::string>& params,
                                 std::string* id, std::string* err) {
    ResultSet rs = query(sql, params);
    if (!rs.ok) { *err = rs.error; return false; }
    id->clear();
    return true;
  }

  // ---- 多语句 ----
  //
  // **为什么是客户端切分**
  // libuvcpp 的 `uvcpp_db_client` 只公开「一条语句 → 一个结果集」：它会
  // 把同一批里的后续结果集 drain 掉，且不交出 `MYSQL*` / `PGconn*` /
  // `sqlite3*` 句柄，`mysql_next_result()` / `PQgetResult()` /
  // `SQLMoreResults()` 那一层在这里够不着。所以 uvcat 按**方言**把 SQL 切准
  // （`sql_split.h`），再逐条走本会话的 `query()`。
  //
  // 方言差异收在切分器里：MySQL 的 `#` 注释、PostgreSQL 的美元引用与可嵌套
  // 块注释、SQL Server 的 `[ ]`；Oracle 本来就不接受多语句，也只能这样逐条
  // 执行。`atomic=true` 时用会话事务把整批包起来（失败回滚）。

  /// 多语句执行的结果。
  struct MultiResult {
    std::vector<ResultSet> results;  ///< 成功执行的每条语句的结果（按顺序）
    bool ok = false;
    bool unsupported = false;   ///< 该后端不是 SQL（Redis / Mongo）
    bool atomic = false;        ///< 是否按请求包了事务
    bool rolled_back = false;   ///< atomic 且失败时是否真回滚了
    /// 失败是否定位到某一条语句（执行期失败）。切分 / 参数校验 / 会话状态等
    /// 前置错误为 false —— 那时没有「第几条」可言。
    bool has_failed_index = false;
    size_t failed_index = 0;    ///< 失败语句的下标（has_failed_index 时有效）
    size_t total = 0;           ///< 切出来的语句条数
    uint64_t elapsed_ms = 0;
    std::string error;
  };

  /// 执行多语句。`params` 非空时只允许单条语句（参数无法映射到多条）。
  /// 失败时 `results` 里保留**失败之前**已成功执行的语句结果。
  ///
  /// 默认实现：按 `backend()` 选方言切分，然后逐条调用 `query()`；
  /// `atomic=true` 用 `begin()/commit()/rollback()` 包整体。非 SQL 后端
  /// （Redis / Mongo）返回 `unsupported`，由路由如实回给调用方。
  virtual MultiResult query_multi(const std::string& sql,
                                  const std::vector<std::string>& params,
                                  bool atomic);

  /// 该后端支持的能力集合
  virtual DbCapability capabilities() const {
    return DbCapability::Sql;
  }

  // ---- 批量写入（导入用） ----
  //
  // 导入一次要写几百万行。逐行 `query(sql, params)` 每条都要 prepare、
  // 每条一次往返；`execute_batch` 把同一条 SQL 只 prepare 一次、逐行换绑定值。

  /// 批量写入里的一个参数：文本值或 NULL。参数是**位置参数**，
  /// `sql` 用后端占位符（`?` / `$n` / `:n`），与 `query(sql, params)` 一致。
  struct BatchValue {
    BatchValue() : is_null(true) {}
    explicit BatchValue(std::string text_) : text(std::move(text_)), is_null(false) {}
    std::string text;
    bool is_null;
  };

  /// 批量执行同一形状、同一占位符个数的语句：只 prepare 一次，逐行换绑定值。
  ///
  /// 这是导入几百万行时唯一可行的写入方式 —— 逐行 `query(sql, params)` 每条
  /// 都要 prepare。`null` 通过 `BatchValue` 表达，因此 NULL 与空串仍可区分
  /// （`query(sql, params)` 的字符串绑定做不到这一点）。
  ///
  /// `atomic=true` 时整批一个事务：任一行失败 → 回滚，`affected` 归零。
  /// `atomic=false` 交给后端自动提交（调用方自己包事务时用这种）。
  /// 两种模式都停在第一个失败行；失败时 `failed_index` 是批内下标。
  ///
  /// 默认实现返回 `ok=false` + "该后端不支持批量写入"：MongoDB / Redis 没有
  /// 参数化 SQL，导入在进这一层之前已按能力位拒绝；SQL 后端各自覆写快路。
  struct BatchWriteResult {
    bool ok = false;
    size_t failed_index = 0;   ///< ok=false 且 failed_index < rows.size() 时有效
    uint64_t affected = 0;
    std::string error;
  };
  virtual BatchWriteResult execute_batch(
      const std::string& sql,
      const std::vector<std::vector<BatchValue>>& rows,
      bool atomic = true);
};

/// 创建会话。未实现的后端返回 nullptr。
std::unique_ptr<DbSession> make_session(DbKind kind);

/// PostgreSQL 会话工厂（定义在 pg_backend.cpp）
std::unique_ptr<DbSession> make_pg_session();

/// MongoDB 会话工厂（定义在 mongo_backend.cpp）
std::unique_ptr<DbSession> make_mongo_session();

/// ODBC 会话工厂（SQL Server / Oracle，定义在 odbc_backend.cpp）
std::unique_ptr<DbSession> make_odbc_session();

/// Redis 会话工厂（定义在 redis_backend.cpp）
std::unique_ptr<DbSession> make_redis_session();

/// SQLite 会话工厂（定义在 sqlite_backend.cpp）
std::unique_ptr<DbSession> make_sqlite_session();

/// 该后端在**当前构建**里是否可用（用于 /api/backends）
bool backend_available(DbKind kind);

}  // namespace uvcat

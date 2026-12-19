#pragma once
/**
 * 查询历史 —— 记录用户发起的查询，重启后仍可回看、检索与回放。
 *
 * 设计要点
 * --------
 *   - 内存环形缓冲，容量默认 200（`--history-size`），满了淘汰最旧的一条。
 *   - 落盘：<data-dir>/history.jsonl，每行一条 JSON，追加写、权限 0600；
 *     启动时**只从文件尾部倒读**最后 capacity 条，不把整个文件读进内存
 *     （历史会越来越长）。坏行跳过。
 *   - 每条记录有稳定的 `id`：取该行在文件里的起始字节偏移 + 1。这样不
 *     依赖启动时数遍整个文件，老行（没有 `id` 字段）也能在加载时按偏移
 *     补出一个稳定、唯一、随写入单调递增的 id；`before_id` 翻页与
 *     `POST /api/history/replay {id}` 都直接用它。
 *   - 只记录**用户发起**的查询（`/api/query`、`/api/query/page`、SQL 导入
 *     的每条语句）；元数据查询等内部语句不记录。
 *   - SQL 超过 2 KB 时按 UTF-8 边界截断，并置 `truncated=true`。
 *   - `list()` 支持按 SQL 子串（`q`）、库（`database`）、表（`table`）、
 *     最小耗时（`min_ms`）、成败（`ok`）过滤，并按 `before_id` 翻页。
 *     过滤只在内存窗口（即文件尾部 capacity 行）内进行，不会为每次请求
 *     重读文件。
 *   - `at()` / 列表里的 `index` 仍以「最新一条为 0」的倒序为准（兼容旧
 *     接口）；新代码优先用 `id`。
 *   - 所有方法同步、内部加锁，可在工作线程（查询执行完）或事件循环线程
 *     （路由）调用。
 */
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

/// 一条历史记录
struct QueryHistoryEntry {
  uint64_t    id = 0;           ///< 稳定 id（jsonl 行的起始偏移 + 1）
  std::string username;         ///< 发起查询的认证主体（用户名 / apikey:name；旧数据为空）
  std::string ts;               ///< ISO-8601 UTC，毫秒精度
  std::string connection_id;
  std::string connection_name;  ///< 保存的连接名；临时连接为空
  std::string connection_kind;  ///< mysql / postgres / sqlite / …
  std::string database;         ///< 执行时连接的库（后端报告的 database_name）
  std::string sql;
  uint64_t    elapsed_ms = 0;
  bool        ok = false;
  std::string error;            ///< ok=false 时的原因
  std::string error_code;       ///< 稳定错误码（query_timeout / unsupported / …）
  uint64_t    rows = 0;
  std::string source;           ///< query / page / import
  bool        truncated = false;///< sql 是否因超长被截断
  std::vector<std::string> tables;  ///< 从 SQL 粗解析出的表名；解析失败为空
};

/// 列表里的一行：`index` 是该条在**完整倒序列表**里的下标（最新为 0），
/// 与 `at()` 的旧下标一致；过滤不会改变它。
struct QueryHistoryRow {
  QueryHistoryRow() : index(0) {}
  QueryHistoryRow(size_t index_, QueryHistoryEntry entry_)
      : index(index_), entry(std::move(entry_)) {}
  size_t            index;
  QueryHistoryEntry entry;
};

/// `GET /api/history` 的过滤条件。字段语义见 include 顶部说明。
struct QueryHistoryFilter {
  std::string q;              ///< SQL 子串（大小写不敏感）
  std::string database;       ///< 库名（大小写不敏感，精确匹配）
  std::string table;          ///< 表名（大小写不敏感；含 schema 前缀时比后缀）
  bool        has_min_ms = false;
  uint64_t    min_ms = 0;     ///< elapsed_ms >= min_ms
  int         ok = -1;        ///< -1 不过滤 / 0 只看失败 / 1 只看成功
  bool        has_before_id = false;
  uint64_t    before_id = 0;  ///< 只返回 id < before_id 的记录
  size_t      limit = 50;
  size_t      offset = 0;     ///< 旧接口兼容；与 before_id 同用时在过滤后偏移
};

class QueryHistory {
 public:
  /// SQL 最大字节数；超出截断并标记
  static constexpr size_t kMaxSqlBytes = 2048;

  /// 从 SQL 里粗解析表名。识别 FROM / JOIN / UPDATE / INTO / TABLE 后的
  /// 标识符（支持 `schema.table` 与引号标识符）；无法解析时返回空数组。
  static std::vector<std::string> extract_tables(const std::string& sql);

  /// now_iso8601_ms 供记录方生成与其他接口一致的时间戳
  static std::string now_iso8601_ms();

  QueryHistory(std::string data_dir, size_t capacity);

  QueryHistory(const QueryHistory&) = delete;
  QueryHistory& operator=(const QueryHistory&) = delete;

  /// 从 history.jsonl 尾部倒读最后 capacity 条。文件不存在视为空历史。
  /// 坏行跳过并记入 *warn（不阻塞启动）；返回 false 表示文件存在但读不了。
  bool load(std::string* warn);

  /// 追加一条。SQL 超 2 KB 会截断；`capacity()==0` 时直接丢弃（不落盘）。
  /// 落盘时就地写入 `id`，内存与文件始终一致。
  void record(QueryHistoryEntry entry);

  /// 按条件过滤取倒序列表（0 = 最新）。`*total` 为过滤后的总条数（分页前）。
  /// 每行的 `index` 仍是完整列表里的下标。
  std::vector<QueryHistoryRow> list(const QueryHistoryFilter& filter,
                                    size_t* total) const;

  /// 按稳定 `id` 取一条；不在内存窗口内返回 false。
  bool find_by_id(uint64_t id, QueryHistoryEntry* out) const;

  /// 按「最新为 0」的下标取一条（兼容旧接口）；越界返回 false。
  bool at(size_t index_from_newest, QueryHistoryEntry* out) const;

  /// 清空内存并截断文件；返回清掉的条数。
  size_t clear();
  /// 磁盘文件被外部删除后清空内存（不触碰文件）。
  void forget_file();

  size_t size() const;
  size_t capacity() const { return capacity_; }
  std::string path() const { return path_; }

 private:
  /// 追加一行并就地回填 `id`；返回 false 表示写入失败（id 仍尽量分配）。
  bool append_locked(QueryHistoryEntry* e);
  static void truncate_sql(QueryHistoryEntry* e);

  mutable std::mutex mu_;
  std::string data_dir_;
  std::string path_;
  size_t capacity_ = 200;
  /// 下一条记录的行偏移 + 1；加载后等于文件长度 + 1。
  uint64_t next_id_ = 1;
  /// 最旧在前、最新在后；back() 即最新一条。
  std::deque<QueryHistoryEntry> entries_;
};

}  // namespace uvcat

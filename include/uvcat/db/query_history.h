#include <utility>
#pragma once
/**
 * 查询历史 —— 记录用户发起的查询，重启后仍可回看。
 *
 * 设计要点
 * --------
 *   - 内存环形缓冲，容量默认 200（`--history-size`），满了淘汰最旧的一条。
 *   - 落盘：<data-dir>/history.jsonl，每行一条 JSON，追加写、权限 0600；
 *     启动时只读回最后 capacity 条。文件不会被自动裁剪 —— 历史很长时
 *     文件里有旧记录，但内存与接口只暴露最近 capacity 条。
 *   - 只记录**用户发起**的查询（`/api/query`、`/api/query/page`、SQL 导入
 *     的每条语句）；元数据查询等内部语句不记录。
 *   - SQL 超过 4 KB 时按 UTF-8 边界截断，并置 `truncated=true`。
 *   - 接口返回与 replay 下标都以「最新一条为 0」的倒序为准。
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
  std::string ts;               ///< ISO-8601 UTC，毫秒精度
  std::string connection_id;
  std::string connection_name;  ///< 保存的连接名；临时连接为空
  std::string sql;
  uint64_t    elapsed_ms = 0;
  bool        ok = false;
  std::string error;            ///< ok=false 时的原因
  uint64_t    rows = 0;
  std::string source;           ///< query / page / import
  bool        truncated = false;///< sql 是否因超长被截断
};

/// 列表里的一行：`index` 是该条在**完整倒序列表**里的下标（最新为 0），
/// 与 `at()` / `replay` 的下标一致；`ok_only` 过滤不会改变它。
struct QueryHistoryRow {
  QueryHistoryRow() : index(0) {}
  QueryHistoryRow(size_t index_, QueryHistoryEntry entry_) : index(std::move(index_)), entry(std::move(entry_)) {}
  size_t            index;
  QueryHistoryEntry entry;
};

class QueryHistory {
 public:
  /// SQL 最大字节数；超出截断并标记
  static constexpr size_t kMaxSqlBytes = 4096;

  /// format_ts 供记录方生成与其他接口一致的时间戳
  static std::string now_iso8601_ms();

  QueryHistory(std::string data_dir, size_t capacity);

  QueryHistory(const QueryHistory&) = delete;
  QueryHistory& operator=(const QueryHistory&) = delete;

  /// 从 history.jsonl 读回最后 capacity 条。文件不存在视为空历史。
  /// 坏行跳过并记入 *warn（不阻塞启动）；返回 false 表示文件存在但读不了。
  bool load(std::string* warn);

  /// 追加一条。SQL 超 4 KB 会截断；`capacity()==0` 时直接丢弃（不落盘）。
  void record(QueryHistoryEntry entry);

  /// 倒序取列表（0 = 最新）。`*total` 为过滤后的总条数（分页前）。
  /// 每行的 `index` 仍是完整列表里的下标，可直接喂给 `at()` / replay。
  std::vector<QueryHistoryRow> list(size_t limit, size_t offset,
                                    bool ok_only, size_t* total) const;

  /// 按「最新为 0」的下标取一条；越界返回 false。
  bool at(size_t index_from_newest, QueryHistoryEntry* out) const;

  /// 清空内存并截断文件；返回清掉的条数。
  size_t clear();

  size_t size() const;
  size_t capacity() const { return capacity_; }
  std::string path() const { return path_; }

 private:
  void append_locked(const QueryHistoryEntry& e);
  static void truncate_sql(QueryHistoryEntry* e);

  mutable std::mutex mu_;
  std::string data_dir_;
  std::string path_;
  size_t capacity_ = 200;
  /// 最旧在前、最新在后；back() 即最新一条。
  std::deque<QueryHistoryEntry> entries_;
};

}  // namespace uvcat

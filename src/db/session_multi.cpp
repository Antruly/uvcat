/**
 * `DbSession::query_multi()` 的默认实现 —— 所有 SQL 后端共用。
 *
 * 为什么放在基类默认实现里：切分与「逐条执行」与具体驱动无关；各后端已有的
 * `query()` 已经包含事务钩子（`TxControl::prepare_statement` /
 * `after_statement`）、字符集、取消、错误文案这些细节。多语句只是把它们按
 * 顺序串起来，没有任何一家需要自己的循环。
 *
 * 单条语句（切出来只有一条）走的就是原来的 `query()` 路径，行为逐字节不变：
 * `columns` / `rows` 仍是那一条的结果集，老客户端不受影响。
 */
#include "uvcat/db/session.h"
#include "uvcat/db/sql_split.h"

#include <chrono>

namespace uvcat {

namespace {

uint64_t elapsed_ms_since_multi(
    const std::chrono::steady_clock::time_point& t0) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0).count());
}

}  // namespace

DbSession::MultiResult DbSession::query_multi(
    const std::string& sql, const std::vector<std::string>& params,
    bool atomic) {
  MultiResult out;
  const auto t0 = std::chrono::steady_clock::now();

  // 非 SQL 后端（Redis / Mongo）没有「分号切语句」这回事，如实说不支持。
  if (!has_cap(capabilities(), DbCapability::Sql)) {
    out.unsupported = true;
    out.error = "该后端不支持 SQL 多语句";
    return out;
  }

  const SqlDialect dialect = dialect_for_backend(backend());
  std::vector<SqlFragment> frags;
  if (!split_sql(sql, dialect, &frags, &out.error)) {
    out.atomic = atomic;
    return out;
  }
  out.total = frags.size();

  // 参数只能对应一条语句：给了 params 就不能是多条。
  if (!params.empty() && frags.size() != 1) {
    out.error = "带参数（params）的请求只能包含一条语句";
    out.atomic = atomic;
    return out;
  }

  if (frags.empty()) {
    // 只有空白 / 注释：等同于执行了一条「什么也不做」的语句，成功、0 个结果。
    out.ok = true;
    out.atomic = atomic;
    out.elapsed_ms = elapsed_ms_since_multi(t0);
    return out;
  }

  // atomic：整批包一个事务。用户自己已经开着事务时用保存点语义会更复杂，
  // 这里明确要求「没有在事务里」—— 在事务里请求 atomic 属于调用方用错。
  out.atomic = atomic;
  if (atomic) {
    if (tx_state().in_transaction) {
      out.error = "atomic=true 不能在已经开启的事务里使用";
      out.elapsed_ms = elapsed_ms_since_multi(t0);
      return out;
    }
    std::string terr;
    const TxStatus bs = begin(&terr);
    if (bs != TxStatus::Ok) {
      out.error = terr.empty() ? "无法开启事务" : terr;
      out.elapsed_ms = elapsed_ms_since_multi(t0);
      return out;
    }
  }

  for (size_t i = 0; i < frags.size(); ++i) {
    ResultSet rs = params.empty() ? query(frags[i].text)
                                  : query(frags[i].text, params);
    if (!rs.ok) {
      out.failed_index = i;
      out.has_failed_index = true;
      out.error = rs.error;
      out.ok = false;
      if (atomic) {
        std::string rerr;
        // 回滚失败不覆盖原来的失败原因（那个才是调用方要看的）。
        out.rolled_back = (rollback(&rerr) == TxStatus::Ok);
      }
      out.elapsed_ms = elapsed_ms_since_multi(t0);
      return out;
    }
    out.results.push_back(std::move(rs));
  }

  if (atomic) {
    std::string cerr;
    if (commit(&cerr) != TxStatus::Ok) {
      out.ok = false;
      out.error = cerr.empty() ? "提交事务失败" : cerr;
      std::string rerr;
      out.rolled_back = (rollback(&rerr) == TxStatus::Ok);
      out.elapsed_ms = elapsed_ms_since_multi(t0);
      return out;
    }
  }

  out.ok = true;
  out.elapsed_ms = elapsed_ms_since_multi(t0);
  return out;
}

DbSession::BatchWriteResult DbSession::execute_batch(
    const std::string& sql, const std::vector<std::vector<BatchValue>>& rows,
    bool atomic) {
  (void)sql;
  (void)rows;
  (void)atomic;
  BatchWriteResult out;
  out.error = "该后端不支持批量写入（没有参数化 SQL）";
  return out;
}

}  // namespace uvcat

#include "uvcat/db/timeout.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <thread>

namespace uvcat {

namespace {

using Clock = std::chrono::steady_clock;

bool is_auth_text(const std::string& lower) {
  // MySQL / MariaDB：Access denied for user ... (using password: YES)
  // PostgreSQL：password authentication failed / no pg_hba.conf entry
  return lower.find("access denied") != std::string::npos ||
         lower.find("password authentication failed") != std::string::npos ||
         lower.find("authentication failed") != std::string::npos ||
         lower.find("no pg_hba.conf entry") != std::string::npos ||
         lower.find("unknown user") != std::string::npos ||
         lower.find("authentication plugin") != std::string::npos;
}

std::string lower_copy(const std::string& s) {
  std::string out = s;
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

}  // namespace

bool looks_like_auth_failure(const std::string& error) {
  return is_auth_text(lower_copy(error));
}

OpenSessionResult open_session_with_timeout(std::unique_ptr<DbSession> session,
                                            const ConnectionSpec& spec,
                                            int timeout_ms) {
  OpenSessionResult r;
  if (!session) {
    r.code = "open_failed";
    r.error = "backend not available: " + std::string(to_string(spec.kind));
    return r;
  }

  auto classify = [&r](const std::string& raw) {
    if (looks_like_auth_failure(raw)) {
      r.code = "auth_failed";
      r.error = "认证失败：" + raw;
    } else {
      r.code = "open_failed";
      r.error = raw.empty() ? "连接失败" : raw;
    }
  };

  // 先把超时告诉驱动（libuvcpp 目前把建连超时写死，这一调对它无效）；
  // 真正的期限由下面的看守线程兜住，将来上游支持时这里不改结构即可生效。
  if (timeout_ms <= 0) {
    DbSession* raw = session.get();
    r.ok = raw->open(spec);
    if (!r.ok) {
      classify(raw->last_error());
      return r;
    }
    r.session = std::move(session);
    return r;
  }

  // `timeout_ms > 0`（含全局默认）时用一条 detached 线程套期限。不用
  // `std::async`：它返回的 future 在析构时会**等任务跑完**，超时就变成
  // 「等满建连耗时再返回」。这里用 promise + detached thread，超时后直接
  // 返回，线程自己收尾；`job` 由线程持有，保证 session 活得比请求久。
  struct OpenJob {
    std::shared_ptr<std::unique_ptr<DbSession>> session;
    ConnectionSpec spec;
    std::promise<bool> promise;
    std::future<bool> future = promise.get_future();
  };
  auto job = std::make_shared<OpenJob>();
  job->session = std::make_shared<std::unique_ptr<DbSession>>(std::move(session));
  job->spec = spec;
  std::thread([job]() {
    bool ok = false;
    try {
      ok = (*job->session)->open(job->spec);
    } catch (...) {
      ok = false;
    }
    try {
      job->promise.set_value(ok);
    } catch (...) {
      // promise 已被放弃（调用方超时返回）：什么也不用做。
    }
  }).detach();

  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  const auto wait_r = job->future.wait_until(deadline);
  if (wait_r != std::future_status::ready) {
    // 超时：不把 session 交回调用方（此时它仍可能在被使用）。
    // job 由 detached 线程持有，线程结束后自然析构。
    r.timed_out = true;
    r.code = "connect_timeout";
    r.error = std::string(kConnectTimeoutText) + "（超过 " +
              std::to_string(timeout_ms) + " ms 未建立连接）";
    return r;
  }

  r.ok = job->future.get();
  if (!r.ok) {
    classify((*job->session)->last_error());
    r.session.reset();  // 失败时不把半开连接交出去
    return r;
  }
  r.session = std::move(*job->session);
  return r;
}

TimedQueryResult run_query_with_timeout(DbSession& session,
                                        const std::string& sql,
                                        const std::vector<std::string>& params,
                                        int timeout_ms,
                                        bool explicit_timeout) {
  TimedQueryResult out;
  auto run = [&]() {
    return params.empty() ? session.query(sql) : session.query(sql, params);
  };

  if (timeout_ms <= 0) {
    out.rs = run();
    return out;
  }

  if (!session.supports_cancel()) {
    // 该后端没有跨连接取消的服务器侧会话标识。
    //   - 调用方显式请求了超时（请求里的 `timeout_ms`）→ 如实拒绝，不执行、
    //     不动连接；
    //   - 只是全局 `--query-timeout` 的默认值 → 退化成普通查询（不能让一条
    //     默认值把该后端上的所有查询都拒掉）。
    if (explicit_timeout) {
      out.unsupported = true;
      out.rs.ok = false;
      out.rs.error = "该后端不支持查询超时";
    } else {
      out.rs = run();
    }
    return out;
  }

  // 查询在工作线程上同步跑；到点后在看门狗线程上用独立连接中断它。
  //
  // 边界竞态：查询恰好在期限那一刻完成时，看门狗可能已经决定发取消，取消
  // 语句晚几毫秒才到（开独立连接需要时间）。此时结果仍按超时报告 —— 它确实
  // 超过了期限。同一连接上的下一条请求不会在本次调用返回前开始（工作项在
  // `watchdog.join()` 之后才结束），所以不会被误伤。
  std::atomic<bool> finished{false};
  bool timed_out = false;
  std::string cancel_err;
  bool cancel_ok = false;

  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  std::thread watchdog([&]() {
    // 粒度 20ms，对超时语义足够；`finished` 是原子量。
    while (!finished.load()) {
      const auto now = Clock::now();
      if (now >= deadline) {
        timed_out = true;                 // 主线程 join 之后才读，无需原子
        std::string err;
        cancel_ok = session.cancel_running_query(&err);
        cancel_err = err;
        break;
      }
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - now).count();
      std::this_thread::sleep_for(std::chrono::milliseconds(
          std::min<long long>(left > 0 ? left : 1, 20)));
    }
  });

  out.rs = run();
  finished = true;
  watchdog.join();

  if (timed_out) {
    out.timed_out = true;
    out.cancel_ok = cancel_ok;
    out.cancel_error = cancel_err;
    // 是否超时以看门狗为准：MySQL 的 `SELECT SLEEP(n)` 被 KILL QUERY 打断
    // 时客户端库会把它当正常返回（SLEEP 返回 1），此时驱动报 ok:true。
    out.rs.ok = false;
    out.rs.columns.clear();
    out.rs.rows.clear();
    out.rs.affected_rows = 0;
    out.rs.error = "查询超时 " + std::to_string(timeout_ms) + " ms" +
                   (cancel_ok ? "（已被中断）"
                              : "（中断失败：" + cancel_err + "）");
  }
  return out;
}

}  // namespace uvcat

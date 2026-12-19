/**
 * 调度时间模型单测 —— 纯时间函数，不连数据库、不起服务。
 *
 * 覆盖：间隔单位/秒级间隔、每周固定时间（跨天/跨周）、指定日期时间、
 * 次数限制、本地时区换算与校验错误。
 *
 * 用法：uvcat-schedule-test [--verbose]；退出码 0 全过、1 有失败。
 */
#include "schedule_time.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

using namespace uvcat;

namespace {

int g_pass = 0;
int g_fail = 0;
bool g_verbose = false;

void check(const char* name, bool cond, const std::string& detail = "") {
  if (cond) {
    ++g_pass;
    if (g_verbose) std::printf("  [PASS] %s\n", name);
  } else {
    ++g_fail;
    std::printf("  [FAIL] %s %s\n", name, detail.c_str());
  }
}

int64_t local_epoch(int y, int mo, int d, int h, int mi, int s) {
  int64_t out = 0;
  local_epoch_from_parts(y, mo, d, h, mi, s, &out);
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--verbose") == 0) g_verbose = true;
  }
  setenv("TZ", "UTC", 1);
  tzset();

  std::printf("uvcat 调度时间模型单测\n");

  // ---------- 间隔单位 ----------
  check("unit second", normalize_interval_unit("second") == "second");
  check("unit s", normalize_interval_unit("s") == "second");
  check("unit minute", normalize_interval_unit("minute") == "minute");
  check("unit hours", normalize_interval_unit("Hours") == "hour");
  check("unit day", normalize_interval_unit("day") == "day");
  check("unit invalid", normalize_interval_unit("week").empty());
  long long mult = 0;
  check("unit minute multiplier",
        normalize_interval_unit("minute", &mult) == "minute" && mult == 60);
  check("unit day multiplier",
        normalize_interval_unit("day", &mult) == "day" && mult == 86400);

  // ---------- 时间 / 日期解析 ----------
  int h = -1, m = -1, s = -1;
  std::string tnorm;
  check("time HH:MM:SS",
        parse_time_of_day("03:30:05", &h, &m, &s, &tnorm) && h == 3 &&
            m == 30 && s == 5 && tnorm == "03:30:05");
  check("time normalized short",
        parse_time_of_day("3:5", &h, &m, &s, &tnorm) && h == 3 && m == 5 &&
            s == 0 && tnorm == "03:05:00");
  check("time rejects 24h", !parse_time_of_day("24:00:00", &h, &m, &s, nullptr));
  check("time rejects minute 60",
        !parse_time_of_day("03:60:00", &h, &m, &s, nullptr));
  int y = 0, mo = 0, d = 0;
  check("date valid", parse_calendar_date("2026-12-25", &y, &mo, &d) &&
                          y == 2026 && mo == 12 && d == 25);
  check("date leap valid", parse_calendar_date("2024-02-29", &y, &mo, &d));
  check("date non-leap invalid", !parse_calendar_date("2025-02-29", &y, &mo, &d));
  check("date month invalid", !parse_calendar_date("2026-13-01", &y, &mo, &d));

  // ---------- 校验：间隔 2 秒（不受旧 60 秒限制） ----------
  {
    ScheduleSpec sp;
    sp.mode = "interval";
    sp.interval_value = 2;
    sp.interval_unit = "second";
    std::string err;
    check("validate 2s interval ok", validate_schedule_spec(&sp, 1000, &err),
          err);
    check("2s interval_sec=2", sp.interval_sec == 2);
    check("next due 2s", compute_next_due(sp, 1000, false) == 1002);
    check("next due after trigger 2s", compute_next_due(sp, 1000, true) == 1002);
  }
  {
    ScheduleSpec sp;
    sp.mode = "interval";
    sp.interval_value = 5;
    sp.interval_unit = "minute";
    sp.max_runs = 3;
    sp.runs_done = 2;
    std::string err;
    check("validate 5min x3 ok", validate_schedule_spec(&sp, 1000, &err), err);
    check("5min interval_sec=300", sp.interval_sec == 300);
    check("not completed at 2/3", !schedule_completed(sp));
    sp.runs_done = 3;
    check("completed at 3/3", schedule_completed(sp));
    check("completed -> next 0", compute_next_due(sp, 1000, false) == 0);
  }
  {
    ScheduleSpec sp;
    sp.mode = "interval";
    sp.interval_value = 5;
    sp.interval_unit = "week";
    std::string err;
    check("invalid unit rejected", !validate_schedule_spec(&sp, 1000, &err) &&
                                        err.find("间隔单位") != std::string::npos,
          err);
  }
  {
    ScheduleSpec sp;
    sp.mode = "interval";
    sp.interval_value = 0;
    sp.interval_unit = "second";
    std::string err;
    check("zero value rejected", !validate_schedule_spec(&sp, 1000, &err), err);
  }
  {
    ScheduleSpec sp;
    sp.mode = "interval";
    sp.interval_value = 1;
    sp.interval_unit = "second";
    sp.max_runs = -1;
    std::string err;
    check("negative max_runs rejected",
          !validate_schedule_spec(&sp, 1000, &err), err);
  }

  // ---------- 校验 + 下次触发：每周 ----------
  {
    const int64_t mon_0300 = local_epoch(2026, 12, 21, 3, 0, 0);
    ScheduleSpec sp;
    sp.mode = "weekly";
    sp.weekdays.push_back(3);
    sp.weekdays.push_back(1);
    sp.weekdays.push_back(1);
    sp.time = "3:30";
    std::string err;
    check("validate weekly ok", validate_schedule_spec(&sp, mon_0300, &err),
          err);
    check("weekly sorted/dedup weekdays",
          sp.weekdays.size() == 2 && sp.weekdays[0] == 1 &&
              sp.weekdays[1] == 3);
    check("weekly normalized time", sp.time == "03:30:00");
    const int64_t next = compute_next_due(sp, mon_0300, false);
    check("weekly next Monday 03:30", next == local_epoch(2026, 12, 21, 3, 30, 0),
          std::to_string(next));
    const int64_t mon_0331 = local_epoch(2026, 12, 21, 3, 30, 1);
    const int64_t next_after =
        compute_next_due(sp, mon_0331, true);
    check("weekly after trigger -> Wednesday 03:30",
          next_after == local_epoch(2026, 12, 23, 3, 30, 0),
          std::to_string(next_after));
    // 跨周：周五中午找下周一
    ScheduleSpec monday = sp;
    monday.weekdays.assign(1, 1);
    const int64_t fri = local_epoch(2026, 12, 25, 12, 0, 0);
    check("weekly cross week -> next Monday",
          compute_next_due(monday, fri, false) ==
              local_epoch(2026, 12, 28, 3, 30, 0));
    // 跨年
    const int64_t dec31 = local_epoch(2026, 12, 31, 12, 0, 0);
    check("weekly cross year -> 2027-01-04",
          compute_next_due(monday, dec31, false) ==
              local_epoch(2027, 1, 4, 3, 30, 0));
    ScheduleSpec empty;
    empty.mode = "weekly";
    empty.time = "03:30:00";
    std::string err2;
    check("weekly empty weekdays rejected",
          !validate_schedule_spec(&empty, mon_0300, &err2), err2);
    ScheduleSpec badwd;
    badwd.mode = "weekly";
    badwd.weekdays.push_back(8);
    badwd.time = "03:30:00";
    std::string err3;
    check("weekly weekday 8 rejected",
          !validate_schedule_spec(&badwd, mon_0300, &err3), err3);
    ScheduleSpec badtime;
    badtime.mode = "weekly";
    badtime.weekdays.push_back(1);
    badtime.time = "25:00:00";
    std::string err4;
    check("weekly bad time rejected",
          !validate_schedule_spec(&badtime, mon_0300, &err4), err4);
  }

  // ---------- 校验 + 下次触发：指定日历日期时间 ----------
  {
    const int64_t now = local_epoch(2026, 12, 20, 12, 0, 0);
    ScheduleSpec sp;
    sp.mode = "date";
    sp.date = "2026-12-25";
    sp.time = "08:00:00";
    std::string err;
    check("validate future date ok", validate_schedule_spec(&sp, now, &err),
          err);
    check("date defaults max_runs=1", sp.max_runs == 1);
    const int64_t target = local_epoch(2026, 12, 25, 8, 0, 0);
    check("date next equals target", compute_next_due(sp, now, false) == target);
    check("date after trigger -> 0", compute_next_due(sp, now, true) == 0);
    sp.runs_done = 1;
    check("date completed after run", schedule_completed(sp) &&
                                          compute_next_due(sp, now, false) == 0);
  }
  {
    const int64_t now = local_epoch(2026, 12, 20, 12, 0, 0);
    ScheduleSpec past;
    past.mode = "date";
    past.date = "2026-12-20";
    past.time = "11:59:59";
    std::string err;
    check("past date rejected", !validate_schedule_spec(&past, now, &err) &&
                                    err.find("不能早于") != std::string::npos,
          err);
    ScheduleSpec bad;
    bad.mode = "date";
    bad.date = "2026-02-30";
    bad.time = "08:00:00";
    std::string err2;
    check("invalid calendar date rejected",
          !validate_schedule_spec(&bad, now, &err2), err2);
    ScheduleSpec many;
    many.mode = "date";
    many.date = "2026-12-25";
    many.time = "08:00:00";
    many.max_runs = 2;
    std::string err3;
    check("date max_runs>1 rejected",
          !validate_schedule_spec(&many, now, &err3), err3);
  }

  // ---------- 时区（本地时区 -> epoch 再还原） ----------
  {
    int yy = 0, mm = 0, dd = 0, hh = 0, mi = 0, ss = 0, wd = 0;
    const int64_t t = local_epoch(2026, 12, 21, 3, 30, 0);
    local_parts_from_epoch(t, &yy, &mm, &dd, &hh, &mi, &ss, &wd);
    check("local parts roundtrip",
          yy == 2026 && mm == 12 && dd == 21 && hh == 3 && mi == 30 &&
              ss == 0 && wd == 1);
    // 切换到东八区再验证同一本地墙钟换算
    setenv("TZ", "Asia/Shanghai", 1);
    tzset();
    const int64_t cst = local_epoch(2026, 12, 21, 3, 30, 0);
    check("Asia/Shanghai offset +8h", t - cst == 8 * 3600,
          std::to_string(t - cst));
    setenv("TZ", "UTC", 1);
    tzset();
  }

  check("iso8601 epoch 0", iso8601_utc(0) == "1970-01-01T00:00:00Z",
        iso8601_utc(0));

  std::printf("PASS %d  FAIL %d\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

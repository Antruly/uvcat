#include "schedule_time.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>

namespace uvcat {

const char* const kScheduleModeInterval = "interval";
const char* const kScheduleModeWeekly = "weekly";
const char* const kScheduleModeDate = "date";

namespace {

std::string trim_copy(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' ||
                          s[a] == '\r'))
    ++a;
  size_t b = s.size();
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' ||
                   s[b - 1] == '\n' || s[b - 1] == '\r'))
    --b;
  return s.substr(a, b - a);
}

std::string lower_copy(const std::string& s) {
  std::string out = s;
  for (size_t i = 0; i < out.size(); ++i) {
    if (out[i] >= 'A' && out[i] <= 'Z') out[i] = (char)(out[i] - 'A' + 'a');
  }
  return out;
}

bool all_digits(const std::string& s) {
  if (s.empty()) return false;
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] < '0' || s[i] > '9') return false;
  return true;
}

int parse_int_digits(const std::string& s) {
  int v = 0;
  for (size_t i = 0; i < s.size(); ++i) v = v * 10 + (s[i] - '0');
  return v;
}

std::vector<std::string> split_char(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(s[i]);
    }
  }
  out.push_back(cur);
  return out;
}

bool is_leap(int y) {
  return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int days_in_month(int y, int mo) {
  static const int kDays[12] = {31, 28, 31, 30, 31, 30,
                                31, 31, 30, 31, 30, 31};
  if (mo < 1 || mo > 12) return 0;
  if (mo == 2 && is_leap(y)) return 29;
  return kDays[mo - 1];
}

}  // namespace

int64_t schedule_now_epoch() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string iso8601_utc(int64_t epoch) {
  const std::time_t t = (std::time_t)epoch;
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

std::string normalize_interval_unit(const std::string& unit,
                                    long long* multiplier) {
  const std::string u = lower_copy(trim_copy(unit));
  long long m = 0;
  std::string canon;
  if (u == "second" || u == "seconds" || u == "sec" || u == "s") {
    canon = "second";
    m = 1;
  } else if (u == "minute" || u == "minutes" || u == "min" || u == "m") {
    canon = "minute";
    m = 60;
  } else if (u == "hour" || u == "hours" || u == "h") {
    canon = "hour";
    m = 3600;
  } else if (u == "day" || u == "days" || u == "d") {
    canon = "day";
    m = 86400;
  }
  if (multiplier) *multiplier = m;
  return canon;
}

bool parse_time_of_day(const std::string& s, int* h, int* m, int* sec,
                       std::string* normalized) {
  const std::string t = trim_copy(s);
  if (t.empty()) return false;
  std::vector<std::string> parts = split_char(t, ':');
  if (parts.size() != 2 && parts.size() != 3) return false;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (!all_digits(parts[i]) || parts[i].size() > 2) return false;
  }
  const int hh = parse_int_digits(parts[0]);
  const int mm = parse_int_digits(parts[1]);
  const int ss = parts.size() == 3 ? parse_int_digits(parts[2]) : 0;
  if (hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59)
    return false;
  if (h) *h = hh;
  if (m) *m = mm;
  if (sec) *sec = ss;
  if (normalized) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d", hh, mm, ss);
    *normalized = buf;
  }
  return true;
}

bool parse_calendar_date(const std::string& s, int* y, int* mo, int* d) {
  const std::string t = trim_copy(s);
  if (t.empty()) return false;
  std::vector<std::string> parts = split_char(t, '-');
  if (parts.size() != 3) return false;
  if (!all_digits(parts[0]) || !all_digits(parts[1]) ||
      !all_digits(parts[2]))
    return false;
  if (parts[0].size() > 4 || parts[1].size() > 2 || parts[2].size() > 2)
    return false;
  const int yy = parse_int_digits(parts[0]);
  const int mm = parse_int_digits(parts[1]);
  const int dd = parse_int_digits(parts[2]);
  if (yy < 1970 || yy > 9999) return false;
  if (mm < 1 || mm > 12) return false;
  if (dd < 1 || dd > days_in_month(yy, mm)) return false;
  if (y) *y = yy;
  if (mo) *mo = mm;
  if (d) *d = dd;
  return true;
}

bool local_epoch_from_parts(int y, int mo, int d, int h, int mi, int sec,
                            int64_t* out) {
  std::tm tm{};
  tm.tm_year = y - 1900;
  tm.tm_mon = mo - 1;
  tm.tm_mday = d;
  tm.tm_hour = h;
  tm.tm_min = mi;
  tm.tm_sec = sec;
  tm.tm_isdst = -1;
  const std::time_t t = std::mktime(&tm);
  if (t == (std::time_t)-1) return false;
  if (out) *out = (int64_t)t;
  return true;
}

void local_parts_from_epoch(int64_t epoch, int* y, int* mo, int* d, int* h,
                            int* mi, int* sec, int* wday) {
  const std::time_t t = (std::time_t)epoch;
  std::tm tm{};
  localtime_r(&t, &tm);
  if (y) *y = tm.tm_year + 1900;
  if (mo) *mo = tm.tm_mon + 1;
  if (d) *d = tm.tm_mday;
  if (h) *h = tm.tm_hour;
  if (mi) *mi = tm.tm_min;
  if (sec) *sec = tm.tm_sec;
  if (wday) *wday = tm.tm_wday == 0 ? 7 : tm.tm_wday;
}

bool schedule_completed(const ScheduleSpec& spec) {
  return spec.max_runs > 0 && spec.runs_done >= spec.max_runs;
}

bool validate_schedule_spec(ScheduleSpec* spec, int64_t now, std::string* err) {
  if (!spec) {
    if (err) *err = "调度参数为空";
    return false;
  }
  if (spec->max_runs < 0) {
    if (err) *err = "执行次数不能小于 0";
    return false;
  }
  if (spec->runs_done < 0) {
    if (err) *err = "已执行次数不能小于 0";
    return false;
  }
  std::string mode = lower_copy(trim_copy(spec->mode));
  if (mode.empty()) mode = kScheduleModeInterval;

  if (mode == kScheduleModeInterval) {
    spec->mode = kScheduleModeInterval;
    if (spec->interval_value <= 0) {
      if (err) *err = "间隔数值必须大于 0";
      return false;
    }
    long long mult = 0;
    const std::string unit = normalize_interval_unit(spec->interval_unit, &mult);
    if (unit.empty() || mult <= 0) {
      if (err) *err = "间隔单位必须是 second / minute / hour / day";
      return false;
    }
    if (spec->interval_value > std::numeric_limits<long long>::max() / mult) {
      if (err) *err = "间隔数值过大";
      return false;
    }
    spec->interval_unit = unit;
    spec->interval_sec = spec->interval_value * mult;
    return true;
  }

  if (mode == kScheduleModeWeekly) {
    spec->mode = kScheduleModeWeekly;
    if (spec->weekdays.empty()) {
      if (err) *err = "每周模式至少选择一个星期";
      return false;
    }
    for (size_t i = 0; i < spec->weekdays.size(); ++i) {
      if (spec->weekdays[i] < 1 || spec->weekdays[i] > 7) {
        if (err) *err = "星期必须是 1..7（1=周一，7=周日）";
        return false;
      }
    }
    std::sort(spec->weekdays.begin(), spec->weekdays.end());
    spec->weekdays.erase(
        std::unique(spec->weekdays.begin(), spec->weekdays.end()),
        spec->weekdays.end());
    int h = 0, m = 0, s = 0;
    std::string norm;
    if (!parse_time_of_day(spec->time, &h, &m, &s, &norm)) {
      if (err) *err = "时间格式必须为 HH:MM:SS（时 0-23，分/秒 0-59）";
      return false;
    }
    spec->time = norm;
    spec->interval_sec = 0;
    return true;
  }

  if (mode == kScheduleModeDate) {
    spec->mode = kScheduleModeDate;
    int y = 0, mo = 0, d = 0;
    if (!parse_calendar_date(spec->date, &y, &mo, &d)) {
      if (err) *err = "日期格式必须为 YYYY-MM-DD 且日期合法";
      return false;
    }
    int h = 0, m = 0, s = 0;
    std::string tnorm;
    if (!parse_time_of_day(spec->time, &h, &m, &s, &tnorm)) {
      if (err) *err = "时间格式必须为 HH:MM:SS（时 0-23，分/秒 0-59）";
      return false;
    }
    if (spec->max_runs > 1) {
      if (err) *err = "指定日期时间模式最多执行一次";
      return false;
    }
    spec->max_runs = 1;
    char dbuf[24];
    std::snprintf(dbuf, sizeof dbuf, "%04d-%02d-%02d", y, mo, d);
    spec->date = dbuf;
    spec->time = tnorm;
    spec->interval_sec = 0;
    int64_t target = 0;
    if (!local_epoch_from_parts(y, mo, d, h, m, s, &target)) {
      if (err) *err = "日期时间无效";
      return false;
    }
    if (target <= now) {
      if (err) *err = "指定日期时间不能早于当前时间（本地时区）";
      return false;
    }
    return true;
  }

  if (err) *err = "mode 必须是 interval / weekly / date";
  return false;
}

int64_t compute_next_due(const ScheduleSpec& spec, int64_t now,
                         bool after_trigger) {
  if (schedule_completed(spec)) return 0;

  const std::string mode =
      spec.mode.empty() ? std::string(kScheduleModeInterval) : spec.mode;

  if (mode == kScheduleModeDate) {
    if (after_trigger || spec.runs_done > 0) return 0;
    int y = 0, mo = 0, d = 0;
    if (!parse_calendar_date(spec.date, &y, &mo, &d)) return 0;
    int h = 0, m = 0, s = 0;
    if (!parse_time_of_day(spec.time, &h, &m, &s, nullptr)) return 0;
    int64_t target = 0;
    if (!local_epoch_from_parts(y, mo, d, h, m, s, &target)) return 0;
    return target;
  }

  if (mode == kScheduleModeWeekly) {
    int h = 0, m = 0, s = 0;
    if (!parse_time_of_day(spec.time, &h, &m, &s, nullptr)) return 0;
    if (spec.weekdays.empty()) return 0;
    const std::time_t now_t = (std::time_t)now;
    std::tm base{};
    localtime_r(&now_t, &base);
    for (int off = 0; off <= 7; ++off) {
      std::tm c = base;
      c.tm_mday += off;
      c.tm_hour = h;
      c.tm_min = m;
      c.tm_sec = s;
      c.tm_isdst = -1;
      const std::time_t ct = std::mktime(&c);
      if (ct == (std::time_t)-1) continue;
      std::tm norm{};
      localtime_r(&ct, &norm);
      const int wd = norm.tm_wday == 0 ? 7 : norm.tm_wday;
      bool hit = false;
      for (size_t i = 0; i < spec.weekdays.size(); ++i) {
        if (spec.weekdays[i] == wd) {
          hit = true;
          break;
        }
      }
      if (hit && (int64_t)ct > now) return (int64_t)ct;
    }
    return 0;
  }

  // 间隔（含旧任务 interval_sec）
  long long secs = spec.interval_sec;
  if (spec.interval_value > 0 && !spec.interval_unit.empty()) {
    long long mult = 0;
    if (!normalize_interval_unit(spec.interval_unit, &mult).empty() &&
        mult > 0 && spec.interval_value <=
                        std::numeric_limits<long long>::max() / mult)
      secs = spec.interval_value * mult;
  }
  if (secs <= 0) secs = 60;
  return now + secs;
}

}  // namespace uvcat

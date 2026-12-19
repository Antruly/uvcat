#pragma once
/**
 * 定时任务的纯时间计算与校验。
 *
 * 与网络/调度器状态无关，便于单测（tests/unit/schedule_time_test.cpp）。
 * 所有「时:分:秒」「年-月-日」均按服务器本地时区解释；持久化与 API 的
 * next_run 使用 UTC ISO8601（带 Z）。
 */
#include <cstdint>
#include <string>
#include <vector>

namespace uvcat {

extern const char* const kScheduleModeInterval;
extern const char* const kScheduleModeWeekly;
extern const char* const kScheduleModeDate;

/// 参与校验/计算的调度字段。mode 为空时按旧 interval_sec 语义处理。
struct ScheduleSpec {
  std::string mode;              ///< interval | weekly | date（空 = 旧任务）
  long long interval_value = 0;  ///< 间隔数值
  std::string interval_unit;     ///< second | minute | hour | day
  long long interval_sec = 60;   ///< 旧任务的秒间隔 / 结构化间隔解析后的总秒数
  std::vector<int> weekdays;     ///< 1=周一 .. 7=周日
  std::string time;              ///< "HH:MM:SS"（本地时间）
  std::string date;              ///< "YYYY-MM-DD"（本地日期）
  int runs_done = 0;
  int max_runs = 0;              ///< 0 = 无限
  bool enabled = true;
};

int64_t schedule_now_epoch();
std::string iso8601_utc(int64_t epoch);

/// 归一化间隔单位；非法返回空串。倍率（秒）可选输出。
std::string normalize_interval_unit(const std::string& unit,
                                    long long* multiplier = nullptr);

/// 解析 "HH:MM:SS"（也接受 "HH:MM"，秒按 0）；成功时写归一化文本。
bool parse_time_of_day(const std::string& s, int* h, int* m, int* sec,
                       std::string* normalized);

/// 解析 "YYYY-MM-DD"，校验真实日历日期（含闰年）。
bool parse_calendar_date(const std::string& s, int* y, int* mo, int* d);

/// 本地时区的年月日时分秒 -> epoch 秒。
bool local_epoch_from_parts(int y, int mo, int d, int h, int mi, int sec,
                            int64_t* out);

/// epoch 秒 -> 本地时区字段；wday 采用 ISO（1=周一 .. 7=周日）。
void local_parts_from_epoch(int64_t epoch, int* y, int* mo, int* d, int* h,
                            int* mi, int* sec, int* wday);

/// 校验并归一化 spec（补齐 interval_sec / 排序去重 weekdays / 默认 max_runs）。
bool validate_schedule_spec(ScheduleSpec* spec, int64_t now, std::string* err);

/// 是否已达到次数上限。
bool schedule_completed(const ScheduleSpec& spec);

/// 计算下一次到期 epoch 秒；0 表示不再调度（已完成/指定日期已触发）。
/// after_trigger=true 表示本次定时触发已经消耗了一次 runs_done。
int64_t compute_next_due(const ScheduleSpec& spec, int64_t now,
                         bool after_trigger);

}  // namespace uvcat

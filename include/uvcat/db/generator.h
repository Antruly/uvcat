#pragma once
/**
 * 数据生成（Data Generation）—— 对标 Navicat 的 Data Generation。
 *
 * 往指定表里批量插入合成数据；每列按生成器产生值：
 *   - sequence：start/step 递增序列
 *   - number：整数区间随机
 *   - decimal：小数区间随机
 *   - string：定长随机串（charset: alpha/alnum/digits/hex/lower/ascii）
 *   - uuid：随机 UUID（8-4-4-4-12）
 *   - name / full_name / first_name / last_name：英文姓名
 *   - email：随机用户名@随机域名
 *   - phone：随机电话号码
 *   - city / country / company：内置词库
 *   - date / time / datetime：区间随机日期/时间
 *   - boolean：0/1 或 true/false（style: int|bool）
 *   - enum：给定集合随机取
 *   - ip：合法 IPv4
 *   - mac：随机 MAC
 *   - credit_card：通过 Luhn 校验的 16 位卡号
 *   - constant：固定文本
 *   - auto：按列名/数据类型/是否主键推断（主键整数 → sequence；数值 → number/
 *     decimal；日期时间 → date/time/datetime；布尔 → boolean；文本 → string）
 *
 * 通用列选项：null_percent（0..100）、unique（列内唯一）、case_convert
 * （lower/upper/proper）。
 *
 * 写入走 `DbSession::execute_batch`（同一条 INSERT 只 prepare 一次、逐行绑定，
 * NULL 用 BatchValue 区分），按 batch_size 分批；可先清空表（truncate，在事务
 * 内可随失败回滚）、可包事务、可 dry_run 只返回样本；continue_on_error 时
 * 逐行写并记录失败行。五 SQL 后端通用；Redis / MongoDB 如实回 unsupported。
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

struct GenColumnOptions {
  std::string name;
  std::string generator;  ///< 空 = auto
  // number / decimal
  double min = 1;
  double max = 10000;
  int decimals = 0;       ///< number 为 0；decimal 默认由调用方给 2
  // sequence
  long long start = 1;
  long long step = 1;
  // string
  int length = 0;         ///< 0 = 自动（按列类型/默认 12）
  std::string charset = "alnum";
  // date / time / datetime
  std::string start_date = "2020-01-01";
  std::string end_date = "2024-12-31";
  // enum
  std::vector<std::string> values;
  // boolean
  std::string style = "int";  ///< int: 0/1；bool: true/false
  // constant
  std::string value;
  // 通用
  double null_percent = 0;
  bool unique = false;
  std::string case_convert;   ///< "" / lower / upper / proper
};

struct GenOptions {
  std::string schema;
  std::string table;
  uint64_t rows = 100;
  std::vector<GenColumnOptions> columns;  ///< 空 = 全部列自动
  bool truncate = false;
  bool dry_run = false;
  bool use_transaction = true;
  bool continue_on_error = false;
  uint64_t seed = 0;          ///< 0 = 随机种子
  size_t sample_limit = 10;
  size_t batch_size = 200;
};

struct GenCell {
  bool is_null = false;
  std::string value;
};

struct GenResult {
  bool ok = false;
  std::string code;   ///< unsupported / bad_request / max_rows / failed / insert_failed
  std::string error;
  std::string schema;
  std::string table;
  bool dry_run = false;
  uint64_t rows_requested = 0;
  uint64_t rows_inserted = 0;
  size_t columns = 0;
  std::vector<std::string> column_names;
  std::vector<std::vector<GenCell>> sample;
  std::vector<std::string> errors;
  uint64_t elapsed_ms = 0;
};

GenResult generate_rows(DbKind kind, DbSession& sess, MetadataProvider& meta,
                        const GenOptions& opt);

}  // namespace uvcat

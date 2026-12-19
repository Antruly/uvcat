#pragma once
/**
 * 单文件流式 ZIP（deflate，zlib raw deflate）写入。
 * 支持协作式暂停/取消与 64KiB 分块进度回调（已处理字节 / 总字节）。
 */
#include <functional>
#include <memory>
#include <string>

#include "uvcat/db/job_control.h"

namespace uvcat {

struct ZipWriteResult {
  bool ok = false;
  bool cancelled = false;
  std::string error;
  std::string output_path;
  uint64_t input_bytes = 0;
  uint64_t output_bytes = 0;
};

bool zip_single_file(
    const std::string& input_path, const std::string& output_path,
    const std::shared_ptr<JobControl>& control,
    const std::function<void(uint64_t, uint64_t)>& on_progress,
    ZipWriteResult* result, std::string* err);

}  // namespace uvcat

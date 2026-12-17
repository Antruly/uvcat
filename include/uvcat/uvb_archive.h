#pragma once
/**
 * `.uvb` / `.nb3` 归档的底层读取件：tar 遍历、gzip 解压、SHA1、极简 JSON 取值。
 *
 * 读取器（`nb3.cpp`）与命令行校验工具（`uvcat-verify`）共用这一层，
 * 保证「服务端验过的文件」和「命令行验过的文件」走的是同一套解析逻辑。
 *
 * 归档格式见 docs/uvb-format.md。读取只按内容判断，不看扩展名。
 */
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace uvcat {
namespace uvb {

struct TarEntry {
  std::string name;
  size_t offset = 0;   ///< 数据起始偏移
  size_t size = 0;
  bool is_file = false;
};

/// 读整个文件。失败时返回 false 并写 err；成功时 data 可能为空（空文件算成功）。
bool read_file(const std::string& path, std::string* data, std::string* err);

/// 遍历 tar 成员；会校验每个头的校验和。允许缺少结尾的零块（兼容旧样本）。
/// `end_off` 返回归档结束位置（第一个零块或文件末尾），其后应全是填充。
bool list_tar(const std::string& data, std::vector<TarEntry>* out, std::string* err,
              size_t* end_off = nullptr);

/// gzip 解压一个成员；只有完整流（Z_STREAM_END）才算成功。
bool gunzip(const char* p, size_t n, std::string* out, std::string* err);

/// SHA1，大写十六进制。
std::string sha1_hex(const char* p, size_t n);

/// 极简 JSON：按 key 取字符串。
std::string json_str(const std::string& j, const std::string& key, size_t from = 0);

/// 极简 JSON：按 key 取字符串数组。
std::vector<std::string> json_str_array(const std::string& j, const std::string& key);

}  // namespace uvb
}  // namespace uvcat

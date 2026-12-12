#pragma once
/**
 * `.uvb` 备份读取（`.uvb` 与 `.nb3` 同构：同一归档结构，`.nb3` 是兼容协议名）。
 *
 * 文件名保留 `nb3` 是内部实现名；对外可见文案一律用 `uvb`。
 *
 * 格式（逆向结论，见 docs/uvb-format.md）：
 *   tar
 *   ├── meta.json                  # 归档级元数据
 *   ├── <uuid>.meta.json.gz        # 对象元数据（DDL + Fields）
 *   └── <uuid>.data.NNNNN.sql.gz   # 数据（VALUES 元组，可多分片）
 *
 * 校验：Checksum = SHA1(压缩字节)，大写十六进制。
 * 读取按内容判断，不校验扩展名（`.uvb` / `.nb3` 均可）。
 */
#include <string>
#include <vector>

namespace uvcat {

struct Nb3DataFile {
  std::string filename;
  std::string checksum;
};

struct Nb3Object {
  std::string uuid;
  std::string type;       ///< Table / View / ...
  std::string name;
  std::string rows;       ///< 字符串形式
  std::string ddl;
  std::vector<std::string> fields;
  std::vector<Nb3DataFile> data_files;
  std::vector<std::string> trigger_ddl;
  std::vector<std::string> index_ddl;
};

struct Nb3Backup {
  std::string meta_version;
  std::string database_type;
  std::string schema;
  std::string start_time;
  std::string end_time;
  std::string encryption;     ///< "None" 表示未加密
  std::string comment;
  std::vector<Nb3Object> objects;
};

class Nb3Reader {
 public:
  /// 读取整个 `.uvb` 的元数据（不加载数据；兼容 `.nb3`）
  bool read_metadata(const std::string& path, Nb3Backup* out, std::string* err);

  /// 读取某个对象的数据行（原始 SQL VALUES 文本，每行一个元组）
  bool read_object_data(const std::string& path, const Nb3Object& obj,
                        std::vector<std::string>* rows, std::string* err);

  /// 校验归档内所有成员（SHA1）
  bool verify_checksums(const std::string& path,
                        std::vector<std::string>* failures, std::string* err);

  /// 把对象数据转成可执行的 INSERT 语句
  static bool to_inserts(const Nb3Object& obj, const std::string& target_schema,
                         const std::vector<std::string>& value_rows,
                         std::vector<std::string>* inserts, std::string* err);
};

}  // namespace uvcat

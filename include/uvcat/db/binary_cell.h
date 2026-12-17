#pragma once
/**
 * 二进制单元格（BLOB）读写 —— 补齐「Binary / BLOB 显示与下载」。
 *
 * 查询结果仍把每个单元格序列化成文本（与旧接口保持一致），因此二进制值
 * 需要专门接口：
 *   - 下载：调用方给 SQL + 行/列定位，服务端执行后把该格原始字节以
 *     base64（JSON）或 raw（application/octet-stream）返回；
 *   - 写入：把 base64 解码后的字节用各后端原生二进制字面量写回一个单元格
 *     （按主键/唯一键定位，参数化的 WHERE，`preview` 只回 SQL）。
 *
 * 二进制字面量按方言：MySQL/MariaDB/SQLite `X'..'`、PostgreSQL
 * `decode('..','hex')`、SQL Server `CONVERT(VARBINARY(MAX),'..',2)`、
 * Oracle `HEXTORAW('..')`（受 RAW 长度上限约束）。
 */
#include <cstdint>
#include <string>
#include <vector>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"
#include "uvcat/types.h"

namespace uvcat {

/// 标准 base64 编码（带 `=` 填充）。
std::string base64_encode(const std::string& bytes);
/// 标准 base64 解码；严格拒绝非法字符/错误长度（返回 false 并写 `err`）。
bool base64_decode(const std::string& text, std::string* out, std::string* err);
/// 小写十六进制编码。
std::string hex_encode(const std::string& bytes);

/// 把原始字节转成该后端的二进制 SQL 字面量；不支持的方言/过长返回 false。
bool sql_binary_literal(DbKind kind, const std::string& bytes,
                        std::string* out, std::string* err);

struct BlobUpdateOptions {
  std::string schema;
  std::string table;
  std::string column;
  std::vector<std::string> key_columns;
  std::vector<std::string> key_values;
  std::string bytes;        ///< 原始二进制（is_null=false 时有效）
  bool is_null = false;
  bool force = false;
  bool preview = false;
};

struct BlobUpdateResult {
  bool ok = false;
  uint64_t affected = 0;
  std::string sql;
  std::string error;
};

/// 更新一个二进制单元格。按 key_columns/key_values 定位（缺省时要求 force）。
BlobUpdateResult update_blob_cell(DbKind kind, DbSession& sess,
                                  MetadataProvider& meta,
                                  const BlobUpdateOptions& opt);

}  // namespace uvcat

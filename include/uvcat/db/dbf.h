#pragma once
/**
 * DBF（dBase III）导入 / 导出 —— 补齐 Navicat Import/Export Wizard 的 DBF 格式。
 *
 * 只支持最常见的 dBase III ASCII 文件：32 字节文件头 + 32 字节/字段描述 +
 * 0x0D 终止 + 定长记录（首字节删除标记，0x20 正常 / 0x2A 已删）+ 0x1A EOF。
 * 支持字段类型：C（字符）、N（数值）、D（日期 YYYYMMDD）、L（逻辑），其余按
 * 原文字符串返回。导入时跳过已删除记录。
 */
#include <string>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

struct DbfValue {
  bool is_null = false;
  std::string value;
};

struct DbfTable {
  std::vector<std::string> columns;
  std::vector<char> types;
  std::vector<std::vector<DbfValue>> rows;
};

/// 把结果集编码为 dBase III DBF 字节串。
std::string dbf_encode(const ResultSet& rs);

/// 解析 dBase III DBF 字节串；失败返回 false 并写 `err`。
bool dbf_decode(const std::string& bytes, DbfTable* out, std::string* err);

}  // namespace uvcat

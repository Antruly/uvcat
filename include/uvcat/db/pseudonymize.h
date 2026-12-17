#pragma once
/**
 * 确定性格式保持假名化（pseudonymize）与整库自动规则推断的内部接口。
 * 实现见 src/db/pseudonymize.cpp。
 */
#include <string>
#include <vector>

#include "uvcat/db/masking.h"
#include "uvcat/db/metadata.h"

namespace uvcat {

/// 对单个值做格式保持的确定性假名化；category 非法时原样返回。
std::string pseudonymize_value(const std::string& category,
                               const std::string& salt,
                               const std::string& value);

/// category 是否合法（plate/vin/idcard/.../text/json）。
bool pseudonymize_category_valid(const std::string& category);

/// 按列名/列注释/类型推断整库自动脱敏规则（不包含时间列）。
std::vector<MaskColumnOptions> infer_mask_columns(
    const std::string& table, const std::vector<ColumnInfo>& cols,
    const std::string& salt);

}  // namespace uvcat

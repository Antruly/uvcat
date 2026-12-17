#pragma once
/**
 * 批量行编辑（对标 Data Editor 一次提交多个单元格/行改动）。
 *
 * 请求体（由路由解析后调用）：
 *   { connection_id, preview?:false, use_transaction?:true,
 *     actions: [
 *       {op:"update_cell", schema, table, column, value?, is_null?,
 *        key_columns, key_values, force?},
 *       {op:"insert_row", schema, table, columns:[...], values:[...]},
 *       {op:"insert_row", schema, table, values:{col:val,...}},
 *       {op:"delete_row", schema, table, key_columns, key_values, force?}
 *     ] }
 *
 * `preview=true` 只生成每条操作的 SQL/参数不执行；否则默认在一个事务里执行
 * （use_transaction=false 时逐条执行，失败前已成功的保留）。任一操作失败时
 * 事务模式整体回滚并返回 rolled_back=true；步骤列表里包含每个操作的结果。
 */
#include <nlohmann/json.hpp>

#include "uvcat/db/metadata.h"
#include "uvcat/db/session.h"

namespace uvcat {

nlohmann::json run_batch_edit(DbSession& sess, MetadataProvider& meta,
                              const nlohmann::json& actions, bool preview,
                              bool use_transaction);

}  // namespace uvcat

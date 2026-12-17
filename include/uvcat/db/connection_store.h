#pragma once
/**
 * 连接配置存储 —— 保存「连接列表」，重启后仍可按名字连回来。
 *
 * 设计要点
 * --------
 *   - 文件：<data-dir>/connections.json，权限 0600；写入走
 *     「先写 .tmp 再 rename」，不会留下写了一半的文件。
 *   - 结构：{"version":1,"connections":[{name,group,color,kind,host,port,
 *     user,database,has_password,password?}]}
 *   - 口令只在 `save_password=true` 时写入 password 字段；未保存口令的连接
 *     重启后需要重新输入口令才能 open。
 *   - 读盘时忽略未知字段（向前兼容）；坏 JSON 先备份成
 *     connections.json.bad-<ts>，再按空列表继续，不阻塞服务启动。
 *   - 所有方法都是同步的、可在任意线程调用（内部加锁）；文件很小，
 *     路由层可以直接在处理函数里调，不需要再投工作线程。
 */
#include <mutex>
#include <string>
#include <vector>

#include "uvcat/types.h"

namespace uvcat {

/// 列表项：口令已清空，只保留「是否存过口令」
struct SavedConnection {
  ConnectionSpec spec;
  bool has_password = false;
};

class ConnectionStore {
 public:
  explicit ConnectionStore(std::string data_dir);

  ConnectionStore(const ConnectionStore&) = delete;
  ConnectionStore& operator=(const ConnectionStore&) = delete;

  /// 读盘。文件不存在视为空列表。坏 JSON 会先改名备份再返回 true；
  /// 只有「备份也失败」这类无法继续的情况才返回 false。
  /// 无论成功与否，列表都会处于可用状态（失败时为空）。
  bool load(std::string* err);

  /// 新建或覆盖同名连接。返回 false 时 *err 说明原因（如 name 为空）。
  bool upsert(const ConnectionSpec& spec, std::string* err);

  /// 按 name 更新已有连接；不存在时返回 false。
  bool update(const ConnectionSpec& spec, std::string* err);

  /// 删除。不存在返回 false。
  bool remove(const std::string& name);

  /// 取一条（含口令）。不存在返回 false。
  bool get(const std::string& name, ConnectionSpec* out) const;

  /// 列表。**不含口令**，只给 has_password 提示；调用方据此拼 JSON。
  std::vector<SavedConnection> list() const;

  /// 该连接是否保存了口令（文件里有 password 字段且非空）。
  bool has_password(const std::string& name) const;

  /// 导出成可传输的 JSON 文本（`/api/connections/export`）。
  ///
  /// **默认不含口令**：只带 `has_password`，导出的文件可以发给同事。
  /// `include_passwords=true` 时把已保存的口令一并带出；响应里会带
  /// `"passwords_included":true` 提醒调用方这份内容不能外流。
  ///
  /// 输出与 `connections.json` 同构（`version` + `connections[]`），另带
  /// `"format":"uvcat-connections"` 与 `"exported_at"`，导入方据此判来源。
  std::string export_json(bool include_passwords, std::string* err) const;

  /// 从导出的 JSON 文本导入，返回导入 / 覆盖 / 跳过的条数。
  ///
  ///   - `mode="merge"`（默认）：同名已存在 → 覆盖，否则新增；
  ///   - `mode="skip"`：同名已存在 → 跳过，不覆盖本地配置；
  ///   - `mode="replace"`：先清空本地全部连接，再导入文件里的。
  ///
  /// 文件里带口令时才导入口令；没带口令的连接导入后仍需补口令才能打开。
  /// 整批原子：任何一条非法就让本次导入失败、本地配置保持原样。
  struct ImportReport {
    size_t added = 0;
    size_t overwritten = 0;
    size_t skipped = 0;
    size_t passwords_imported = 0;
  };
  bool import_json(const std::string& text, const std::string& mode,
                   ImportReport* report, std::string* err);

  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err);
  static std::string to_json_locked(const std::vector<ConnectionSpec>& items);

  mutable std::mutex mu_;              ///< 护 items_ 与文件读改写
  std::string        data_dir_;
  std::string        path_;
  /// 内存里的完整记录：spec.password 非空 = 存了口令。
  /// 未存口令的连接 password 留空、save_password=false。
  std::vector<ConnectionSpec> items_;
};

}  // namespace uvcat

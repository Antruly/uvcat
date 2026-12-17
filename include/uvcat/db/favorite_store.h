#pragma once
/**
 * 收藏夹 —— 常用连接参数（不含口令）的本地持久化。
 *
 * 设计要点
 * --------
 *   - 文件：<data-dir>/favorites.json，权限 0600；写入走「先写 .tmp 再
 *     rename」，不会留下写了一半的文件。与 schedules.json 同目录。
 *   - 结构：{"version":1,"favorites":[{id,name,kind,host,port,user,
 *     database,tags[]}]}
 *   - **永不存口令**：一条收藏只有连接参数，口令由调用方每次连接时提供。
 *     这与 connections.json「口令默认不落盘」的规矩一致，但更严：这里连
 *     save_password 字段都没有。
 *   - 读盘时忽略未知字段（向前兼容）；坏 JSON 先备份成
 *     favorites.json.bad-<ts>，再按空列表继续，不阻塞服务启动。
 *   - 所有方法同步、内部加锁；文件很小，路由层可直接在处理函数里调。
 */
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

/// 一条收藏：只有连接参数与展示信息，没有任何口令字段。
struct Favorite {
  std::string id;        ///< 服务端生成，形如 f1
  std::string name;      ///< 显示名（用户填）
  std::string kind;      ///< mysql / postgres / ...
  std::string host;
  unsigned    port = 0;
  std::string user;
  std::string database;
  std::vector<std::string> tags;
};

class FavoriteStore {
 public:
  explicit FavoriteStore(std::string data_dir);

  FavoriteStore(const FavoriteStore&) = delete;
  FavoriteStore& operator=(const FavoriteStore&) = delete;

  /// 读盘。文件不存在视为空列表。坏 JSON 会先改名备份再返回 true；
  /// 只有「备份也失败」这类无法继续的情况才返回 false。
  /// 无论成功与否，列表都会处于可用状态（失败时为空）。
  bool load(std::string* err);

  /// 新增一条；id 为空时由服务端生成（f1、f2...）。返回写入后的 id。
  /// name 为空返回空串并写 *err。
  std::string add(Favorite fav, std::string* err);

  /// 按 id 删除。不存在返回 false。
  bool remove(const std::string& id);

  /// 全部收藏（拷贝）。
  std::vector<Favorite> list() const;

  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err);
  static std::string to_json_locked(const std::vector<Favorite>& items);

  mutable std::mutex mu_;   ///< 护 items_ 与文件读改写
  std::string        data_dir_;
  std::string        path_;
  std::vector<Favorite> items_;
  uint64_t           next_id_ = 0;
};

}  // namespace uvcat

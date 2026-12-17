#pragma once
/**
 * SQL 代码片段库（Code Snippets）—— 对标 Navicat 的 Code Snippet 面板。
 *
 * 两种来源：
 *   - 内置片段（builtin=true，只读）：常用 SQL 模板，按数据库类型分；
 *   - 自定义片段（builtin=false）：用户保存的常用代码，落盘
 *     <data-dir>/snippets.json（0600、写 .tmp 再 rename、坏 JSON 备份成
 *     snippets.json.bad-<ts> 后按空列表继续）。
 *
 * 一条片段有 name / kind（数据库类型，或 "all"）/ label（分组）/ remarks /
 * code / placeholders（代码里被标记为占位符的词，必须出现在 code 中）。
 */
#include <mutex>
#include <string>
#include <vector>

namespace uvcat {

struct Snippet {
  std::string id;        ///< 自定义片段：s1、s2...；内置片段：p-xxx
  std::string name;      ///< 显示名，同一 kind 内唯一
  std::string kind;      ///< mysql / mariadb / postgres / sqlite / sqlserver /
                         ///< oracle / redis / mongodb / snowflake / all
  std::string label;     ///< 分组标签，默认 General
  std::string remarks;   ///< 说明
  std::string code;      ///< 代码正文
  std::vector<std::string> placeholders;
  bool builtin = false;
};

struct SnippetResult {
  bool ok = false;
  std::string code;   ///< bad_request / duplicate / not_found / readonly / failed
  std::string error;
  std::string id;
};

/// 规范 kind：去空白转小写，postgresql→postgres，generic→all。
std::string normalize_snippet_kind(const std::string& raw);

/// 校验片段字段（name / kind / code / placeholders）。成功返回 true。
bool validate_snippet(const Snippet& s, std::string* err);

/// 内置片段列表（只读模板）。
std::vector<Snippet> builtin_snippets();

class SnippetStore {
 public:
  explicit SnippetStore(std::string data_dir);

  SnippetStore(const SnippetStore&) = delete;
  SnippetStore& operator=(const SnippetStore&) = delete;

  /// 读盘；坏 JSON 会备份后按空列表继续。只有「备份也失败」才返回 false。
  bool load(std::string* err);

  /// 新增自定义片段（忽略传入 id，由服务端生成 sN）。
  SnippetResult add(const Snippet& s);

  /// 按 s.id 更新（整条替换，字段已由调用方合并好）。
  SnippetResult update(const Snippet& s);

  /// 按 id 删除。
  SnippetResult remove(const std::string& id);

  /// 全部自定义片段（拷贝）。
  std::vector<Snippet> list() const;

  /// 自定义片段中按 id 查找；找不到返回 nullptr（不包含内置）。
  bool find(const std::string& id, Snippet* out) const;

  std::string path() const { return path_; }

 private:
  bool save_locked(std::string* err);

  mutable std::mutex mu_;
  std::string data_dir_;
  std::string path_;
  std::vector<Snippet> items_;
  uint64_t next_id_ = 0;
};

}  // namespace uvcat

#pragma once
// C++11 兼容小工具（项目以 C++11 构建）。
//
// `std::make_unique` 是 C++14 才有的，这里给一个行为一致的替代。
// 别往这个头里堆东西：标准一升上去就该整份删掉。
#include <memory>
#include <utility>

namespace uvcat {

template <typename T, typename... Args>
inline std::unique_ptr<T> make_unique(Args&&... args) {
  return std::unique_ptr<T>(new T(std::forward<Args>(args)...));
}

}  // namespace uvcat

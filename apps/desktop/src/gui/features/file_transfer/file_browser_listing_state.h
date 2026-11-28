#pragma once

#include <map>
#include <set>
#include <string>
#include <utility>

namespace crossdesk {

// Tree expansion and navigation can finish in either order on the same pane.
struct FileBrowserListingState {
  std::string error;
  std::set<std::string> expanded;
  std::map<std::string, std::string> tree_errors;

  void Failed(bool tree, const std::string& path, std::string reason) {
    if (tree) {
      expanded.erase(path);
      tree_errors[path] = std::move(reason);
    } else {
      error = std::move(reason);
    }
  }

  void Loaded(bool tree, const std::string& path) {
    tree_errors.erase(path);
    if (!tree) {
      error.clear();
      expanded.insert(path);
    }
  }
};

}  // namespace crossdesk

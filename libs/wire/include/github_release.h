#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace crossdesk::github_release {

inline constexpr char kListUrl[] =
    "https://api.github.com/repos/vshia98/crossdesk/releases?per_page=100";
inline constexpr char kReleaseRoot[] = "https://github.com/vshia98/crossdesk/releases/";

struct Release {
  std::string tag, version, page_url, asset_url, manifest_url, name, notes, published_at;
};

std::optional<Release> Select(std::string_view data, std::string_view platform);

struct Update { std::string version, page_url; };
// Enabled checks distinguish a valid empty feed from malformed or unavailable metadata.
// A remote desktop may omit its version; local checks always require a valid one.
std::optional<Update> Check(std::string_view data, const std::string& installed,
                            std::string_view platform, bool allow_unknown_installed = false);
}  // namespace crossdesk::github_release

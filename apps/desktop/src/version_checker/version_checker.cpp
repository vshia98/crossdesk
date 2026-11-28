#include "version_checker.h"

#include <github_release.h>
#include <nlohmann/json.hpp>

#include "github_release_http.h"
#include "rd_log.h"
#ifndef __OHOS__
#include "updater/update_core.h"
#include "updater/update_platform.h"
#endif

namespace crossdesk {

std::optional<VersionInfo> CheckUpdate() {
  constexpr std::string_view origin = "https://api.github.com";
  const std::string path = std::string(github_release::kListUrl).substr(origin.size());
  httplib::Client client{std::string(origin)};
  github_http::Configure(client, 15000);
  std::string body;
  const auto response = client.Get(path, {{"Accept", "application/vnd.github+json"}},
      [](const httplib::Response& headers) { return headers.status == 200; },
      [&](const char* data, size_t length) {
        if (length > 16 * 1024 * 1024 - body.size()) return false;
        body.append(data, length);
        return true;
      });
  if (!response || response->status != 200) {
    LOG_WARN("Could not read the GitHub Releases API");
    return std::nullopt;
  }
  std::string platform;
#ifndef __OHOS__
  platform = updater::PlatformKey(updater::ExecutablePath(),
#if CROSSDESK_PORTABLE
                                 true
#else
                                 false
#endif
  );
#endif
  const auto release = github_release::Select(body, platform.empty() ? "desktop" : platform);
  if (!release) {
    if (!nlohmann::json::parse(body, nullptr, false).is_array()) return std::nullopt;
    return VersionInfo{};
  }
  VersionInfo info;
  info.version = release->version;
  info.release_name = release->name;
  info.release_notes = release->notes;
  info.release_date = release->published_at.substr(0, 10);
  info.download_url = platform.empty() ? release->page_url : release->asset_url;
#if !defined(__OHOS__) && !CROSSDESK_PORTABLE
  if (!platform.empty() && !updater::PublicKey().empty() && !release->manifest_url.empty()) {
    std::string manifest;
    if (github_http::GetAsset(release->manifest_url, [&](const char* data, size_t length) {
          if (length > 1024 * 1024 - manifest.size()) return false;
          manifest.append(data, length);
          return true;
        }, 15000)) {
      info.update_envelope = updater::SignedDownload(manifest, platform, info.version, release->asset_url);
    }
  }
#endif
  return info;
}

}  // namespace crossdesk

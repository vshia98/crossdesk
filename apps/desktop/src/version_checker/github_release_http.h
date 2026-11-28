#pragma once

#include <httplib.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

namespace crossdesk::github_http {

inline constexpr char kAssetPrefix[] = "https://github.com/vshia98/crossdesk/releases/download/";
inline constexpr char kCdnPrefix[] = "https://release-assets.githubusercontent.com/";

// Only GitHub's release-asset redirect may receive a subsequent request.
// Signed CDN paths include a query string and must be used without re-encoding.
inline bool AllowedAssetRedirect(const std::string& url) {
  return url.compare(0, sizeof(kCdnPrefix) - 1, kCdnPrefix) == 0 &&
         url.find_first_of(" \t\r\n\\#") == url.npos && url.find(char{0}) == url.npos;
}

inline void Configure(httplib::Client& client, int timeout_ms) {
  client.set_connection_timeout(5);
  client.set_read_timeout(30);
  client.set_write_timeout(10);
  client.set_max_timeout(timeout_ms);
  client.set_follow_location(false);
  client.set_default_headers({{"User-Agent", "CrossDesk-Update"}});
#if defined(CPPHTTPLIB_OPENSSL_SUPPORT) && defined(__linux__)
  std::string file, directory;
  std::error_code error;
  if (const char* value = std::getenv("SSL_CERT_FILE"); value && std::filesystem::is_regular_file(value, error))
    file = value;
  if (const char* value = std::getenv("SSL_CERT_DIR"); value && std::filesystem::is_directory(value, error))
    directory = value;
  if (file.empty()) {
    for (const char* candidate : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                  "/etc/ssl/cert.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"}) {
      if (std::filesystem::is_regular_file(candidate, error)) { file = candidate; break; }
    }
  }
  if (!file.empty() || !directory.empty()) client.set_ca_cert_path(file, directory);
#endif
}

inline bool GetAsset(const std::string& url, const httplib::ContentReceiver& receive, int timeout_ms) {
  if (url.compare(0, sizeof(kAssetPrefix) - 1, kAssetPrefix) != 0 ||
      url.find_first_of(" \t\r\n\\#?") != url.npos || url.find(char{0}) != url.npos) return false;
  httplib::Client client("https://github.com");
  Configure(client, timeout_ms);
  std::string location;
  const auto response = client.Get(url.substr(sizeof("https://github.com") - 1),
      [&](const httplib::Response& headers) {
        if (headers.status == 302 || headers.status == 307)
          location = headers.get_header_value("Location");
        return headers.status == 200;  // Abort redirect bodies before writing any data.
      }, receive);
  if (response && response->status == 200) return true;
  if (!AllowedAssetRedirect(location)) return false;

  httplib::Client cdn("https://release-assets.githubusercontent.com");
  Configure(cdn, timeout_ms);
  cdn.set_path_encode(false);
  const auto downloaded = cdn.Get(location.substr(sizeof(kCdnPrefix) - 2),
      [](const httplib::Response& headers) { return headers.status == 200; }, receive);
  return downloaded && downloaded->status == 200;
}

}  // namespace crossdesk::github_http

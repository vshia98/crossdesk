#ifdef NDEBUG
#undef NDEBUG
#endif

#include "github_release.h"

#include <nlohmann/json.hpp>

#include <cassert>
#include <string>

using nlohmann::json;
using namespace crossdesk::github_release;

json ReleaseFixture(const std::string& tag, const std::string& filename) {
  return {{"tag_name", tag}, {"draft", false}, {"prerelease", false},
          {"html_url", std::string(kReleaseRoot) + "tag/" + tag},
          {"assets", json::array({{{"name", filename}, {"state", "uploaded"}, {"size", 12u},
              {"browser_download_url", std::string(kReleaseRoot) + "download/" + tag + "/" + filename}}})}};
}

int main() {
  const auto desktop = ReleaseFixture("v3.0.0", "crossdesk-linux-amd64-v3.0.0.deb");
  auto releases = json::array({desktop});
  assert(!Select(releases.dump(), "harmony-arm64"));
  assert(Select(releases.dump(), "desktop")->tag == "v3.0.0");
  for (const auto& feed : {std::string("[]"), releases.dump()}) {
    auto current = Check(feed, "0.3.1", "harmony-arm64");
    assert(current && current->version.empty() && current->page_url.empty());
  }
  assert(!Check("{", "0.3.1", "harmony-arm64"));
  assert(!Check("{}", "0.3.1", "harmony-arm64"));
  assert(!Check(releases.dump(), "", "harmony-arm64"));
  for (const auto* legacy : {"", "unknown"}) {
    auto remote = Check(releases.dump(), legacy, "desktop", true);
    assert(remote && remote->version == "3.0.0" && remote->page_url == desktop["html_url"]);
  }

  auto combined = ReleaseFixture("v3.0.1", "crossdesk-harmony-arm64-v0.3.0.hap");
  auto mobile = ReleaseFixture("harmony-v0.4.0-20261128", "entry-default-signed.hap");
  releases.push_back(combined);
  releases.push_back(mobile);
  auto update = Check(releases.dump(), "0.3.1", "harmony-arm64");
  assert(update && update->version == "0.4.0" && update->page_url == mobile["html_url"]);

  mobile["prerelease"] = true;
  auto external = ReleaseFixture("harmony-v4.0.0", "entry-default-signed.hap");
  external["assets"][0]["browser_download_url"] = "https://downloads.example.invalid/file.hap";
  releases = json::array({desktop, combined, mobile, external});
  auto stable = Select(releases.dump(), "harmony-arm64");
  assert(stable && stable->version == "0.3.0" && stable->page_url == combined["html_url"]);
}

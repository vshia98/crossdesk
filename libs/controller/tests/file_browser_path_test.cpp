#include <file_browser.h>

#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {
using Browser = crossdesk::FileBrowser;
using Json = Browser::Json;
namespace fs = std::filesystem;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

struct Fixture {
  fs::path root = fs::temp_directory_path() /
      ("crossdesk-file-browser-" + std::to_string(std::random_device{}()));
  Fixture() { Check(fs::create_directory(root), "Cannot create test directory"); }
  ~Fixture() { std::error_code ec; fs::remove_all(root, ec); }
};

std::string Utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

// Capture the asynchronous send callback, leaving the real browser worker,
// directory enumeration, destination validation and reservations in the path.
template <typename Start>
Json Exchange(Start start, fs::path* reserved = nullptr) {
  std::promise<Json> sent;
  auto message = sent.get_future();
  Browser browser([&](const auto&, const Json& value) { sent.set_value(value); return true; },
                  [](const auto&, const auto&, uint32_t) { return true; },
                  [&](const auto&, uint32_t, const fs::path& directory) {
                    if (reserved) *reserved = directory;
                    return true;
                  });
  start(browser);
  Check(message.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
        "File browser did not send a message");
  return message.get();
}

Json Receive(const Json& request, fs::path* reserved = nullptr) {
  return Exchange([&](Browser& browser) { browser.Handle("peer", request); }, reserved);
}

Json Prepare(const fs::path& destination, const char* directory, bool generic) {
  Json request{{"version", 1}, {"id", 1u}, {"op", "prepare"},
               {"destination", Utf8(destination)},
               {"items", Json::array({{{"file_id", 1u}, {"directory", directory}}})}};
  if (generic) request["directory_format"] = "generic";
  return request;
}

void CheckTransfer(const fs::path& root) {
  const auto source = root / "Projects";
  const auto destination = root / "received";
  fs::create_directories(source / "Photos");
#ifndef _WIN32
  fs::create_directory(source / R"(Notes\2026)");
#endif
  std::ofstream(source / "Photos" / "image.jpg") << "test";
  fs::create_directory(destination);
  const auto request = Exchange([&](Browser& browser) {
    browser.Copy("peer", {Utf8(source)}, Utf8(destination), false);
  });
  Check(request.at("op") == "prepare" && request.at("directory_format") == "generic",
        "Missing generic path format");
  bool directory = false, file = false;
  for (const auto& item : request.at("items")) {
    if (item.at("directory") != "Projects/Photos") continue;
    if (item.at("file_id") == 0) directory = true;
    else file = true;
  }
  Check(directory && file, "Both directory and file must use slash-separated wire paths");
  fs::path reserved;
  Check(Receive(request, &reserved).at("ok"), "Cannot receive generic paths");
  Check(fs::equivalent(reserved, destination / "Projects" / "Photos"),
        "File reservation must use the nested directory");
#ifndef _WIN32
  Check(fs::is_directory(destination / "Projects" / R"(Notes\2026)"),
        "Sending a POSIX name must preserve its literal backslash");
#endif
}

void CheckCompatibility(const fs::path& destination) {
  fs::path reserved;
  Check(Receive(Prepare(destination, R"(Legacy\Photos)", false), &reserved).at("ok"),
        "Cannot receive a legacy Windows path");
  Check(fs::equivalent(reserved, destination / "Legacy" / "Photos"), "Legacy path not nested");
  Check(Receive(Prepare(destination, "Older/Photos", false), &reserved).at("ok") &&
            fs::equivalent(reserved, destination / "Older" / "Photos"),
        "Legacy slash-separated path not nested");
  Check(Receive(Prepare(destination, "", false), &reserved).at("ok") &&
            fs::equivalent(reserved, destination), "Root file reservation failed");
  const auto literal = Receive(Prepare(destination, R"(Name\WithBackslash)", true), &reserved);
#ifdef _WIN32
  Check(literal.at("error") == "invalid_path", "Unrepresentable POSIX name must fail");
#else
  Check(literal.at("ok") && fs::equivalent(reserved, destination / R"(Name\WithBackslash)"),
        "A generic POSIX name must retain its literal backslash");
#endif
}
}  // namespace

int main() {
  try {
    Fixture fixture;
    CheckTransfer(fixture.root);
    const auto destination = fixture.root / "received";
    CheckCompatibility(destination);
    for (const char* invalid : {"../outside", R"(..\outside)", R"(\rooted)", R"(C:\rooted)"})
      Check(Receive(Prepare(destination, invalid, false)).at("error") == "invalid_path",
            "Invalid legacy path accepted");
    Check(Receive(Prepare(destination, "../outside", true)).at("error") == "invalid_path",
          "Generic parent traversal accepted");
    Check(!fs::exists(fixture.root / "outside"), "Path escaped the receive directory");
#ifndef _WIN32
    fs::create_directory_symlink(fixture.root, destination / "link");
    Check(Receive(Prepare(destination, R"(link\outside)", false)).at("error") == "symbolic_link",
          "Legacy path followed a directory symlink");
    Check(!fs::exists(fixture.root / "outside"), "Created a directory beyond a symlink");
#endif
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

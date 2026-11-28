#include <file_browser.h>
#include <file_transfer_core.h>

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
                  [](const auto&, const auto&, uint32_t, uint64_t) { return true; },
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

enum class Negotiation { Supported, Legacy, OversizedOffset, AllBytes };
void CheckResumeNegotiation(const fs::path& root, Negotiation mode) {
  using namespace std::chrono_literals;
  constexpr uint64_t size = 16 * 1024 * 1024;
  const auto source = root / "large.bin";
  { std::ofstream file(source, std::ios::binary); }
  fs::resize_file(source, size);
  const auto destination = root / "received";
  const std::string hash(64, 'a');
  // The real browser workers exchange probes, prepare requests and replies.
  // Replace only the disk hash callback and the transport's enqueue/reserve
  // boundaries so even an out-of-range wire reply can be tested in isolation.
  const uint64_t prefix = mode == Negotiation::AllBytes ? size : 4 * 1024 * 1024;
  std::unique_ptr<Browser> sender, receiver;
  std::string sent_name, sent_hash, enqueued_path;
  fs::path reserved_directory;
  uint64_t offered_size = 0, enqueued_offset = UINT64_MAX;
  uint32_t reserved_id = 0, enqueued_id = 0;
  int probes = 0, digests = 0, legacy_reservations = 0;
  bool valid_digest_source = false, offered = false;
  Browser::ResumeHooks source_hooks;
  source_hooks.digest = [&](const fs::path& path, const std::function<bool()>& cancelled) {
    ++digests;
    valid_digest_source = path == source && !cancelled();
    return hash;
  };
  Browser::ResumeHooks target_hooks;
  target_hooks.available = [](const std::string& peer) { return peer == "source"; };
  target_hooks.reserve = [&](const auto&, uint32_t id, const fs::path& directory,
                             const crossdesk::file_transfer::ResumeOffer& data) {
    reserved_id = id;
    reserved_directory = directory;
    sent_name = data.name; sent_hash = data.sha256; offered_size = data.size;
    return std::optional<uint64_t>{prefix};
  };
  sender = std::make_unique<Browser>([&](const auto&, const Json& message) {
    if (message.at("op") == "resume_probe") {
      ++probes;
      if (mode == Negotiation::Legacy) {
        sender->Handle("target", Json{{"version", 1}, {"op", "reply"}, {"id", message.at("id")},
            {"ok", false}, {"error", "unsupported"}});
        return true;
      }
    }
    if (message.at("op") == "prepare") offered = message.at("items").at(0).contains("resume");
    receiver->Handle("source", message); return true;
  }, [&](const auto&, const std::string& path, uint32_t id, uint64_t offset) {
    enqueued_path = path; enqueued_id = id; enqueued_offset = offset;
    return true;
  }, [](const auto&, uint32_t, const fs::path&) { return false; },
      Browser::Cancel{}, std::move(source_hooks));
  receiver = std::make_unique<Browser>([&](const auto&, Json message) {
    if (mode == Negotiation::OversizedOffset && message.contains("resume_offsets"))
      message["resume_offsets"][std::to_string(reserved_id)] = size + 1;
    sender->Handle("target", std::move(message)); return true;
  }, [](const auto&, const auto&, uint32_t, uint64_t) { return false; },
  [&](const auto&, uint32_t, const fs::path&) { ++legacy_reservations; return true; },
      Browser::Cancel{}, std::move(target_hooks));
  sender->Copy("target", {Utf8(source)}, Utf8(destination), false);
  Json result;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (result.is_null() && std::chrono::steady_clock::now() < deadline) {
    for (const auto& event : sender->TakeEvents("target"))
      if (event.result.contains("ok")) result = event.result;
    if (result.is_null()) std::this_thread::sleep_for(1ms);
  }
  sender->Stop(); receiver->Stop();
  Check(!result.is_null() && probes == 1, "resume negotiation did not finish");
  if (mode == Negotiation::Legacy) {
    Check(result.value("ok", false) && !offered && digests == 0 && legacy_reservations == 1 &&
        enqueued_id && enqueued_offset == 0, "legacy receiver did not get a normal un-hashed upload");
    return;
  }
  Check(offered && valid_digest_source && digests == 1 && sent_name == "large.bin" && sent_hash == hash &&
      offered_size == size && reserved_id && fs::equivalent(reserved_directory, destination),
      "resume offer did not reach the destination");
  if (mode == Negotiation::OversizedOffset)
    Check(result.value("error", "") == "invalid_request" && !enqueued_id, "oversized offset was queued");
  else
    Check(result.value("ok", false) && enqueued_path == Utf8(source) && enqueued_id == reserved_id &&
        enqueued_offset == prefix, "prepared offset did not reach the real enqueue callback");
}

void CheckReceivedNames(const fs::path& root) {
  using crossdesk::file_transfer::Session;
  const std::string character = "\xe6\xb5\x8b";  // 测 in UTF-8
  std::string stem;
  for (int i = 0; i < 80; ++i) stem += character;
  const auto original = stem + ".pdf";
  const auto long_name = stem + stem + stem + stem + ".pdf";
  for (bool mobile : {false, true}) {
    fs::path received;
    crossdesk::file_transfer::Options options;
    options.receive_subdirectory = mobile;
    Session receiver({}, [&](const std::string& display_name, double progress, bool, const std::string& path) {
      if (progress != 1) return;
      received = fs::u8path(path);
      Check(Utf8(received.filename()) == display_name, "Completion showed a different file name");
    }, options);
    receiver.SetDirectory(root / (mobile ? "phone" : "desktop"));
    const auto receive = [&](const std::string& name, char content) {
      received.clear();
      const auto packet = crossdesk::EncodeFileChunk(Session::NextFileId(), 0, 1, &content, 1, &name, true, true);
      Check(receiver.Receive(packet.data(), packet.size()) && fs::exists(received), "Long-name transfer failed");
      Check(std::ifstream(received, std::ios::binary).get() == content, "Wrong received content");
      return received;
    };
    Check(Utf8(receive(original, '1').filename()) == original, "A legal 244-byte name lost its extension or stem");
    const auto first = receive(long_name, '2');
    const auto truncated = Utf8(first.stem());
    Check(Utf8(first.extension()) == ".pdf" && !truncated.empty() && truncated.size() < long_name.size() - 4,
          "Overlong name must keep its type and a nonempty, shorter stem");
    for (size_t i = 0; i < truncated.size(); i += character.size())
      Check(truncated.substr(i, character.size()) == character, "Name was cut inside a UTF-8 character");
    const auto second = receive(long_name, '3');
    Check(first != second && std::ifstream(first, std::ios::binary).get() == '2' && second.extension() == ".pdf",
          "A second transfer with the same long name must preserve the first file and extension");
    if (!mobile) {
      const auto renamed = Utf8(second.stem());
      const auto suffix = renamed.find('_');
      Check(suffix != std::string::npos && suffix % character.size() == 0 && truncated.starts_with(renamed.substr(0, suffix)),
            "Collision suffix must fit without splitting the stem");
    }
  }
}
}  // namespace

int main() {
  try {
    Fixture fixture;
    CheckTransfer(fixture.root);
    const auto destination = fixture.root / "received";
    CheckCompatibility(destination);
    CheckReceivedNames(fixture.root);
    for (auto mode : {Negotiation::Supported, Negotiation::Legacy, Negotiation::OversizedOffset, Negotiation::AllBytes})
      CheckResumeNegotiation(fixture.root, mode);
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

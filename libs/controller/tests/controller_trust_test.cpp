#include "controller_trust.h"
#include "runtime/trusted_devices.h"
#include <fstream>
#include <iostream>
#include <stdexcept>

using crossdesk::ControllerTrust;
using crossdesk::TrustedDevices;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
struct Profile {
  fs::path root = fs::temp_directory_path() / ("crossdesk-pair-" + TrustedDevices::Nonce());
  ~Profile() { std::error_code ec; fs::remove_all(root, ec); }
};
void Check(bool ok, const char* label) {
  if (!ok) throw std::runtime_error(label);
}
void CheckUnavailable(const fs::path& path, bool create) {
  try { ControllerTrust::Open(path, create); }
  catch (const std::invalid_argument&) { return; }
  throw std::runtime_error("unexpected replacement identity");
}
}

int main() {
  try {
    Profile profile;
    const auto directory = profile.root / "ai";
    const auto identity = ControllerTrust::Open(directory, true);
    const auto info = identity->PublicInfo();
    const auto device = TrustedDevices::ParsePairingInfo(info.at("pairing").get<std::string>());
    Check(info.size() == 2 && device.has_value(), "public information must import on desktop");
    Check(info.at("fingerprint") == TrustedDevices::Fingerprint(device->public_key), "fingerprint mismatch");
    const auto next = ControllerTrust::Open(directory, false);
    Check(next->PublicInfo() == info && ControllerTrust::Open(directory, true)->PublicInfo() == info,
          "reopen or export changed the identity");

    TrustedDevices host(profile.root / "host", profile.root / "old-cache");
    const auto nonce = TrustedDevices::Nonce();
    auto challenge = json{{"type", "device_trust_challenge"}, {"version", 1}, {"nonce", nonce}};
    const auto answer = next->Answer(challenge.dump());
    Check(answer && !answer->empty(), "missing proof");
    const auto proof = json::parse(*answer);
    const auto verified = TrustedDevices::Verify(proof, nonce);
    Check(verified == device && !host.Contains(verified->public_key), "unlisted key admitted");
    host.Add(*device);
    Check(host.Contains(verified->public_key), "paired device not admitted");
    host.Remove(device->public_key);
    Check(!host.Contains(verified->public_key), "revoked key admitted");
    Check(!TrustedDevices::Verify(proof, TrustedDevices::Nonce()), "stale proof accepted");
    challenge["nonce"] = "invalid";
    Check(next->Answer(challenge.dump()).value_or("unexpected").empty(), "invalid challenge signed");

    CheckUnavailable(profile.root / "missing", false);
    Check(!fs::exists(profile.root / "missing" / "identity.json"), "connection created a key");
    std::ofstream(directory / "identity.json") << "{}";
    CheckUnavailable(directory, true);
    CheckUnavailable(directory, false);
    fs::remove(directory / "identity.json");
    CheckUnavailable(directory, true);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

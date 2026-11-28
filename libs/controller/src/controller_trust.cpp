#include "controller_trust.h"
#include "runtime/device_identity_store.h"
#include <stdexcept>

namespace crossdesk {
using mobile_controller::DeviceTrustIdentity;
namespace { constexpr char kControllerName[] = "CrossDesk AI / CLI"; }

ControllerTrust::ControllerTrust(std::string_view seed)
    : identity_(seed), id_("cli-" + identity_.Fingerprint().substr(0, 16)) {}

std::shared_ptr<ControllerTrust> ControllerTrust::Open(const std::filesystem::path& directory, bool create) {
  if (directory.empty()) throw std::invalid_argument("TRUST_IDENTITY_UNAVAILABLE");
  try {
    const bool initialized = std::filesystem::symlink_status(directory / "identity.json.lock").type() !=
                             std::filesystem::file_type::not_found;
    if (!create && std::filesystem::symlink_status(directory / "identity.json").type() ==
                       std::filesystem::file_type::not_found)
      throw std::runtime_error("Missing identity");
    std::shared_ptr<ControllerTrust> identity;
    device_identity_store::Update(directory, [&](nlohmann::json& document, bool exists) {
      if (!exists) {
        if (!create || initialized) throw std::runtime_error("Missing identity");
        document["trust_private_key"] = DeviceTrustIdentity::GeneratePrivateKey();
      }
      identity.reset(new ControllerTrust(document.at("trust_private_key").get_ref<const std::string&>()));
    });
    return identity;
  } catch (const std::exception&) {
    throw std::invalid_argument("TRUST_IDENTITY_UNAVAILABLE");
  }
}

nlohmann::json ControllerTrust::PublicInfo() const {
  return {{"pairing", identity_.PairingInfo(id_, kControllerName)}, {"fingerprint", identity_.Fingerprint()}};
}

std::optional<std::string> ControllerTrust::Answer(std::string_view challenge) const {
  return identity_.ChallengeResponse(challenge, id_, kControllerName);
}
}  // namespace crossdesk

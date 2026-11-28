#pragma once

#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include "mobile_device_trust.h"

namespace crossdesk {
class ControllerTrust {
 public:
  // Only the local pairing command may create an identity. A connection must
  // always use the previously exported key or report a local error.
  static std::shared_ptr<ControllerTrust> Open(const std::filesystem::path& directory, bool create);
  nlohmann::json PublicInfo() const;
  std::optional<std::string> Answer(std::string_view challenge) const;
 private:
  explicit ControllerTrust(std::string_view seed);
  mobile_controller::DeviceTrustIdentity identity_;
  std::string id_;
};
}  // namespace crossdesk

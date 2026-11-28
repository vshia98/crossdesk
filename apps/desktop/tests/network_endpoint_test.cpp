#include "allowed_endpoint.h"
#include "config_center.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using crossdesk::ConfigCenter;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

int main() {
  const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const auto directory = fs::temp_directory_path() / ("crossdesk-endpoint-test-" + unique);
  fs::create_directory(directory);
  const auto path = directory / "config.ini";
  try {
    ConfigCenter fresh(path.string());
    Check(!fresh.IsSelfHosted() && fresh.GetDefaultServerHost().empty(), "fresh public endpoint");
    Check(fresh.GetConnectionMode() == ConfigCenter::CONNECTION_MODE::DIRECT_IP, "fresh direct mode");

    std::ofstream(path) << "[Settings]\nenable_self_hosted = true\nsignal_server_port = 9099\n"
                        << "signal_server_host = wss://API.CrossDesk.CN.:9099/signal\nconnection_mode = id\n";
    ConfigCenter upgraded(path.string());
    Check(!upgraded.IsSelfHosted() && upgraded.GetSignalServerHost().empty(), "legacy endpoint survived");
    Check(upgraded.GetConnectionMode() == ConfigCenter::CONNECTION_MODE::DIRECT_IP, "legacy direct mode");
    Check(upgraded.SetSelfHosted(true) != 0, "reactivated the legacy endpoint");
    Check(upgraded.SetServerHost("crossdesk.cn") != 0, "accepted public host");
    Check(upgraded.SetServerEndpoint("https://a.CrossDesk.CN.:443/ws", 9099) != 0, "accepted public URL");
    Check(upgraded.ApplySharedHostConfig("[Settings]\nshared_identity_config_version=1\n"
          "enable_self_hosted=true\nsignal_server_host=api.crossdesk.cn\ntrusted_devices_only=true\n") == 0 &&
          !upgraded.IsSelfHosted() && upgraded.GetSignalServerHost().empty() && upgraded.IsTrustedDevicesOnly(),
          "shared profile did not migrate safely");
    Check(upgraded.SetServerEndpoint("wss://relay.example.org:9443/signal", 9099) == 0 &&
          upgraded.SetSelfHosted(true) == 0, "private endpoint rejected");
    ConfigCenter restored(path.string());
    Check(restored.IsSelfHosted() && restored.GetSignalServerHost() == "relay.example.org/signal" &&
          restored.GetSignalServerPort() == 9443, "private endpoint lost");
    Check(!crossdesk::IsAllowedWebLink("https://reports.crossdesk.cn./v1") &&
          !crossdesk::IsAllowedWebLink("https://github.com@api.crossdesk.cn/v1") &&
          !crossdesk::IsAllowedWebLink("http://x.crossdesk.cn\\@github.com/") &&
          crossdesk::IsAllowedWebLink("https://github.com/vshia98/crossdesk#releases"),
          "web link host policy");
  } catch (const std::exception& error) {
    fs::remove_all(directory);
    std::cerr << error.what() << '\n';
    return 1;
  }
  fs::remove_all(directory);
  return 0;
}

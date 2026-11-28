#pragma once

#include "ice_server_config.h"
#include "network_endpoint_policy.h"
#include "signal_server_address.h"

namespace crossdesk {

inline std::optional<minirtc::SignalServerAddress> AllowedSignalAddress(std::string_view input) {
  auto address = minirtc::ParseSignalServerAddress(input);
  if (!address || !IsAllowedNetworkHost(address->host)) return std::nullopt;
  return address;
}

inline void FilterIceServers(minirtc::IceServerConfiguration& config) {
  auto& servers = config.servers;
  servers.erase(std::remove_if(servers.begin(), servers.end(), [](const auto& server) {
    return !IsAllowedNetworkHost(server.host);
  }), servers.end());
}

}  // namespace crossdesk

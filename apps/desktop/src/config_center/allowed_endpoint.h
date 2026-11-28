#pragma once

#include <minirtc.h>
#include <network_endpoint_policy.h>

#include <string_view>

namespace crossdesk {

inline bool ParseAllowedSignalServer(std::string_view input, MiniRtcSignalServerAddress& address) {
  return MiniRtcParseSignalServerAddress(input.data(), input.size(), &address) == 0 &&
         IsAllowedNetworkHost(address.host);
}

inline bool IsAllowedWebLink(std::string_view url) {
  const auto scheme = url.find("://");
  if (scheme == url.npos || (url.substr(0, scheme) != "https" && url.substr(0, scheme) != "http"))
    return false;
  url.remove_prefix(scheme + 3);
  if (url.find_first_of("\\\r\n\t") != url.npos || url.find(char{0}) != url.npos) return false;
  const auto authority = url.substr(0, url.find_first_of("/?#"));
  MiniRtcSignalServerAddress address{};
  return !authority.empty() && authority.find(' ') == authority.npos &&
         ParseAllowedSignalServer(authority, address);
}

}  // namespace crossdesk

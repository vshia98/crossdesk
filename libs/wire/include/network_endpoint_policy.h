#pragma once

#include <string>
#include <string_view>

namespace crossdesk {

// Accept a bare host, never a URL or host:port. The transport validates the
// numeric IPv6 address. Do this before passing a name to any resolver.
inline bool IsAllowedNetworkHost(std::string_view host) {
  if (host.empty() || host.size() > 254) return false;
  if (host.front() == '[' && host.back() == ']') {
    host = host.substr(1, host.size() - 2);
    if (host.find(':') == host.npos) return false;
  }
  const auto colon = host.find(':');
  if (colon != host.npos) {
    const auto scope = host.find('%');
    if (scope != host.npos) {
      const auto zone = host.substr(scope + 1);
      if (zone.empty() || zone.find_first_not_of(
              "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != zone.npos)
        return false;
      host = host.substr(0, scope);
    }
    return host.find(':', colon + 1) != host.npos &&
           host.find_first_not_of("0123456789abcdefABCDEF:.") == host.npos;
  }
  if (host.back() == '.') host.remove_suffix(1);
  if (host.empty() || host.size() > 253) return false;
  std::string name;
  name.reserve(host.size());
  size_t label_length = 0;
  for (char c : host) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    if (c == '.') {
      if (label_length == 0 || name.back() == '-') return false;
      label_length = 0;
    } else {
      const bool alphanumeric = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
      if ((!alphanumeric && c != '-') || (c == '-' && label_length == 0) ||
          ++label_length > 63) return false;
    }
    name += c;
  }
  constexpr std::string_view suffix = ".crossdesk.cn";
  return label_length != 0 && name.back() != '-' && name != "crossdesk.cn" &&
         (name.size() < suffix.size() ||
          name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0);
}

}  // namespace crossdesk

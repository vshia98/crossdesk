#ifdef NDEBUG
#undef NDEBUG
#endif

#include "minirtc_network_policy.h"

#include <cassert>

int main() {
  using namespace crossdesk;
  using namespace minirtc;
  assert(!AllowedSignalAddress("wss://API.CrossDesk.CN.:9099/path"));
  assert(!AllowedSignalAddress("crossdesk.cn"));
  const auto allowed = AllowedSignalAddress("https://relay.example.test:8443/channel");
  assert(allowed && allowed->host == "relay.example.test" && allowed->port == 8443);
  assert(AllowedSignalAddress("wss://[::1]:9099"));

  const auto expiry = IceUnixTime() + 3600;
  const nlohmann::json mixed = {
      {"id", "a1"}, {"version", 1}, {"expires_at", expiry}, {"servers", {
          {{"urls", {"stun:stun.CrossDesk.CN.:3478", "stun:stun.example.test:3478"}}},
          {{"urls", {"turn:crossdesk.cn:3478?transport=tcp", "turn:relay.example.test:3478?transport=udp"}},
           {"username", "test"}, {"credential", "test"}, {"expires_at", expiry}}
      }}};
  IceServerConfiguration config;
  assert(ParseIceServerConfiguration(mixed, config));
  FilterIceServers(config);
  assert(config.servers.size() == 2);
  assert(!config.servers[0].turn && config.servers[0].host == "stun.example.test");
  assert(config.servers[1].turn && config.servers[1].host == "relay.example.test");
  assert(config.servers[1].password == "test" && config.Fresh());

  // Older servers send UDP and TCP copies of one parsed TURN endpoint.
  IceServerEndpoint legacy;
  assert(ParseIceServerUrl("turn:relay.CROSSDESK.cn.", legacy));
  config.servers = {legacy};
  legacy.tcp = true;
  config.servers.push_back(legacy);
  FilterIceServers(config);
  assert(config.servers.empty());
}

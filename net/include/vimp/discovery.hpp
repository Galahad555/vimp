// LAN discovery: lets players find servers on the same network (or on a virtual LAN
// such as Radmin VPN, Hamachi, ZeroTier or Tailscale) without typing an IP and
// without opening router ports.
//
// The server answers small UDP queries on kDiscoveryPort. The client broadcasts a
// query on every network adapter (directed broadcast per subnet, plus
// 255.255.255.255) and collects the answers.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vimp {

inline constexpr uint16_t kDiscoveryPort = 7778;

struct LanServerInfo {
    std::string address;   // IP the answer came from
    uint16_t port = 0;     // game port
    std::string name;
    uint8_t players = 0;
    uint8_t max_players = 0;
    uint16_t protocol = 0;
};

// Encoding of the two discovery datagrams (exposed for tests).
std::vector<uint8_t> encode_discovery_query();
bool is_discovery_query(const uint8_t* data, std::size_t size);
std::vector<uint8_t> encode_discovery_reply(const LanServerInfo& info);
bool decode_discovery_reply(const uint8_t* data, std::size_t size, LanServerInfo& out);

// Server side. Non-blocking; call poll() regularly.
class DiscoveryResponder {
public:
    DiscoveryResponder() = default;
    ~DiscoveryResponder();
    DiscoveryResponder(const DiscoveryResponder&) = delete;
    DiscoveryResponder& operator=(const DiscoveryResponder&) = delete;

    bool open(uint16_t port = kDiscoveryPort);
    void close();
    // info.address is ignored; players/max/name/port are sent as given.
    void poll(const LanServerInfo& info);
    bool is_open() const { return sock_ != kInvalid; }

private:
    static constexpr intptr_t kInvalid = -1;
    intptr_t sock_ = kInvalid;
};

// Client side. Blocks for timeout_ms; call it from a worker thread.
// extra_targets: additional unicast addresses to ask (e.g. a typed IP).
std::vector<LanServerInfo> discover_lan_servers(uint32_t timeout_ms = 1200,
                                                uint16_t port = kDiscoveryPort,
                                                const std::vector<std::string>& extra_targets = {});

// IPv4 broadcast addresses of all active adapters (for logs and tests).
std::vector<std::string> local_broadcast_addresses();
// IPv4 addresses of this PC (shown to the host so friends can type it).
std::vector<std::string> local_ipv4_addresses();

// This PC's addresses with what they are, for "your friends join with ...".
struct LocalAddress {
    std::string ip;
    std::string adapter;   // the adapter's name (Windows), may be empty
    std::string kind;      // "LAN", "Radmin VPN", "Hamachi", "ZeroTier", "virtual" (not useful to friends)
};
std::vector<LocalAddress> local_addresses();
// "192.168.100.4 (your network, Wi-Fi)", "26.1.2.3 (Radmin VPN)", virtual ones last and marked;
// ":port" only when it is not the default port.
std::vector<std::string> describe_addresses(uint16_t port);
// Pure classification (unit-tested): from the adapter's name / description and the IP.
std::string classify_address(const std::string& ip, const std::string& adapter_text);

} // namespace vimp

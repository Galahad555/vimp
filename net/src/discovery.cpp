#include "vimp/discovery.hpp"

#include <cctype>
#include "vimp/proto.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <iphlpapi.h>
using socklen_t = int;
#else
#  include <arpa/inet.h>
#  include <fcntl.h>
#  include <ifaddrs.h>
#  include <net/if.h>
#  include <netinet/in.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

namespace vimp {

namespace {

constexpr char kQueryMagic[4] = {'V', 'M', 'P', '?'};
constexpr char kReplyMagic[4] = {'V', 'M', 'P', '!'};

#ifdef _WIN32
using sock_t = SOCKET;
constexpr sock_t kBad = INVALID_SOCKET;
void close_sock(sock_t s) { closesocket(s); }
void set_nonblocking(sock_t s)
{
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}
struct WsaGuard {
    bool ok = false;
    WsaGuard()
    {
        WSADATA d;
        ok = WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }
    ~WsaGuard()
    {
        if (ok)
            WSACleanup();
    }
};
#else
using sock_t = int;
constexpr sock_t kBad = -1;
void close_sock(sock_t s) { ::close(s); }
void set_nonblocking(sock_t s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
struct WsaGuard {
    bool ok = true;
};
#endif

std::string ip_to_string(const in_addr& a)
{
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return buf;
}

} // namespace

std::vector<uint8_t> encode_discovery_query()
{
    Writer w;
    for (char c : kQueryMagic)
        w.u8(static_cast<uint8_t>(c));
    w.u16(kProtocolVersion);
    return w.take();
}

bool is_discovery_query(const uint8_t* data, std::size_t size)
{
    return size >= 6 && std::memcmp(data, kQueryMagic, 4) == 0;
}

std::vector<uint8_t> encode_discovery_reply(const LanServerInfo& info)
{
    Writer w;
    for (char c : kReplyMagic)
        w.u8(static_cast<uint8_t>(c));
    w.u16(kProtocolVersion);
    w.u16(info.port);
    w.u8(info.players);
    w.u8(info.max_players);
    w.str(info.name, 64);
    return w.take();
}

bool decode_discovery_reply(const uint8_t* data, std::size_t size, LanServerInfo& out)
{
    if (size < 4 || std::memcmp(data, kReplyMagic, 4) != 0)
        return false;
    Reader r(data + 4, size - 4);
    out.protocol = r.u16();
    out.port = r.u16();
    out.players = r.u8();
    out.max_players = r.u8();
    out.name = r.str(64);
    return r.ok();
}

DiscoveryResponder::~DiscoveryResponder() { close(); }

bool DiscoveryResponder::open(uint16_t port)
{
    close();
#ifdef _WIN32
    static WsaGuard wsa; // keeps Winsock alive for the process
    if (!wsa.ok)
        return false;
#endif
    sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBad)
        return false;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        close_sock(s);
        return false;
    }
    set_nonblocking(s);
    sock_ = static_cast<intptr_t>(s);
    return true;
}

void DiscoveryResponder::close()
{
    if (sock_ != kInvalid) {
        close_sock(static_cast<sock_t>(sock_));
        sock_ = kInvalid;
    }
}

void DiscoveryResponder::poll(const LanServerInfo& info)
{
    if (sock_ == kInvalid)
        return;
    const auto s = static_cast<sock_t>(sock_);
    const auto reply = encode_discovery_reply(info);
    for (int i = 0; i < 32; ++i) {
        uint8_t buf[512];
        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        const auto n = ::recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                  reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n <= 0)
            break;
        if (!is_discovery_query(buf, static_cast<std::size_t>(n)))
            continue;
        ::sendto(s, reinterpret_cast<const char*>(reply.data()), static_cast<int>(reply.size()), 0,
                 reinterpret_cast<sockaddr*>(&from), from_len);
    }
}

namespace {

struct Iface {
    in_addr addr{};
    in_addr broadcast{};
    std::string text;   // adapter name and description
};

std::vector<Iface> list_ifaces()
{
    std::vector<Iface> out;
#ifdef _WIN32
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buf(size);
    auto* aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                                 GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, aa, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                               GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, aa, &size);
    }
    if (rc != NO_ERROR)
        return out;
    for (auto* a = aa; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET)
                continue;
            const auto* sin = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            Iface f;
            f.addr = sin->sin_addr;
            const ULONG prefix = u->OnLinkPrefixLength;
            const uint32_t mask = prefix == 0 ? 0u : (prefix >= 32 ? 0xFFFFFFFFu : ~((1u << (32 - prefix)) - 1u));
            const uint32_t host = ntohl(sin->sin_addr.s_addr);
            f.broadcast.s_addr = htonl(host | ~mask);
            auto narrow = [](const wchar_t* w) {
                std::string s;
                for (; w && *w; ++w)
                    s.push_back(*w < 0x80 ? static_cast<char>(*w) : '?');
                return s;
            };
            f.text = narrow(a->FriendlyName) + " | " + narrow(a->Description);
            out.push_back(f);
        }
    }
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0)
        return out;
    for (auto* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET)
            continue;
        if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK))
            continue;
        Iface f;
        f.addr = reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr;
        f.text = i->ifa_name ? i->ifa_name : "";
        if ((i->ifa_flags & IFF_BROADCAST) && i->ifa_broadaddr)
            f.broadcast = reinterpret_cast<sockaddr_in*>(i->ifa_broadaddr)->sin_addr;
        else
            f.broadcast.s_addr = htonl(INADDR_BROADCAST);
        out.push_back(f);
    }
    freeifaddrs(list);
#endif
    return out;
}

} // namespace

std::vector<std::string> local_broadcast_addresses()
{
    std::set<std::string> s;
    for (const auto& f : list_ifaces())
        s.insert(ip_to_string(f.broadcast));
    return {s.begin(), s.end()};
}

std::vector<std::string> local_ipv4_addresses()
{
    std::vector<std::string> v;
    for (const auto& f : list_ifaces())
        v.push_back(ip_to_string(f.addr));
    return v;
}

std::string classify_address(const std::string& ip, const std::string& adapter_text)
{
    std::string t;
    for (char ch : adapter_text)
        t.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    auto has = [&](const char* s) { return t.find(s) != std::string::npos; };
    if (has("radmin") || ip.rfind("26.", 0) == 0)
        return "Radmin VPN";
    if (has("hamachi") || ip.rfind("25.", 0) == 0)
        return "Hamachi";
    if (has("zerotier"))
        return "ZeroTier";
    if (ip.rfind("169.254.", 0) == 0 || has("virtualbox") || has("vmware") || has("hyper-v") || has("vethernet") ||
        has("wsl") || has("docker") || has("loopback") || has("bluetooth") || has("tap-windows") ||
        has("wireguard") || has("openvpn") || ip.rfind("192.168.56.", 0) == 0)
        return "virtual";
    return "LAN";
}

std::vector<LocalAddress> local_addresses()
{
    std::vector<LocalAddress> v;
    for (const auto& f : list_ifaces()) {
        LocalAddress a;
        a.ip = ip_to_string(f.addr);
        a.adapter = f.text.substr(0, f.text.find(" | "));
        a.kind = classify_address(a.ip, f.text);
        v.push_back(a);
    }
    // Most useful first: LAN, then the VPNs, virtual ones last.
    auto rank = [](const std::string& k) { return k == "LAN" ? 0 : k == "virtual" ? 2 : 1; };
    std::stable_sort(v.begin(), v.end(), [&](const LocalAddress& x, const LocalAddress& y) { return rank(x.kind) < rank(y.kind); });
    return v;
}

std::vector<std::string> describe_addresses(uint16_t port)
{
    std::vector<std::string> out;
    for (const auto& a : local_addresses()) {
        std::string s = a.ip;
        if (port != kDefaultPort)
            s += ":" + std::to_string(port);
        if (a.kind == "LAN")
            s += " (your network" + (a.adapter.empty() ? std::string() : ", " + a.adapter) + ")";
        else if (a.kind == "virtual")
            s += " (virtual" + (a.adapter.empty() ? std::string() : ": " + a.adapter) + ", won't work)";
        else
            s += " (" + a.kind + ")";
        out.push_back(s);
    }
    return out;
}

std::vector<LanServerInfo> discover_lan_servers(uint32_t timeout_ms, uint16_t port,
                                                const std::vector<std::string>& extra_targets)
{
    std::vector<LanServerInfo> found;
    WsaGuard wsa;
    if (!wsa.ok)
        return found;
    sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBad)
        return found;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    set_nonblocking(s);

    std::set<std::string> targets;
    targets.insert("255.255.255.255");
    targets.insert("127.0.0.1"); // a server on this same PC
    for (const auto& b : local_broadcast_addresses())
        targets.insert(b);
    for (const auto& t : extra_targets)
        targets.insert(t);

    const auto query = encode_discovery_query();
    auto send_all = [&] {
        for (const auto& t : targets) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            if (inet_pton(AF_INET, t.c_str(), &a.sin_addr) != 1)
                continue;
            ::sendto(s, reinterpret_cast<const char*>(query.data()), static_cast<int>(query.size()), 0,
                     reinterpret_cast<sockaddr*>(&a), sizeof(a));
        }
    };
    send_all();

    const auto start = std::chrono::steady_clock::now();
    bool resent = false;
    std::set<std::string> seen;
    // Our own addresses: a reply from 127.0.0.1 and from our LAN IP is the same server.
    const auto own = local_ipv4_addresses();
    for (;;) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
        if (elapsed >= static_cast<long long>(timeout_ms))
            break;
        if (!resent && elapsed > static_cast<long long>(timeout_ms) / 2) {
            send_all(); // UDP may drop the first burst
            resent = true;
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        timeval tv{0, 50 * 1000};
        if (::select(static_cast<int>(s + 1), &rd, nullptr, nullptr, &tv) <= 0)
            continue;
        uint8_t buf[512];
        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        const auto n = ::recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                  reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n <= 0)
            continue;
        LanServerInfo info;
        if (!decode_discovery_reply(buf, static_cast<std::size_t>(n), info))
            continue;
        info.address = ip_to_string(from.sin_addr);
        const bool is_self = info.address == "127.0.0.1" ||
                             std::find(own.begin(), own.end(), info.address) != own.end();
        const std::string key = (is_self ? std::string("self") : info.address) + ":" + std::to_string(info.port);
        if (!seen.insert(key).second) {
            // Prefer a LAN address over loopback for display, keep loopback to connect.
            continue;
        }
        if (is_self)
            info.address = "127.0.0.1";
        found.push_back(info);
    }
    close_sock(s);
    return found;
}

} // namespace vimp

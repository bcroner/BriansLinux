// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// brians-net: brings up an Ethernet interface with DHCP, using BriansSoftwareNet as the
// client. bs_net speaks raw frames, so it runs here over an AF_PACKET socket; the lease
// it obtains is then given to the kernel's own network stack.
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <net/route.h>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "bs_net.h"

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// What the DHCP ACK said. bs_net keeps only address, router and DNS, and falls back to
// fixed defaults for anything missing, so the options are read here from the frames.
struct Lease {
    bool     acked = false;
    uint32_t ip = 0, mask = 0, router = 0, dns = 0;
    uint32_t seconds = 0;
};

int               g_sock = -1;
uint8_t           g_mac[6];
Lease             g_lease;
Clock::time_point g_last_send;
constexpr auto    kReplyWait = 4s; // how long to listen after each frame sent
constexpr uint32_t kXid = 0x42534E54; // the transaction id bs_net uses ("BSNT")

[[noreturn]] void sys_fail(const std::string& what) { throw std::runtime_error(what + ": " + strerror(errno)); }

uint32_t be32(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }

// False for a DHCP reply that isn't a usable answer to us. bs_net itself doesn't check the
// transaction id or tell ACK from NAK.
bool screen_dhcp(const uint8_t* f, int n) {
    if (n < 42 + 240 || f[12] != 0x08 || f[13] != 0 || f[14] != 0x45 || f[23] != 17) return true;
    if ((f[36] << 8 | f[37]) != 68) return true;
    const uint8_t* bp = f + 42;
    const int len = n - 42;
    if (bp[0] != 2 || be32(bp + 4) != kXid || memcmp(bp + 28, g_mac, 6) != 0 || be32(bp + 236) != 0x63825363) return false;
    Lease l;
    l.ip = be32(bp + 16);
    int type = 0;
    for (int i = 240; i < len && bp[i] != 255;) {
        if (bp[i] == 0) { ++i; continue; }
        if (i + 1 >= len || i + 2 + bp[i + 1] > len) return false;
        const uint8_t opt = bp[i], ol = bp[i + 1];
        const uint8_t* v = bp + i + 2;
        if (opt == 53 && ol == 1) type = v[0];
        if (opt == 1 && ol == 4) l.mask = be32(v);
        if (opt == 3 && ol >= 4) l.router = be32(v);
        if (opt == 6 && ol >= 4) l.dns = be32(v);
        if (opt == 51 && ol == 4) l.seconds = be32(v);
        i += 2 + ol;
    }
    if (type == 5 && l.ip) { l.acked = true; g_lease = l; }
    return type == 2 || type == 5; // OFFER, ACK
}

int send_frame(const void* frame, uint32_t len) {
    g_last_send = Clock::now();
    return send(g_sock, frame, len, 0) == static_cast<ssize_t>(len) ? 0 : -1;
}

// bs_net polls this a fixed number of times. Block briefly while an answer may still come,
// so it neither spins the CPU nor gives up too soon; after that return at once.
int recv_frame(void* buf, uint32_t max) {
    auto left = std::chrono::ceil<std::chrono::milliseconds>(g_last_send + kReplyWait - Clock::now()).count();
    if (left <= 0) return 0;
    pollfd p{g_sock, POLLIN, 0};
    if (poll(&p, 1, static_cast<int>(left)) <= 0) return 0;
    sockaddr_ll from{};
    socklen_t fl = sizeof(from);
    ssize_t n = recvfrom(g_sock, buf, max, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &fl);
    if (n <= 0 || from.sll_pkttype == PACKET_OUTGOING) return 0;
    return screen_dhcp(static_cast<const uint8_t*>(buf), static_cast<int>(n)) ? static_cast<int>(n) : 0;
}

void get_mac(uint8_t mac[6]) { memcpy(mac, g_mac, 6); }

std::string ip_text(uint32_t ip) {
    char b[20];
    bs_net_format_ip(ip, b);
    return b;
}

std::string find_interface() {
    for (const auto& e : std::filesystem::directory_iterator("/sys/class/net")) {
        std::ifstream t(e.path() / "type");
        int type = 0;
        t >> type;
        if (type == 1 && std::filesystem::exists(e.path() / "device")) return e.path().filename();
    }
    throw std::runtime_error("no Ethernet interface");
}

ifreq request_for(const std::string& ifname) {
    ifreq r{};
    if (ifname.size() >= IFNAMSIZ) throw std::runtime_error("interface name too long");
    memcpy(r.ifr_name, ifname.c_str(), ifname.size() + 1);
    return r;
}

void bring_up(int s, const std::string& ifname) {
    ifreq r = request_for(ifname);
    if (ioctl(s, SIOCGIFFLAGS, &r) != 0) sys_fail(ifname);
    r.ifr_flags = static_cast<short>(r.ifr_flags | IFF_UP | IFF_RUNNING);
    if (ioctl(s, SIOCSIFFLAGS, &r) != 0) sys_fail(ifname + " up");
}

void open_raw(const std::string& ifname) {
    if (g_sock >= 0) close(g_sock);
    g_sock = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (g_sock < 0) sys_fail("packet socket");
    ifreq r = request_for(ifname);
    if (ioctl(g_sock, SIOCGIFHWADDR, &r) != 0) sys_fail(ifname + " address");
    memcpy(g_mac, r.ifr_hwaddr.sa_data, 6);
    sockaddr_ll a{};
    a.sll_family = AF_PACKET;
    a.sll_protocol = htons(ETH_P_ALL);
    a.sll_ifindex = static_cast<int>(if_nametoindex(ifname.c_str()));
    if (bind(g_sock, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) sys_fail(ifname + " bind");
}

bool get_lease(const std::string& ifname) {
    g_lease = {};
    open_raw(ifname);
    const bs_net_nic_ops_t ops{send_frame, recv_frame, get_mac, nullptr};
    bs_net_init(&ops); // does the DHCP exchange
    close(g_sock);
    g_sock = -1;
    return bs_net_get_config()->dhcp_bound && g_lease.acked && g_lease.ip == bs_net_get_config()->local_ip;
}

sockaddr as_sockaddr(uint32_t ip) {
    sockaddr_in in{};
    in.sin_family = AF_INET;
    in.sin_addr.s_addr = htonl(ip);
    sockaddr out;
    memcpy(&out, &in, sizeof(out));
    return out;
}

void apply_lease(int s, const std::string& ifname, const Lease& l) {
    ifreq r = request_for(ifname);
    r.ifr_addr = as_sockaddr(l.ip);
    if (ioctl(s, SIOCSIFADDR, &r) != 0) sys_fail("set address");
    r.ifr_netmask = as_sockaddr(l.mask ? l.mask : 0xFFFFFF00u);
    if (ioctl(s, SIOCSIFNETMASK, &r) != 0) sys_fail("set netmask");
    if (l.router) {
        rtentry rt{};
        rt.rt_dst = as_sockaddr(0);
        rt.rt_genmask = as_sockaddr(0);
        rt.rt_gateway = as_sockaddr(l.router);
        rt.rt_flags = RTF_UP | RTF_GATEWAY;
        std::string dev = ifname;
        rt.rt_dev = dev.data();
        if (ioctl(s, SIOCADDRT, &rt) != 0 && errno != EEXIST) sys_fail("default route");
    }
    if (l.dns) {
        std::ofstream("/etc/resolv.conf.tmp") << "nameserver " << ip_text(l.dns) << "\n";
        std::filesystem::rename("/etc/resolv.conf.tmp", "/etc/resolv.conf");
    }
}

void notify_ready() {
    static bool sent = false;
    const char* v = getenv("NOTIFY_FD");
    if (sent || !v) return;
    sent = true;
    int fd = atoi(v);
    if (fd > 2) {
        if (write(fd, "READY=1\n", 8) != 8) std::cerr << "brians-net: notify failed\n";
        close(fd);
    }
}
} // namespace

int main(int argc, char** argv) {
    bool once = false;
    std::string ifname;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--once") once = true;
        else if (a[0] != '-' && ifname.empty()) ifname = a;
        else {
            std::cout << "usage: brians-net [--once] [INTERFACE]\n";
            return a == "--help" ? 0 : 2;
        }
    }
    try {
        int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (s < 0) sys_fail("socket");
        bring_up(s, "lo");
        if (ifname.empty()) ifname = find_interface();
        bring_up(s, ifname);
        for (int wait = 1;;) {
            if (!get_lease(ifname)) {
                std::cerr << "brians-net: no DHCP answer on " << ifname << std::endl;
                if (once) return 1;
                sleep(static_cast<unsigned>(wait));
                wait = std::min(wait * 2, 60);
                continue;
            }
            wait = 1;
            apply_lease(s, ifname, g_lease);
            std::cout << "brians-net: " << ifname << " " << ip_text(g_lease.ip) << " mask " << ip_text(g_lease.mask)
                      << " router " << ip_text(g_lease.router) << " dns " << ip_text(g_lease.dns) << " lease "
                      << g_lease.seconds << " s" << std::endl;
            notify_ready();
            if (once) return 0;
            // Renew half way through, as DHCP clients do. No lease time means a day.
            sleep(std::max(30u, (g_lease.seconds ? g_lease.seconds : 86400u) / 2));
        }
    } catch (const std::exception& e) {
        std::cerr << "brians-net: " << e.what() << "\n";
        return 1;
    }
}

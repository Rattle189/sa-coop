#include "common/api/nat-traversal/TracePath.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifdef _WIN32
#include <iphlpapi.h>
#include <icmpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#endif

#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

#ifndef _WIN32
// The Linux build. Echo requests with a short life need a raw socket or the kernel's ping sockets, which most systems
// keep from an ordinary program: the log says so in place of the routers.
std::string TracePath(uint32_t ipNet, const std::atomic<bool>& quit) { return "(no route trace in the Linux build: use traceroute)"; }

// the interface whose own address the system picks for a datagram to that address
std::string WayOut(uint32_t ipNet) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return "unknown";
    sockaddr_in to{}, own{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = ipNet;
    to.sin_port = htons(9);
    socklen_t len = sizeof(own);
    bool ok = ::connect(s, (sockaddr*)&to, sizeof(to)) == 0 && ::getsockname(s, (sockaddr*)&own, &len) == 0;
    ::close(s);
    if (!ok) return "unknown";
    std::string name = "unknown";
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) == 0) {
        for (ifaddrs* a = list; a; a = a->ifa_next)
            if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && ((sockaddr_in*)a->ifa_addr)->sin_addr.s_addr == own.sin_addr.s_addr) {
                name = Format("%s%s", a->ifa_name, (a->ifa_flags & IFF_POINTOPOINT) ? " (point to point)" : "");
                break;
            }
        freeifaddrs(list);
    }
    return name;
}
#else
std::string TracePath(uint32_t ipNet, const std::atomic<bool>& quit) {
    HANDLE icmp = IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE) return "(no ICMP here)";
    char data[] = "SA-COOP";
    // the reply, the echoed data, and the quoted header of a router's "time exceeded", with room to spare
    alignas(8) unsigned char reply[sizeof(ICMP_ECHO_REPLY) + sizeof(data) + 64];
    std::string hops, end = "the address itself did not answer";
    for (int ttl = 1, silent = 0; ttl <= 20 && silent < 4; ++ttl) {
        if (quit) {
            end = "stopped";
            break;
        }
        IP_OPTION_INFORMATION opt{};
        opt.Ttl = (UCHAR)ttl;
        DWORD n = IcmpSendEcho(icmp, ipNet, data, sizeof(data), &opt, reply, sizeof(reply), 800);
        const auto* r = (const ICMP_ECHO_REPLY*)reply;
        hops += hops.empty() ? "" : ", ";
        if (!n) {
            hops += "*";
            ++silent;
            continue;
        }
        silent = 0;
        hops += IpForLog(r->Address);
        if (r->Status == IP_SUCCESS) {
            end = Format("reached in %d hops", ttl);
            break;
        }
        if (r->Status != IP_TTL_EXPIRED_TRANSIT) {
            end = Format("that router says the address is unreachable, status %lu", (unsigned long)r->Status);
            break;
        }
    }
    IcmpCloseHandle(icmp);
    return (hops.empty() ? "" : hops + " ") + "(" + end + ")";
}

std::string WayOut(uint32_t ipNet) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = ipNet;
    DWORD index = 0;
    if (GetBestInterfaceEx((sockaddr*)&to, &index) != NO_ERROR) return "unknown";
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buf;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && rc == ERROR_BUFFER_OVERFLOW; ++i) {
        buf.resize(size);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                  (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
    }
    if (rc != NO_ERROR) return Format("interface %lu", (unsigned long)index);
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next)
        if (a->IfIndex == index)
            return Format("%s (%s), type %lu", WideToUtf8(a->FriendlyName ? a->FriendlyName : L"").c_str(),
                          WideToUtf8(a->Description ? a->Description : L"").c_str(), (unsigned long)a->IfType);
    return Format("interface %lu", (unsigned long)index);
}

#endif

}  // namespace coop::nat

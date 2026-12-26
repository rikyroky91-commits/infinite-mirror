// Infinite Mirror - network diagnostics.
#include "app.h"
#include <iphlpapi.h>
#include <wlanapi.h>

// Which adapter carries the traffic (Wi-Fi or cable) and, for Wi-Fi, band and signal:
// 2.4 GHz and weak signal are the usual causes of stutter in screen mirroring.
static std::wstring DescribeNetwork(bool *warn) {
    *warn = false;
    if (gHotspotOn) return L"Hotspot diretto del PC (senza router)";
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG len = 0;
    GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, nullptr, &len);
    std::vector<BYTE> buf(len ? len : 1);
    auto *list = (IP_ADAPTER_ADDRESSES *)buf.data();
    if (GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &len) != NO_ERROR)
        return L"non rilevata";

    IP_ADAPTER_ADDRESSES *match = nullptr;
    if (!live.localIp.empty()) {
        std::string want = live.localIp;
        size_t pct = want.find('%');
        if (pct != std::string::npos) want.resize(pct);
        for (auto *a = list; a && !match; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp) continue;
            for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
                char s[64] = {0};
                int fam = u->Address.lpSockaddr->sa_family;
                if (fam != AF_INET && fam != AF_INET6) continue;
                const void *addr = fam == AF_INET ? (const void *)&((sockaddr_in *)u->Address.lpSockaddr)->sin_addr
                                                 : (const void *)&((sockaddr_in6 *)u->Address.lpSockaddr)->sin6_addr;
                if (inet_ntop(fam, addr, s, sizeof s) && _stricmp(s, want.c_str()) == 0) { match = a; break; }
            }
        }
    }
    if (!match) {
        DWORD ifIndex = 0;
        // nobody connected yet: the way out to the Internet (any public address will do, nothing is sent)
        if (GetBestInterface(inet_addr("1.1.1.1"), &ifIndex) != NO_ERROR) return L"non rilevata";
        for (auto *a = list; a; a = a->Next) {
            if (a->IfIndex == ifIndex) { match = a; break; }
        }
    }
    if (match) {
        auto *a = match;
        if (a->IfType != IF_TYPE_IEEE80211) return L"Cavo Ethernet (ottimo)";
        std::wstring out = L"Wi-Fi";
        HANDLE wlan = nullptr; DWORD ver = 0;
        if (WlanOpenHandle(2, nullptr, &ver, &wlan) == ERROR_SUCCESS) {
            WLAN_INTERFACE_INFO_LIST *ifs = nullptr;
            if (WlanEnumInterfaces(wlan, nullptr, &ifs) == ERROR_SUCCESS) {
                for (DWORD i = 0; i < ifs->dwNumberOfItems; i++) {
                    if (ifs->InterfaceInfo[i].isState != wlan_interface_state_connected) continue;
                    GUID *g2 = &ifs->InterfaceInfo[i].InterfaceGuid;
                    DWORD sz = 0; PVOID data = nullptr;
                    ULONG channel = 0, quality = 0;
                    if (WlanQueryInterface(wlan, g2, wlan_intf_opcode_channel_number, nullptr, &sz, &data, nullptr) == ERROR_SUCCESS) {
                        channel = *(ULONG *)data; WlanFreeMemory(data);
                    }
                    if (WlanQueryInterface(wlan, g2, wlan_intf_opcode_current_connection, nullptr, &sz, &data, nullptr) == ERROR_SUCCESS) {
                        quality = ((WLAN_CONNECTION_ATTRIBUTES *)data)->wlanAssociationAttributes.wlanSignalQuality;
                        WlanFreeMemory(data);
                    }
                    if (channel) {
                        bool g24 = channel <= 14;
                        out += g24 ? L" 2,4 GHz" : L" 5/6 GHz";
                        out += L" (canale " + std::to_wstring(channel) + L"), segnale " + std::to_wstring(quality) + L"%";
                        if (g24) { out += L" — usa 5 GHz"; *warn = true; }
                        else if (quality < 60) { out += L" — segnale debole"; *warn = true; }
                    }
                    break;
                }
                WlanFreeMemory(ifs);
            }
            WlanCloseHandle(wlan, nullptr);
        }
        return out;
    }
    return L"non rilevata";
}

// IPv4 address of the PC on its own Mobile Hotspot ("Wi-Fi Direct Virtual Adapter"), "" if not up
std::string FindHotspotIPv4() {
    ULONG len = 0;
    GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, nullptr, &len);
    std::vector<BYTE> buf(len ? len : 1);
    auto *list = (IP_ADAPTER_ADDRESSES *)buf.data();
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &len) != NO_ERROR)
        return "";
    for (auto *a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress) continue;
        if (!wcsstr(a->Description, L"Wi-Fi Direct Virtual")) continue;
        char ip[64] = {0};
        auto *sin = (sockaddr_in *)a->FirstUnicastAddress->Address.lpSockaddr;
        inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof ip);
        return ip;
    }
    return "";
}

// true if ip (IPv4, or IPv6 with an optional "%scope" suffix) belongs to the PC's hotspot adapter.
// The iPhone may reach the receiver over IPv6 link-local on the hotspot, not only via 192.168.137.1.
bool IsHotspotAddress(std::string ip) {
    size_t pct = ip.find('%');
    if (pct != std::string::npos) ip.resize(pct);
    ULONG len = 0;
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, nullptr, &len);
    std::vector<BYTE> buf(len ? len : 1);
    auto *list = (IP_ADAPTER_ADDRESSES *)buf.data();
    if (GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &len) != NO_ERROR) return false;
    for (auto *a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !wcsstr(a->Description, L"Wi-Fi Direct Virtual")) continue;
        for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
            char s[64] = {0};
            int fam = u->Address.lpSockaddr->sa_family;
            const void *addr = fam == AF_INET ? (const void *)&((sockaddr_in *)u->Address.lpSockaddr)->sin_addr
                                             : (const void *)&((sockaddr_in6 *)u->Address.lpSockaddr)->sin6_addr;
            if (inet_ntop(fam, addr, s, sizeof s) && _stricmp(s, ip.c_str()) == 0) return true;
        }
    }
    return false;
}

void UpdateNetwork(bool log) {
    bool warn = false;
    std::wstring s = DescribeNetwork(&warn);
    SetText(CTL_ST_NET, s);
    if (log && warn) AppendLog(L"[rete] " + s + L": è la causa più comune di scatti.");
}

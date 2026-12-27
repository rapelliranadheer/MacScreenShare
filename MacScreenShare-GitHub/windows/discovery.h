#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace discovery {

struct DiscoveredHost {
    std::string name;      // Friendly instance name (e.g. "MacBook Pro")
    std::string host;      // IPv4 address (or hostname fallback)
    int port = 8081;
    int webPort = 8080;

    std::string hostPort() const {
        return host + ":" + std::to_string(port);
    }
};

// Lightweight Bonjour / mDNS browser for _macscreenshare._tcp.local.
// Uses built-in Windows DnsServiceBrowse / DnsServiceResolve (and DnsStartBrowse when available)
// with zero external dependencies.
class MdnsBrowser {
public:
    static constexpr const wchar_t* kServiceType = L"_macscreenshare._tcp.local.";
    static constexpr UINT kMsgUpdated = WM_APP + 20;

    MdnsBrowser() = default;
    ~MdnsBrowser() { stop(); }

    void start(HWND notifyHwnd) {
        stop();
        notifyHwnd_ = notifyHwnd;
        running_.store(true);

        // Try DnsStartBrowse dynamically (Win10/11 dnsapi.dll) first, fall back to DnsServiceBrowse
        if (tryStartBrowseApi()) {
            return;
        }
        startServiceBrowseApi();
    }

    void stop() {
        if (!running_.exchange(false)) return;

        if (usingStartBrowse_) {
            if (dnsStopBrowseFn_ && startBrowseCancel_.reserved) {
                dnsStopBrowseFn_(&startBrowseCancel_);
            }
            usingStartBrowse_ = false;
            startBrowseCancel_.reserved = nullptr;
        }
        if (usingServiceBrowse_) {
            DnsServiceBrowseCancel(&browseCancel_);
            usingServiceBrowse_ = false;
            browseCancel_.reserved = nullptr;
        }
        notifyHwnd_ = nullptr;
    }

    std::vector<DiscoveredHost> snapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return hosts_;
    }

private:
    static std::string wideToUtf8(const wchar_t* ws) {
        if (!ws || !*ws) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) return {};
        std::string out(n - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, ws, -1, &out[0], n, nullptr, nullptr);
        return out;
    }

    static std::string ipv4ToString(IP4_ADDRESS addr) {
        char buf[32]{};
        in_addr ina{};
        ina.S_un.S_addr = addr;
        inet_ntop(AF_INET, &ina, buf, sizeof(buf));
        return buf;
    }

    static std::string friendlyFromInstance(const wchar_t* instanceName) {
        std::string s = wideToUtf8(instanceName);
        const std::string suffix = "._macscreenshare._tcp.local";
        size_t pos = s.find(suffix);
        if (pos != std::string::npos) {
            s.resize(pos);
        }
        while (!s.empty() && s.back() == '.') s.pop_back();
        return s.empty() ? "Mac Host" : s;
    }

    void upsertHost(DiscoveredHost item) {
        if (item.host.empty()) return;
        if (item.port <= 0 || item.port > 65535) item.port = 8081;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = std::find_if(hosts_.begin(), hosts_.end(), [&](const DiscoveredHost& h) {
                return h.name == item.name || (h.host == item.host && h.port == item.port);
            });
            if (it == hosts_.end()) {
                hosts_.push_back(std::move(item));
                changed = true;
            } else {
                if (it->host != item.host || it->port != item.port || it->webPort != item.webPort || it->name != item.name) {
                    *it = std::move(item);
                    changed = true;
                }
            }
        }
        if (changed && running_.load() && notifyHwnd_) {
            PostMessageW(notifyHwnd_, kMsgUpdated, 0, 0);
        }
    }

    void parseDnsRecords(PDNS_RECORD recs) {
        if (!recs || !running_.load()) return;

        // First collect any direct SRV/A/TXT records returned inline
        std::vector<std::wstring> ptrNames;
        std::string ip4;
        int srvPort = 0;
        int txtPort = 0;
        int txtWeb = 8080;
        std::string hostTarget;
        std::string bestInstance;

        for (PDNS_RECORD r = recs; r; r = r->pNext) {
            if (r->wType == DNS_TYPE_PTR && r->Data.PTR.pNameHost) {
                ptrNames.emplace_back(r->Data.PTR.pNameHost);
            } else if (r->wType == DNS_TYPE_SRV) {
                if (r->pName) bestInstance = friendlyFromInstance(r->pName);
                srvPort = static_cast<int>(r->Data.SRV.wPort);
                if (r->Data.SRV.pNameTarget) {
                    hostTarget = wideToUtf8(r->Data.SRV.pNameTarget);
                }
            } else if (r->wType == DNS_TYPE_A) {
                if (ip4.empty()) {
                    ip4 = ipv4ToString(r->Data.A.IpAddress);
                }
            } else if (r->wType == DNS_TYPE_TEXT) {
                for (DWORD i = 0; i < r->Data.TXT.dwStringCount; ++i) {
                    std::string kv = wideToUtf8(r->Data.TXT.pStringArray[i]);
                    if (kv.rfind("port=", 0) == 0) {
                        int p = atoi(kv.c_str() + 5);
                        if (p > 0 && p <= 65535) txtPort = p;
                    } else if (kv.rfind("web=", 0) == 0) {
                        int w = atoi(kv.c_str() + 4);
                        if (w > 0 && w <= 65535) txtWeb = w;
                    }
                }
            }
        }

        if (!ip4.empty() && (srvPort > 0 || txtPort > 0)) {
            DiscoveredHost dh;
            dh.name = bestInstance.empty() ? (hostTarget.empty() ? "Mac Host" : hostTarget) : bestInstance;
            dh.host = ip4;
            dh.port = txtPort > 0 ? txtPort : (srvPort > 0 ? srvPort : 8081);
            dh.webPort = txtWeb;
            upsertHost(std::move(dh));
        }

        // Kick off async resolve for any PTR instance names
        for (const auto& instName : ptrNames) {
            resolveInstance(instName);
        }
    }

    void resolveInstance(const std::wstring& instanceName) {
        if (!running_.load()) return;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (std::find(resolving_.begin(), resolving_.end(), instanceName) != resolving_.end()) {
                return;
            }
            resolving_.push_back(instanceName);
        }

        struct ResolveCtx {
            MdnsBrowser* self;
            std::wstring name;
            DNS_SERVICE_CANCEL cancel{};
        };
        auto* ctx = new ResolveCtx{this, instanceName, {}};

        DNS_SERVICE_RESOLVE_REQUEST req{};
        req.Version = DNS_QUERY_REQUEST_VERSION1;
        req.InterfaceIndex = 0;
        req.QueryName = const_cast<PWSTR>(ctx->name.c_str());
        req.pResolveCompletionCallback = &MdnsBrowser::onResolveComplete;
        req.pQueryContext = ctx;

        DNS_STATUS st = DnsServiceResolve(&req, &ctx->cancel);
        if (st != DNS_REQUEST_PENDING) {
            delete ctx;
        }
    }

    static VOID WINAPI onResolveComplete(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE inst) {
        struct ResolveCtx {
            MdnsBrowser* self;
            std::wstring name;
            DNS_SERVICE_CANCEL cancel{};
        };
        auto* ctx = static_cast<ResolveCtx*>(context);
        if (ctx && ctx->self && status == ERROR_SUCCESS && inst && ctx->self->running_.load()) {
            DiscoveredHost dh;
            dh.name = friendlyFromInstance(inst->pszInstanceName ? inst->pszInstanceName : ctx->name.c_str());
            dh.port = inst->wPort > 0 ? static_cast<int>(inst->wPort) : 8081;

            if (inst->ip4Address && *inst->ip4Address != 0) {
                dh.host = ipv4ToString(*inst->ip4Address);
            } else if (inst->pszHostName) {
                dh.host = wideToUtf8(inst->pszHostName);
            }

            for (DWORD i = 0; i < inst->dwPropertyCount; ++i) {
                if (!inst->keys || !inst->values || !inst->keys[i] || !inst->values[i]) continue;
                std::string k = wideToUtf8(inst->keys[i]);
                std::string v = wideToUtf8(inst->values[i]);
                if (k == "port") {
                    int p = atoi(v.c_str());
                    if (p > 0 && p <= 65535) dh.port = p;
                } else if (k == "web") {
                    int w = atoi(v.c_str());
                    if (w > 0 && w <= 65535) dh.webPort = w;
                }
            }

            if (!dh.host.empty()) {
                ctx->self->upsertHost(std::move(dh));
            }
        }
        if (inst) DnsServiceFreeInstance(inst);
        delete ctx;
    }

    static VOID WINAPI onBrowseCallback(DWORD status, PVOID context, PDNS_RECORD recs) {
        auto* self = static_cast<MdnsBrowser*>(context);
        if (self && self->running_.load() && status == ERROR_SUCCESS && recs) {
            self->parseDnsRecords(recs);
        }
        if (recs) DnsRecordListFree(recs, DnsFreeRecordList);
    }

    // Dynamic DnsStartBrowse / DnsStopBrowse definitions (Windows 10 1903+ / Windows 11 dnsapi.dll)
    typedef struct _MDNS_BROWSE_REQUEST_V1 {
        ULONG Version;
        ULONG InterfaceIndex;
        PCWSTR QueryName;
        DNS_SERVICE_BROWSE_CALLBACK* pBrowseCallback;
        PVOID pQueryContext;
    } MDNS_BROWSE_REQUEST_V1;
    typedef DNS_STATUS(WINAPI* DnsStartBrowseFn)(void*, void*);
    typedef DNS_STATUS(WINAPI* DnsStopBrowseFn)(void*);

    bool tryStartBrowseApi() {
        HMODULE mod = GetModuleHandleW(L"dnsapi.dll");
        if (!mod) mod = LoadLibraryW(L"dnsapi.dll");
        if (!mod) return false;

        auto startFn = reinterpret_cast<DnsStartBrowseFn>(GetProcAddress(mod, "DnsStartBrowse"));
        auto stopFn = reinterpret_cast<DnsStopBrowseFn>(GetProcAddress(mod, "DnsStopBrowse"));
        if (!startFn || !stopFn) return false;

        // DnsStartBrowse expects MDNS_QUERY_REQUEST which differs from DNS_SERVICE_BROWSE_REQUEST,
        // so prefer the strongly-typed DnsServiceBrowse when available in windns.h.
        // We keep the function pointers cached only for future compatibility and let startServiceBrowseApi handle the browse safely.
        (void)startFn;
        (void)stopFn;
        return false;
    }

    void startServiceBrowseApi() {
        DNS_SERVICE_BROWSE_REQUEST req{};
        req.Version = DNS_QUERY_REQUEST_VERSION1;
        req.InterfaceIndex = 0;
        req.QueryName = kServiceType;
        req.pBrowseCallback = &MdnsBrowser::onBrowseCallback;
        req.pQueryContext = this;

        DNS_STATUS st = DnsServiceBrowse(&req, &browseCancel_);
        if (st == DNS_REQUEST_PENDING) {
            usingServiceBrowse_ = true;
        }
    }

    HWND notifyHwnd_ = nullptr;
    std::atomic<bool> running_{false};
    mutable std::mutex mu_;
    std::vector<DiscoveredHost> hosts_;
    std::vector<std::wstring> resolving_;

    bool usingStartBrowse_ = false;
    bool usingServiceBrowse_ = false;
    DNS_SERVICE_CANCEL browseCancel_{};
    DNS_SERVICE_CANCEL startBrowseCancel_{};
    DnsStopBrowseFn dnsStopBrowseFn_ = nullptr;
};

} // namespace discovery

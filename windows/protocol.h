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

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace proto {

constexpr uint8_t MSG_AUTH_REQ       = 0x01;
constexpr uint8_t MSG_AUTH_OK        = 0x02;
constexpr uint8_t MSG_AUTH_ERR       = 0x03;
constexpr uint8_t MSG_VIDEO_KEYFRAME = 0x10;
constexpr uint8_t MSG_VIDEO_FRAME    = 0x11;
constexpr uint8_t MSG_INPUT_JSON     = 0x20;
constexpr uint8_t MSG_CONFIG_UPDATE  = 0x30;
constexpr uint8_t MSG_PING           = 0x40;
constexpr uint8_t MSG_PONG           = 0x41;
constexpr uint8_t MSG_CLIPBOARD_TEXT = 0x50;
constexpr uint8_t MSG_AUDIO_PCM      = 0x60;

constexpr size_t HEADER_SIZE = 13;
constexpr uint32_t MAX_PAYLOAD_SIZE = 32u * 1024u * 1024u; // 32 MB safety cap
constexpr uint32_t MAX_CLIPBOARD_BYTES = 256u * 1024u;     // 256 KB plain text cap

struct Header {
    uint8_t  type = 0;
    uint32_t payloadLen = 0;
    uint64_t timestampUs = 0;
};

struct StreamConfig {
    std::string codec = "hevc";
    int width = 1920;
    int height = 1080;
    int logicalWidth = 1920;
    int logicalHeight = 1080;
    int fps = 120;
    int bitrateMbps = 50;
    bool localCursor = false;
    bool clipboardSync = false;
    bool audio = false;
    int audioSampleRate = 48000;
    int audioChannels = 2;
    std::string audioFormat = "s16le";
};

inline uint64_t nowMonotonicUs() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    return static_cast<uint64_t>((static_cast<long double>(cnt.QuadPart) * 1000000.0L) /
                                 static_cast<long double>(freq.QuadPart));
}

inline void writeU32BE(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[3] = static_cast<uint8_t>(v & 0xFF);
}

inline void writeU64BE(uint8_t* dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (56 - i * 8)) & 0xFF);
    }
}

inline uint32_t readU32BE(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8)  |
           static_cast<uint32_t>(src[3]);
}

inline uint64_t readU64BE(const uint8_t* src) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<uint64_t>(src[i]);
    }
    return v;
}

inline void encodeHeader(uint8_t* dst, uint8_t type, uint32_t payloadLen, uint64_t timestampUs) {
    dst[0] = type;
    writeU32BE(dst + 1, payloadLen);
    writeU64BE(dst + 5, timestampUs);
}

inline Header decodeHeader(const uint8_t* src) {
    Header h;
    h.type = src[0];
    h.payloadLen = readU32BE(src + 1);
    h.timestampUs = readU64BE(src + 5);
    return h;
}

inline bool recvExact(SOCKET s, uint8_t* buf, size_t len, const std::atomic<bool>& stopFlag) {
    size_t got = 0;
    while (got < len) {
        if (stopFlag.load(std::memory_order_relaxed)) return false;
        int n = recv(s, reinterpret_cast<char*>(buf + got), static_cast<int>(len - got), 0);
        if (n > 0) {
            got += static_cast<size_t>(n);
        } else if (n == 0) {
            return false;
        } else {
            int err = WSAGetLastError();
            if (err == WSAETIMEDOUT) continue;
            return false;
        }
    }
    return true;
}

inline bool sendAll(SOCKET s, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, reinterpret_cast<const char*>(buf + sent), static_cast<int>(len - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

inline bool sendPacket(SOCKET s, uint8_t type, const void* payload, uint32_t len, uint64_t tsUs = 0) {
    if (tsUs == 0) tsUs = nowMonotonicUs();
    if (len <= 1024) {
        uint8_t stackBuf[HEADER_SIZE + 1024];
        encodeHeader(stackBuf, type, len, tsUs);
        if (len > 0 && payload) memcpy(stackBuf + HEADER_SIZE, payload, len);
        return sendAll(s, stackBuf, HEADER_SIZE + len);
    }
    std::vector<uint8_t> buf(HEADER_SIZE + len);
    encodeHeader(buf.data(), type, len, tsUs);
    if (len > 0 && payload) memcpy(buf.data() + HEADER_SIZE, payload, len);
    return sendAll(s, buf.data(), buf.size());
}

inline bool sendJsonPacket(SOCKET s, uint8_t type, const std::string& json) {
    return sendPacket(s, type, json.data(), static_cast<uint32_t>(json.size()));
}

inline SOCKET connectTcpLowLatency(const std::string& host, int port, int timeoutMs, const std::atomic<bool>& stopFlag, std::string& outErr) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char portStr[16];
    snprintf(portStr, sizeof(portStr), "%d", port);

    addrinfo* res = nullptr;
    int ga = getaddrinfo(host.c_str(), portStr, &hints, &res);
    if (ga != 0 || !res) {
        outErr = "Failed to resolve host: " + host;
        return INVALID_SOCKET;
    }

    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        if (stopFlag.load()) break;
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock == INVALID_SOCKET) continue;

        u_long nonBlocking = 1;
        ioctlsocket(sock, FIONBIO, &nonBlocking);

        int cr = connect(sock, p->ai_addr, static_cast<int>(p->ai_addrlen));
        if (cr == 0) {
            break;
        }
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            closesocket(sock);
            sock = INVALID_SOCKET;
            continue;
        }

        int waited = 0;
        bool connected = false;
        while (waited < timeoutMs && !stopFlag.load()) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(sock, &wfds);
            FD_SET(sock, &efds);
            timeval tv{0, 100000}; // 100ms slice for responsive cancel
            int sr = select(0, nullptr, &wfds, &efds, &tv);
            if (sr > 0) {
                int soErr = 0;
                int soLen = sizeof(soErr);
                getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen);
                if (soErr == 0 && FD_ISSET(sock, &wfds)) {
                    connected = true;
                }
                break;
            }
            waited += 100;
        }
        if (connected) break;
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
    freeaddrinfo(res);

    if (sock == INVALID_SOCKET) {
        outErr = "Could not connect to " + host + ":" + portStr;
        return INVALID_SOCKET;
    }

    // Back to blocking mode with short recv timeout so stopFlag is checked promptly
    u_long nonBlocking = 0;
    ioctlsocket(sock, FIONBIO, &nonBlocking);

    int nodelay = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    int rcvBuf = 4 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBuf), sizeof(rcvBuf));

    int sndBuf = 256 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndBuf), sizeof(sndBuf));

    DWORD rcvTimeout = 200;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeout), sizeof(rcvTimeout));

    DWORD sndTimeout = 2000;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sndTimeout), sizeof(sndTimeout));

    return sock;
}

// --- Minimal JSON helpers (no external JSON dependency) ---

inline void skipWs(const std::string& s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

inline bool jsonFindValue(const std::string& json, const char* key, size_t& outPos) {
    std::string pattern = std::string("\"") + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pattern, pos)) != std::string::npos) {
        size_t i = pos + pattern.size();
        skipWs(json, i);
        if (i < json.size() && json[i] == ':') {
            ++i;
            skipWs(json, i);
            outPos = i;
            return true;
        }
        pos += pattern.size();
    }
    return false;
}

inline bool jsonGetString(const std::string& json, const char* key, std::string& out) {
    size_t i = 0;
    if (!jsonFindValue(json, key, i) || i >= json.size() || json[i] != '"') return false;
    ++i;
    std::string res;
    while (i < json.size()) {
        char c = json[i++];
        if (c == '\\' && i < json.size()) {
            char e = json[i++];
            if (e == '"') res.push_back('"');
            else if (e == '\\') res.push_back('\\');
            else if (e == '/') res.push_back('/');
            else if (e == 'n') res.push_back('\n');
            else if (e == 'r') res.push_back('\r');
            else if (e == 't') res.push_back('\t');
            else res.push_back(e);
        } else if (c == '"') {
            out = std::move(res);
            return true;
        } else {
            res.push_back(c);
        }
    }
    return false;
}

inline bool jsonGetInt(const std::string& json, const char* key, int& out) {
    size_t i = 0;
    if (!jsonFindValue(json, key, i) || i >= json.size()) return false;
    char* endp = nullptr;
    long v = strtol(json.c_str() + i, &endp, 10);
    if (endp == json.c_str() + i) return false;
    out = static_cast<int>(v);
    return true;
}

inline bool jsonGetBool(const std::string& json, const char* key, bool& out) {
    size_t i = 0;
    if (!jsonFindValue(json, key, i)) return false;
    if (json.compare(i, 4, "true") == 0) { out = true; return true; }
    if (json.compare(i, 5, "false") == 0) { out = false; return true; }
    return false;
}

inline StreamConfig parseStreamConfig(const std::string& json, const StreamConfig& prev = StreamConfig{}) {
    StreamConfig cfg = prev;
    jsonGetString(json, "codec", cfg.codec);
    for (char& c : cfg.codec) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    jsonGetInt(json, "width", cfg.width);
    jsonGetInt(json, "height", cfg.height);
    jsonGetInt(json, "logicalWidth", cfg.logicalWidth);
    jsonGetInt(json, "logicalHeight", cfg.logicalHeight);
    jsonGetInt(json, "fps", cfg.fps);
    jsonGetInt(json, "bitrateMbps", cfg.bitrateMbps);
    jsonGetBool(json, "localCursor", cfg.localCursor);
    jsonGetBool(json, "clipboardSync", cfg.clipboardSync);
    jsonGetBool(json, "audio", cfg.audio);
    jsonGetInt(json, "audioSampleRate", cfg.audioSampleRate);
    jsonGetInt(json, "audioChannels", cfg.audioChannels);
    jsonGetString(json, "audioFormat", cfg.audioFormat);
    return cfg;
}

inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

inline bool parseHostPort(const std::string& input, std::string& host, int& port) {
    std::string s = input;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    if (s.empty()) return false;

    size_t colon = s.rfind(':');
    if (colon != std::string::npos && s.find(']') == std::string::npos) {
        host = s.substr(0, colon);
        int p = atoi(s.c_str() + colon + 1);
        port = (p > 0 && p <= 65535) ? p : 8081;
    } else if (s.front() == '[') {
        size_t rb = s.find(']');
        if (rb == std::string::npos) return false;
        host = s.substr(1, rb - 1);
        if (rb + 1 < s.size() && s[rb + 1] == ':') {
            int p = atoi(s.c_str() + rb + 2);
            port = (p > 0 && p <= 65535) ? p : 8081;
        } else {
            port = 8081;
        }
    } else {
        host = s;
        port = 8081;
    }
    return !host.empty();
}

} // namespace proto

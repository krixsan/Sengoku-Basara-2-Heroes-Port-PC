#pragma once

#include <cstdint>

namespace basara::discord_rpc
{
    void tick(const char *details, const char *state, bool enabled, bool hasStartTime);
    void shutdown();
} // namespace basara::discord_rpc

#ifdef BASARA_DISCORD_RPC_IMPL

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#ifdef _WIN32
namespace basara::discord_rpc::detail
{
    inline std::mutex &rpcMutex()
    {
        static std::mutex m;
        return m;
    }

    struct State
    {
        HANDLE pipe = INVALID_HANDLE_VALUE;
        bool handshakeSent = false;
        int64_t sessionStartEpoch = 0;
        std::string lastPayloadKey;
        std::chrono::steady_clock::time_point lastUpdate{};
        std::chrono::steady_clock::time_point nextRetry{};
        uint64_t nonce = 1u;
    };

    inline State &rpcState()
    {
        static State s;
        return s;
    }

    inline std::string jsonEscape(const char *src)
    {
        std::string out;
        if (!src) return out;
        for (const char *p = src; *p; ++p)
        {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(*p); }
            else if (c >= 0x20u) { out.push_back(*p); }
        }
        return out;
    }

    inline void closePipeLocked(State &st)
    {
        if (st.pipe != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(st.pipe);
            st.pipe = INVALID_HANDLE_VALUE;
        }
        st.handshakeSent = false;
        st.lastPayloadKey.clear();
    }

    inline bool writeFrameLocked(HANDLE pipe, uint32_t opcode, const std::string &json)
    {
        if (pipe == INVALID_HANDLE_VALUE)
            return false;
        const uint32_t hdr[2] = {opcode, static_cast<uint32_t>(json.size())};
        std::string pkt;
        pkt.resize(8u + json.size());
        std::memcpy(pkt.data(), hdr, 8u);
        if (!json.empty())
            std::memcpy(pkt.data() + 8u, json.data(), json.size());
        DWORD written = 0u;
        const BOOL ok = ::WriteFile(pipe, pkt.data(), static_cast<DWORD>(pkt.size()), &written, nullptr);
        if (!ok || written != pkt.size())
            return false;
        // Drain any pending response non-blockingly so pipe buffer never fills up
        DWORD avail = 0u;
        if (::PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0u)
        {
            char sink[512];
            while (avail > 0u)
            {
                DWORD got = 0u;
                const DWORD toRead = avail > sizeof(sink) ? static_cast<DWORD>(sizeof(sink)) : avail;
                if (!::ReadFile(pipe, sink, toRead, &got, nullptr) || got == 0u)
                    break;
                avail = (avail > got) ? (avail - got) : 0u;
            }
        }
        return true;
    }

    inline const char *appIdStr()
    {
        if (const char *envId = std::getenv("BASARA_DISCORD_APP_ID"); envId && *envId)
            return envId;
        return "1314589204918272000";
    }
} // namespace basara::discord_rpc::detail

void basara::discord_rpc::tick(const char *details, const char *state, bool enabled, bool hasStartTime)
{
    std::lock_guard<std::mutex> lock(detail::rpcMutex());
    auto &st = detail::rpcState();
    if (!enabled)
    {
        if (st.pipe != INVALID_HANDLE_VALUE)
            detail::closePipeLocked(st);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (st.pipe == INVALID_HANDLE_VALUE)
    {
        if (now < st.nextRetry)
            return;
        st.nextRetry = now + std::chrono::seconds(8);

        wchar_t pipeName[64]{};
        for (int idx = 0; idx < 10; ++idx)
        {
            std::swprintf(pipeName, 64, L"\\\\.\\pipe\\discord-ipc-%d", idx);
            HANDLE h = ::CreateFileW(pipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE)
            {
                st.pipe = h;
                break;
            }
        }
        if (st.pipe == INVALID_HANDLE_VALUE)
            return;

        const std::string hs = std::string("{\"v\":1,\"client_id\":\"") + detail::jsonEscape(detail::appIdStr()) + "\"}";
        if (!detail::writeFrameLocked(st.pipe, 0u, hs))
        {
            detail::closePipeLocked(st);
            return;
        }
        st.handshakeSent = true;
        if (st.sessionStartEpoch == 0)
            st.sessionStartEpoch = std::chrono::duration_cast<std::chrono::seconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count();
    }

    if (!st.handshakeSent)
        return;

    const std::string key = std::string(details ? details : "") + "|" + std::string(state ? state : "");
    if (key == st.lastPayloadKey && (now - st.lastUpdate) < std::chrono::seconds(15))
        return;
    if ((now - st.lastUpdate) < std::chrono::seconds(5) && !st.lastPayloadKey.empty())
        return;

    const uint64_t pid = static_cast<uint64_t>(::GetCurrentProcessId());
    const uint64_t nonce = st.nonce++;
    char buf[768];
    if (hasStartTime && st.sessionStartEpoch > 0)
    {
        std::snprintf(
            buf,
            sizeof(buf),
            "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%llu,\"activity\":{"
            "\"details\":\"%s\",\"state\":\"%s\","
            "\"timestamps\":{\"start\":%lld},"
            "\"assets\":{\"large_image\":\"basara2\",\"large_text\":\"Sengoku Basara 2: Heroes\"}"
            "}},\"nonce\":\"b2_%llu\"}",
            static_cast<unsigned long long>(pid),
            detail::jsonEscape(details).c_str(),
            detail::jsonEscape(state).c_str(),
            static_cast<long long>(st.sessionStartEpoch),
            static_cast<unsigned long long>(nonce));
    }
    else
    {
        std::snprintf(
            buf,
            sizeof(buf),
            "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%llu,\"activity\":{"
            "\"details\":\"%s\",\"state\":\"%s\""
            "}},\"nonce\":\"b2_%llu\"}",
            static_cast<unsigned long long>(pid),
            detail::jsonEscape(details).c_str(),
            detail::jsonEscape(state).c_str(),
            static_cast<unsigned long long>(nonce));
    }

    if (!detail::writeFrameLocked(st.pipe, 1u, buf))
    {
        detail::closePipeLocked(st);
        return;
    }
    st.lastPayloadKey = key;
    st.lastUpdate = now;
}

void basara::discord_rpc::shutdown()
{
    std::lock_guard<std::mutex> lock(detail::rpcMutex());
    detail::closePipeLocked(detail::rpcState());
}
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace basara::discord_rpc::detail
{
    inline std::mutex &rpcMutex()
    {
        static std::mutex m;
        return m;
    }

    struct State
    {
        int sock = -1;
        bool handshakeSent = false;
        int64_t sessionStartEpoch = 0;
        std::string lastPayloadKey;
        std::chrono::steady_clock::time_point lastUpdate{};
        std::chrono::steady_clock::time_point nextRetry{};
        uint64_t nonce = 1u;
    };

    inline State &rpcState()
    {
        static State s;
        return s;
    }

    inline std::string jsonEscape(const char *src)
    {
        std::string out;
        if (!src) return out;
        for (const char *p = src; *p; ++p)
        {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(*p); }
            else if (c >= 0x20u) { out.push_back(*p); }
        }
        return out;
    }

    inline void closePipeLocked(State &st)
    {
        if (st.sock >= 0)
        {
            ::close(st.sock);
            st.sock = -1;
        }
        st.handshakeSent = false;
        st.lastPayloadKey.clear();
    }

    inline bool writeFrameLocked(int sock, uint32_t opcode, const std::string &json)
    {
        if (sock < 0)
            return false;
        const uint32_t hdr[2] = {opcode, static_cast<uint32_t>(json.size())};
        std::string pkt;
        pkt.resize(8u + json.size());
        std::memcpy(pkt.data(), hdr, 8u);
        if (!json.empty())
            std::memcpy(pkt.data() + 8u, json.data(), json.size());
        const ssize_t sent = ::send(sock, pkt.data(), pkt.size(), MSG_NOSIGNAL);
        if (sent != static_cast<ssize_t>(pkt.size()))
            return false;
        char sink[512];
        while (::recv(sock, sink, sizeof(sink), MSG_DONTWAIT) > 0) {}
        return true;
    }

    inline const char *appIdStr()
    {
        if (const char *envId = std::getenv("BASARA_DISCORD_APP_ID"); envId && *envId)
            return envId;
        return "1314589204918272000";
    }

    inline int connectDiscordUnixSocket()
    {
        std::vector<std::string> bases;
        if (const char *xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg)
        {
            bases.emplace_back(xdg);
            bases.emplace_back(std::string(xdg) + "/app/com.discordapp.Discord");
        }
        bases.emplace_back("/tmp");

        for (const std::string &base : bases)
        {
            for (int idx = 0; idx < 10; ++idx)
            {
                const std::string path = base + "/discord-ipc-" + std::to_string(idx);
                if (path.size() >= sizeof(sockaddr_un::sun_path))
                    continue;
                int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
                if (fd < 0)
                    continue;
                sockaddr_un addr{};
                addr.sun_family = AF_UNIX;
                std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
                if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0)
                {
                    int flags = ::fcntl(fd, F_GETFL, 0);
                    if (flags >= 0)
                        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
                    return fd;
                }
                ::close(fd);
            }
        }
        return -1;
    }
} // namespace basara::discord_rpc::detail

void basara::discord_rpc::tick(const char *details, const char *state, bool enabled, bool hasStartTime)
{
    std::lock_guard<std::mutex> lock(detail::rpcMutex());
    auto &st = detail::rpcState();
    if (!enabled)
    {
        if (st.sock >= 0)
            detail::closePipeLocked(st);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (st.sock < 0)
    {
        if (now < st.nextRetry)
            return;
        st.nextRetry = now + std::chrono::seconds(8);
        st.sock = detail::connectDiscordUnixSocket();
        if (st.sock < 0)
            return;

        const std::string hs = std::string("{\"v\":1,\"client_id\":\"") + detail::jsonEscape(detail::appIdStr()) + "\"}";
        if (!detail::writeFrameLocked(st.sock, 0u, hs))
        {
            detail::closePipeLocked(st);
            return;
        }
        st.handshakeSent = true;
        if (st.sessionStartEpoch == 0)
            st.sessionStartEpoch = std::chrono::duration_cast<std::chrono::seconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count();
    }

    if (!st.handshakeSent)
        return;

    const std::string key = std::string(details ? details : "") + "|" + std::string(state ? state : "");
    if (key == st.lastPayloadKey && (now - st.lastUpdate) < std::chrono::seconds(15))
        return;
    if ((now - st.lastUpdate) < std::chrono::seconds(5) && !st.lastPayloadKey.empty())
        return;

    const uint64_t pid = static_cast<uint64_t>(::getpid());
    const uint64_t nonce = st.nonce++;
    char buf[768];
    if (hasStartTime && st.sessionStartEpoch > 0)
    {
        std::snprintf(
            buf,
            sizeof(buf),
            "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%llu,\"activity\":{"
            "\"details\":\"%s\",\"state\":\"%s\","
            "\"timestamps\":{\"start\":%lld},"
            "\"assets\":{\"large_image\":\"basara2\",\"large_text\":\"Sengoku Basara 2: Heroes\"}"
            "}},\"nonce\":\"b2_%llu\"}",
            static_cast<unsigned long long>(pid),
            detail::jsonEscape(details).c_str(),
            detail::jsonEscape(state).c_str(),
            static_cast<long long>(st.sessionStartEpoch),
            static_cast<unsigned long long>(nonce));
    }
    else
    {
        std::snprintf(
            buf,
            sizeof(buf),
            "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%llu,\"activity\":{"
            "\"details\":\"%s\",\"state\":\"%s\""
            "}},\"nonce\":\"b2_%llu\"}",
            static_cast<unsigned long long>(pid),
            detail::jsonEscape(details).c_str(),
            detail::jsonEscape(state).c_str(),
            static_cast<unsigned long long>(nonce));
    }

    if (!detail::writeFrameLocked(st.sock, 1u, buf))
    {
        detail::closePipeLocked(st);
        return;
    }
    st.lastPayloadKey = key;
    st.lastUpdate = now;
}

void basara::discord_rpc::shutdown()
{
    std::lock_guard<std::mutex> lock(detail::rpcMutex());
    detail::closePipeLocked(detail::rpcState());
}
#endif
#endif // BASARA_DISCORD_RPC_IMPL

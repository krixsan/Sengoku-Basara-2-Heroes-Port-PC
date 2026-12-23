#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#ifndef PINE_DEFAULT_SLOT
#define PINE_DEFAULT_SLOT 28011
#endif

namespace ps2x::pine
{
    enum class EmuStatus : uint32_t
    {
        Running = 0u,
        Paused = 1u,
        Shutdown = 2u
    };

    struct PineStatus
    {
        bool enabled = false;
        bool listening = false;
        int slot = PINE_DEFAULT_SLOT;
        uint32_t activeClients = 0u;
        uint64_t totalConnections = 0u;
        uint64_t requestsHandled = 0u;
        std::string lastError;
    };

    void setGameIdentity(const std::string &title,
                         const std::string &serialId,
                         const std::string &uuidHex,
                         const std::string &gameVersion);
    void setRuntimeStatus(EmuStatus status);
    void syncRuntimeState(bool enableServer,
                          int slot,
                          uint8_t *rdram,
                          uint8_t *scratchpad,
                          EmuStatus status);
    void shutdown();
    PineStatus getStatus();
} // namespace ps2x::pine

#ifdef PS2_PINE_SERVER_IMPL

#include "runtime/ps2_memory.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#define NOGDI
#endif
#ifndef NOUSER
#define NOUSER
#endif
#include <WinSock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace ps2x::pine
{
    namespace
    {
        constexpr size_t kMaxIpcSize = 650000u;
        constexpr size_t kMaxIpcReturnSize = 450000u;
        constexpr const char *kPineVersionString = "Basara2-NativePort (PCSX2-PINE 1.0)";

        enum IPCCommand : uint8_t
        {
            MsgRead8 = 0,
            MsgRead16 = 1,
            MsgRead32 = 2,
            MsgRead64 = 3,
            MsgWrite8 = 4,
            MsgWrite16 = 5,
            MsgWrite32 = 6,
            MsgWrite64 = 7,
            MsgVersion = 8,
            MsgSaveState = 9,
            MsgLoadState = 0xA,
            MsgTitle = 0xB,
            MsgID = 0xC,
            MsgUUID = 0xD,
            MsgGameVersion = 0xE,
            MsgStatus = 0xF,
            MsgUnimplemented = 0xFF
        };

        enum IPCResult : uint8_t
        {
            IPC_OK = 0,
            IPC_FAIL = 0xFF
        };

#if defined(_WIN32)
        using SocketHandle = SOCKET;
        constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;

        inline void closeSocketHandle(SocketHandle &s)
        {
            if (s != INVALID_SOCKET)
            {
                closesocket(s);
                s = INVALID_SOCKET;
            }
        }

        inline bool ensureWinsockInitialized()
        {
            static std::atomic<bool> s_wsaReady{false};
            static std::mutex s_wsaMutex;
            if (s_wsaReady.load(std::memory_order_acquire))
            {
                return true;
            }
            std::lock_guard<std::mutex> lock(s_wsaMutex);
            if (s_wsaReady.load(std::memory_order_relaxed))
            {
                return true;
            }
            WSADATA wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            {
                return false;
            }
            s_wsaReady.store(true, std::memory_order_release);
            std::atexit([]() { WSACleanup(); });
            return true;
        }
#else
        using SocketHandle = int;
        constexpr SocketHandle kInvalidSocket = -1;

        inline void closeSocketHandle(SocketHandle &s)
        {
            if (s >= 0)
            {
                close(s);
                s = -1;
            }
        }
#endif

        struct ServerState
        {
            std::mutex lifecycleMutex;
            std::mutex identityMutex;
            std::thread worker;
            std::atomic<bool> stopFlag{true};
            std::atomic<bool> listening{false};
            std::atomic<int> slot{PINE_DEFAULT_SLOT};
            std::atomic<uint8_t *> rdram{nullptr};
            std::atomic<uint8_t *> scratchpad{nullptr};
            std::atomic<uint32_t> emuStatus{static_cast<uint32_t>(EmuStatus::Shutdown)};
            std::atomic<uint32_t> activeClients{0u};
            std::atomic<uint64_t> totalConnections{0u};
            std::atomic<uint64_t> requestsHandled{0u};

            SocketHandle listenSock = kInvalidSocket;
            std::string title = "Sengoku Basara 2: Heroes";
            std::string serialId = "SLPM-66848";
            std::string uuidHex = "00000000";
            std::string gameVersion = "1.02";
            std::string lastError;
        };

        ServerState &state()
        {
            static ServerState instance;
            return instance;
        }

        inline void setLastError(const std::string &err)
        {
            auto &st = state();
            std::lock_guard<std::mutex> lock(st.identityMutex);
            st.lastError = err;
        }

        inline bool safetyChecks(uint32_t commandLen,
                                 uint32_t commandSize,
                                 uint32_t replyLen,
                                 uint32_t replySize,
                                 uint32_t bufSize)
        {
            if (static_cast<uint64_t>(commandLen) + static_cast<uint64_t>(commandSize) > static_cast<uint64_t>(bufSize))
            {
                return false;
            }
            if (static_cast<uint64_t>(replyLen) + static_cast<uint64_t>(replySize) >= static_cast<uint64_t>(kMaxIpcReturnSize))
            {
                return false;
            }
            return true;
        }

        template <typename T>
        inline void writeVal(std::vector<uint8_t> &buf, size_t offset, T val)
        {
            std::memcpy(buf.data() + offset, &val, sizeof(T));
        }

        template <typename T>
        inline T readVal(const uint8_t *buf, size_t offset)
        {
            T val{};
            std::memcpy(&val, buf + offset, sizeof(T));
            return val;
        }

        inline uint8_t *resolveGuestWritablePtr(uint32_t addr, size_t sizeBytes)
        {
            auto &st = state();
            if (ps2IsScratchpadAddress(addr))
            {
                uint8_t *sp = st.scratchpad.load(std::memory_order_acquire);
                if (!sp)
                    return nullptr;
                const uint32_t off = ps2ScratchpadOffset(addr);
                if (static_cast<uint64_t>(off) + sizeBytes > PS2_SCRATCHPAD_SIZE)
                    return nullptr;
                return sp + off;
            }

            uint32_t phys = 0u;
            if (addr < 0x20000000u)
            {
                phys = addr;
            }
            else if ((addr >= 0x20000000u && addr < 0x40000000u) ||
                     (addr >= 0x80000000u && addr < 0xC0000000u))
            {
                phys = addr & 0x1FFFFFFFu;
            }
            else
            {
                return nullptr;
            }

            uint8_t *ram = st.rdram.load(std::memory_order_acquire);
            if (!ram || static_cast<uint64_t>(phys) + sizeBytes > PS2_RAM_SIZE)
            {
                return nullptr;
            }
            return ram + phys;
        }

        inline uint32_t failReply(std::vector<uint8_t> &retBuf)
        {
            writeVal<uint32_t>(retBuf, 0u, 5u);
            retBuf[4] = IPC_FAIL;
            return 5u;
        }

        inline uint32_t parseCommandPacket(const uint8_t *buf,
                                           uint32_t bufSize,
                                           std::vector<uint8_t> &retBuf)
        {
            uint32_t retCnt = 5u;
            uint32_t bufCnt = 0u;

            while (bufCnt < bufSize)
            {
                if (!safetyChecks(bufCnt, 1u, retCnt, 0u, bufSize))
                    return failReply(retBuf);

                const IPCCommand cmd = static_cast<IPCCommand>(buf[bufCnt++]);
                switch (cmd)
                {
                case MsgRead8:
                case MsgRead16:
                case MsgRead32:
                case MsgRead64:
                {
                    const uint32_t width = 1u << static_cast<uint32_t>(cmd);
                    if (!safetyChecks(bufCnt, 4u, retCnt, width, bufSize))
                        return failReply(retBuf);
                    const uint32_t guestAddr = readVal<uint32_t>(buf, bufCnt);
                    const uint8_t *src = resolveGuestWritablePtr(guestAddr, width);
                    if (!src)
                        return failReply(retBuf);
                    std::memcpy(retBuf.data() + retCnt, src, width);
                    retCnt += width;
                    bufCnt += 4u;
                    break;
                }
                case MsgWrite8:
                case MsgWrite16:
                case MsgWrite32:
                case MsgWrite64:
                {
                    const uint32_t width = 1u << static_cast<uint32_t>(cmd - MsgWrite8);
                    if (!safetyChecks(bufCnt, 4u + width, retCnt, 0u, bufSize))
                        return failReply(retBuf);
                    const uint32_t guestAddr = readVal<uint32_t>(buf, bufCnt);
                    uint8_t *dst = resolveGuestWritablePtr(guestAddr, width);
                    if (!dst)
                        return failReply(retBuf);
                    std::memcpy(dst, buf + bufCnt + 4u, width);
                    bufCnt += 4u + width;
                    break;
                }
                case MsgVersion:
                {
                    const uint32_t len = static_cast<uint32_t>(std::strlen(kPineVersionString) + 1u);
                    if (!safetyChecks(bufCnt, 0u, retCnt, 4u + len, bufSize))
                        return failReply(retBuf);
                    writeVal<uint32_t>(retBuf, retCnt, len);
                    retCnt += 4u;
                    std::memcpy(retBuf.data() + retCnt, kPineVersionString, len);
                    retCnt += len;
                    break;
                }
                case MsgSaveState:
                case MsgLoadState:
                {
                    // Savestates are not supported in native recomp runtime; consume slot byte and fail cleanly.
                    if (!safetyChecks(bufCnt, 1u, retCnt, 0u, bufSize))
                        return failReply(retBuf);
                    return failReply(retBuf);
                }
                case MsgTitle:
                case MsgID:
                case MsgUUID:
                case MsgGameVersion:
                {
                    std::string val;
                    {
                        auto &st = state();
                        std::lock_guard<std::mutex> lock(st.identityMutex);
                        if (cmd == MsgTitle)
                            val = st.title;
                        else if (cmd == MsgID)
                            val = st.serialId;
                        else if (cmd == MsgUUID)
                            val = st.uuidHex;
                        else
                            val = st.gameVersion;
                    }
                    const uint32_t len = static_cast<uint32_t>(val.size() + 1u);
                    if (!safetyChecks(bufCnt, 0u, retCnt, 4u + len, bufSize))
                        return failReply(retBuf);
                    writeVal<uint32_t>(retBuf, retCnt, len);
                    retCnt += 4u;
                    std::memcpy(retBuf.data() + retCnt, val.c_str(), len);
                    retCnt += len;
                    break;
                }
                case MsgStatus:
                {
                    if (!safetyChecks(bufCnt, 0u, retCnt, 4u, bufSize))
                        return failReply(retBuf);
                    const uint32_t emuSt = state().emuStatus.load(std::memory_order_acquire);
                    writeVal<uint32_t>(retBuf, retCnt, emuSt);
                    retCnt += 4u;
                    break;
                }
                default:
                    return failReply(retBuf);
                }
            }

            writeVal<uint32_t>(retBuf, 0u, retCnt);
            retBuf[4] = IPC_OK;
            return retCnt;
        }

        inline int waitReadable(SocketHandle sock, int timeoutMs)
        {
            fd_set readSet{};
            FD_ZERO(&readSet);
            FD_SET(sock, &readSet);
            timeval tv{};
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;
#if defined(_WIN32)
            return select(0, &readSet, nullptr, nullptr, &tv);
#else
            return select(sock + 1, &readSet, nullptr, nullptr, &tv);
#endif
        }

        inline bool sendAll(SocketHandle sock, const uint8_t *data, size_t len)
        {
            size_t sent = 0u;
            while (sent < len)
            {
#if defined(_WIN32)
                const int rc = send(sock,
                                    reinterpret_cast<const char *>(data + sent),
                                    static_cast<int>(len - sent),
                                    0);
#else
                const ssize_t rc = send(sock, data + sent, len - sent, MSG_NOSIGNAL);
#endif
                if (rc <= 0)
                    return false;
                sent += static_cast<size_t>(rc);
            }
            return true;
        }

        inline void handleClient(SocketHandle clientSock,
                                 std::vector<uint8_t> &ipcBuf,
                                 std::vector<uint8_t> &retBuf)
        {
            auto &st = state();
            while (!st.stopFlag.load(std::memory_order_acquire))
            {
                uint32_t received = 0u;
                uint32_t targetLen = 4u;

                while (received < targetLen)
                {
                    if (st.stopFlag.load(std::memory_order_acquire))
                        return;

                    const int sel = waitReadable(clientSock, 40);
                    if (sel < 0)
                        return;
                    if (sel == 0)
                        continue;

                    const uint32_t toRead = (targetLen > received) ? (targetLen - received) : 0u;
                    if (toRead == 0u || received >= kMaxIpcSize)
                        return;

#if defined(_WIN32)
                    const int chunk = recv(clientSock,
                                           reinterpret_cast<char *>(ipcBuf.data() + received),
                                           static_cast<int>(std::min<size_t>(kMaxIpcSize - received, toRead)),
                                           0);
#else
                    const ssize_t chunk = recv(clientSock,
                                               ipcBuf.data() + received,
                                               std::min<size_t>(kMaxIpcSize - received, toRead),
                                               0);
#endif
                    if (chunk <= 0)
                        return;

                    received += static_cast<uint32_t>(chunk);
                    if (targetLen == 4u && received >= 4u)
                    {
                        targetLen = readVal<uint32_t>(ipcBuf.data(), 0u);
                        if (targetLen < 4u || targetLen > kMaxIpcSize)
                        {
                            return;
                        }
                    }
                }

                const uint32_t replyBytes = parseCommandPacket(ipcBuf.data() + 4u, targetLen - 4u, retBuf);
                st.requestsHandled.fetch_add(1u, std::memory_order_relaxed);
                if (!sendAll(clientSock, retBuf.data(), replyBytes))
                {
                    return;
                }
            }
        }

        inline void serverWorkerMain()
        {
            auto &st = state();
            std::vector<uint8_t> ipcBuf(kMaxIpcSize, 0u);
            std::vector<uint8_t> retBuf(kMaxIpcReturnSize, 0u);

            while (!st.stopFlag.load(std::memory_order_acquire))
            {
                SocketHandle lsock = st.listenSock;
                if (lsock == kInvalidSocket)
                    break;

                const int sel = waitReadable(lsock, 50);
                if (sel <= 0)
                    continue;

                SocketHandle clientSock = accept(lsock, nullptr, nullptr);
                if (clientSock == kInvalidSocket)
                    continue;

                int nodelay = 1;
                setsockopt(clientSock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&nodelay), sizeof(nodelay));

                st.activeClients.fetch_add(1u, std::memory_order_relaxed);
                st.totalConnections.fetch_add(1u, std::memory_order_relaxed);
                handleClient(clientSock, ipcBuf, retBuf);
                closeSocketHandle(clientSock);
                st.activeClients.fetch_sub(1u, std::memory_order_relaxed);
            }

            st.listening.store(false, std::memory_order_release);
        }

        inline bool startServerLocked(int slot)
        {
            auto &st = state();
            if (slot < 1024 || slot > 65535)
                slot = PINE_DEFAULT_SLOT;

#if defined(_WIN32)
            if (!ensureWinsockInitialized())
            {
                setLastError("WSAStartup failed");
                return false;
            }
#endif

            SocketHandle sock = socket(AF_INET, SOCK_STREAM, 0);
            if (sock == kInvalidSocket)
            {
                setLastError("socket() failed");
                return false;
            }

            int reuse = 1;
            setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));

            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(static_cast<uint16_t>(slot));

            if (bind(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0)
            {
                setLastError("bind(127.0.0.1:" + std::to_string(slot) + ") failed");
                closeSocketHandle(sock);
                return false;
            }

            if (listen(sock, 64) != 0)
            {
                setLastError("listen() failed");
                closeSocketHandle(sock);
                return false;
            }

            st.listenSock = sock;
            st.slot.store(slot, std::memory_order_release);
            st.stopFlag.store(false, std::memory_order_release);
            st.listening.store(true, std::memory_order_release);
            setLastError("");
            st.worker = std::thread(&serverWorkerMain);
            std::fprintf(stderr, "[pine] IPC server listening on 127.0.0.1:%d\n", slot);
            return true;
        }

        inline void stopServerLocked()
        {
            auto &st = state();
            st.stopFlag.store(true, std::memory_order_release);
            if (st.listenSock != kInvalidSocket)
            {
#if defined(_WIN32)
                ::shutdown(st.listenSock, SD_BOTH);
#else
                ::shutdown(st.listenSock, SHUT_RDWR);
#endif
                closeSocketHandle(st.listenSock);
            }
            if (st.worker.joinable())
            {
                st.worker.join();
            }
            st.listening.store(false, std::memory_order_release);
        }
    } // namespace

    void setGameIdentity(const std::string &title,
                         const std::string &serialId,
                         const std::string &uuidHex,
                         const std::string &gameVersion)
    {
        auto &st = state();
        std::lock_guard<std::mutex> lock(st.identityMutex);
        if (!title.empty())
            st.title = title;
        if (!serialId.empty())
            st.serialId = serialId;
        if (!uuidHex.empty())
            st.uuidHex = uuidHex;
        if (!gameVersion.empty())
            st.gameVersion = gameVersion;
    }

    void setRuntimeStatus(EmuStatus status)
    {
        state().emuStatus.store(static_cast<uint32_t>(status), std::memory_order_release);
    }

    void syncRuntimeState(bool enableServer,
                          int slot,
                          uint8_t *rdram,
                          uint8_t *scratchpad,
                          EmuStatus status)
    {
        auto &st = state();
        st.rdram.store(rdram, std::memory_order_release);
        st.scratchpad.store(scratchpad, std::memory_order_release);
        st.emuStatus.store(static_cast<uint32_t>(status), std::memory_order_release);

        if (slot < 1024 || slot > 65535)
            slot = PINE_DEFAULT_SLOT;

        const bool currentlyRunning = !st.stopFlag.load(std::memory_order_acquire);
        const int currentSlot = st.slot.load(std::memory_order_acquire);

        if (enableServer == currentlyRunning && (!enableServer || currentSlot == slot))
        {
            return;
        }

        std::lock_guard<std::mutex> lock(st.lifecycleMutex);
        const bool lockedRunning = !st.stopFlag.load(std::memory_order_acquire);
        const int lockedSlot = st.slot.load(std::memory_order_acquire);
        if (!enableServer)
        {
            if (lockedRunning)
            {
                stopServerLocked();
                std::fprintf(stderr, "[pine] IPC server stopped\n");
            }
            return;
        }

        if (lockedRunning && lockedSlot != slot)
        {
            stopServerLocked();
        }
        if (st.stopFlag.load(std::memory_order_acquire))
        {
            startServerLocked(slot);
        }
    }

    void shutdown()
    {
        auto &st = state();
        st.emuStatus.store(static_cast<uint32_t>(EmuStatus::Shutdown), std::memory_order_release);
        std::lock_guard<std::mutex> lock(st.lifecycleMutex);
        if (!st.stopFlag.load(std::memory_order_acquire) || st.worker.joinable() || st.listenSock != kInvalidSocket)
        {
            stopServerLocked();
            std::fprintf(stderr, "[pine] IPC server shutdown\n");
        }
        st.rdram.store(nullptr, std::memory_order_release);
        st.scratchpad.store(nullptr, std::memory_order_release);
    }

    PineStatus getStatus()
    {
        auto &st = state();
        PineStatus out{};
        out.enabled = !st.stopFlag.load(std::memory_order_acquire);
        out.listening = st.listening.load(std::memory_order_acquire);
        out.slot = st.slot.load(std::memory_order_acquire);
        out.activeClients = st.activeClients.load(std::memory_order_acquire);
        out.totalConnections = st.totalConnections.load(std::memory_order_acquire);
        out.requestsHandled = st.requestsHandled.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> lock(st.identityMutex);
            out.lastError = st.lastError;
        }
        return out;
    }
} // namespace ps2x::pine

#endif // PS2_PINE_SERVER_IMPL

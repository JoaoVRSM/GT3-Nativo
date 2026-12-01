#include "ps2_ilink_net.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace ps2_ilink_net
{
    namespace
    {
        constexpr uint32_t kMagicHello = 0x48335447u;  // "GT3H"
        constexpr uint32_t kMagicData = 0x44335447u;   // "GT3D"
        constexpr uint32_t kMagicStatus = 0x53335447u; // "GT3S"
        constexpr uint32_t kMagicFrame = 0x46335447u;       // "GT3F" (4-byte frameSeq + 124-byte slot frame)
        constexpr uint32_t kMagicFrameBundle = 0x42335447u; // "GT3B" (1-byte count + N * [4-byte frameSeq + 124-byte slot])
        constexpr uint32_t kMagicCtrl = 0x43335447u;        // "GT3C" (8-byte PFIM(0) control message)
        constexpr size_t kFrameWireBytes = 4u + kFrameSlotBytes;
        constexpr size_t kMaxBundleFrames = 4u;
        constexpr size_t kFrameHistoryWindow = 128u;
        constexpr uint64_t kFrameRetransmitIntervalMs = 10u;
        constexpr uint64_t kFrameStartWaitTimeoutMs = 15000u;
        constexpr uint64_t kFrameStepWaitTimeoutMs = 1200u;
        constexpr uint32_t kDefaultOnlineLockstepDelay = 4u; // 4 frames (~66ms) hides WAN RTT -> full 60 FPS!
        constexpr uint64_t kHelloIntervalMs = 300u;
        constexpr uint64_t kPeerTimeoutMs = 6000u;
        constexpr size_t kHeaderSize = 8u;
        constexpr size_t kGuidSize = 8u;
        constexpr size_t kMaxDatagramBytes = kHeaderSize + kGuidSize + kMaxPayloadBytes;
        constexpr size_t kMaxQueuedEvents = 256u;

        void recordFrameHistory(std::map<uint32_t, std::array<uint8_t, kFrameSlotBytes>> &history,
                                uint32_t frameSeq,
                                const uint8_t *frameData)
        {
            if (frameSeq == 0u || frameData == nullptr)
            {
                return;
            }
            std::array<uint8_t, kFrameSlotBytes> slot{};
            std::memcpy(slot.data(), frameData, kFrameSlotBytes);
            history[frameSeq] = slot;

            if (frameSeq > static_cast<uint32_t>(kFrameHistoryWindow))
            {
                const uint32_t minKeepSeq = frameSeq - static_cast<uint32_t>(kFrameHistoryWindow);
                for (auto it = history.begin(); it != history.end();)
                {
                    if (it->first < minKeepSeq)
                    {
                        it = history.erase(it);
                    }
                    else
                    {
                        ++it;
                    }
                }
            }
        }

#ifdef _WIN32
        using NativeSocket = SOCKET;
        constexpr NativeSocket kInvalidNativeSocket = INVALID_SOCKET;

        void ensureWinsockStarted()
        {
            static const bool started = []()
            {
                WSADATA wsa{};
                return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
            }();
            (void)started;
        }
#else
        using NativeSocket = int;
        constexpr NativeSocket kInvalidNativeSocket = -1;

        void ensureWinsockStarted() {}
#endif

        void writeU16LE(uint8_t *dst, uint16_t v)
        {
            dst[0] = static_cast<uint8_t>(v & 0xFFu);
            dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
        }

        void writeU32LE(uint8_t *dst, uint32_t v)
        {
            dst[0] = static_cast<uint8_t>(v & 0xFFu);
            dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
            dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
            dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
        }

        void writeU64LE(uint8_t *dst, uint64_t v)
        {
            writeU32LE(dst, static_cast<uint32_t>(v & 0xFFFFFFFFu));
            writeU32LE(dst + 4u, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
        }

        uint16_t readU16LE(const uint8_t *src)
        {
            return static_cast<uint16_t>(src[0]) |
                   (static_cast<uint16_t>(src[1]) << 8u);
        }

        uint32_t readU32LE(const uint8_t *src)
        {
            return static_cast<uint32_t>(src[0]) |
                   (static_cast<uint32_t>(src[1]) << 8u) |
                   (static_cast<uint32_t>(src[2]) << 16u) |
                   (static_cast<uint32_t>(src[3]) << 24u);
        }

        uint64_t readU64LE(const uint8_t *src)
        {
            return static_cast<uint64_t>(readU32LE(src)) |
                   (static_cast<uint64_t>(readU32LE(src + 4u)) << 32u);
        }

        std::string formatIpv4(uint32_t ipv4HostOrder, uint16_t port)
        {
            std::ostringstream oss;
            oss << ((ipv4HostOrder >> 24u) & 0xFFu) << '.'
                << ((ipv4HostOrder >> 16u) & 0xFFu) << '.'
                << ((ipv4HostOrder >> 8u) & 0xFFu) << '.'
                << (ipv4HostOrder & 0xFFu) << ':' << port;
            return oss.str();
        }

        uint64_t generateLocalGuid(uint16_t port)
        {
            const uint64_t ticks = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const uint64_t salt = (ticks ^ (ticks >> 17u) ^ (static_cast<uint64_t>(port) * 2654435761ull)) & 0xFFFFu;
            // Put big-endian port in bytes [0..1] so GT3's byte-by-byte GUID sort (sub_00271798)
            // deterministically ranks lower port (e.g. 13940) as Player 0 (Host).
            const uint64_t portBytes01 =
                static_cast<uint64_t>((port >> 8u) & 0xFFu) |
                (static_cast<uint64_t>(port & 0xFFu) << 8u);
            return 0x0000A00100000000ull | ((salt ? salt : 1ull) << 16u) | portBytes01;
        }
    } // namespace

    ILinkNetBridge::ILinkNetBridge() = default;

    ILinkNetBridge::~ILinkNetBridge()
    {
        shutdown();
    }

    uint64_t ILinkNetBridge::steadyNowMs()
    {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    bool ILinkNetBridge::parseHostPort(const std::string &spec, uint32_t &outIpv4HostOrder, uint16_t &outPort)
    {
        std::string trimmed = spec;
        while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t'))
            trimmed.erase(trimmed.begin());
        while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t'))
            trimmed.pop_back();
        if (trimmed.empty())
            return false;

        std::string host = trimmed;
        uint16_t port = 13940u;
        const size_t colon = trimmed.rfind(':');
        if (colon != std::string::npos)
        {
            host = trimmed.substr(0, colon);
            const std::string portStr = trimmed.substr(colon + 1);
            char *endPtr = nullptr;
            const unsigned long parsedPort = std::strtoul(portStr.c_str(), &endPtr, 10);
            if (!endPtr || *endPtr != '\0' || parsedPort == 0ul || parsedPort > 65535ul)
                return false;
            port = static_cast<uint16_t>(parsedPort);
        }

        if (host.empty() || host == "localhost")
            host = "127.0.0.1";

        in_addr addr{};
        if (inet_pton(AF_INET, host.c_str(), &addr) == 1)
        {
            outIpv4HostOrder = ntohl(addr.s_addr);
            outPort = port;
            return true;
        }

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo *res = nullptr;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res)
        {
            const auto *sin = reinterpret_cast<const sockaddr_in *>(res->ai_addr);
            outIpv4HostOrder = ntohl(sin->sin_addr.s_addr);
            outPort = port;
            freeaddrinfo(res);
            return true;
        }
        return false;
    }

    bool ILinkNetBridge::openSocketLocked(uint16_t port)
    {
        closeSocketLocked();
        ensureWinsockStarted();

        NativeSocket sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == kInvalidNativeSocket)
        {
            return false;
        }

        int reuse = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
        int bufSize = 262144;
        setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&bufSize), sizeof(bufSize));
        setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&bufSize), sizeof(bufSize));

        sockaddr_in bindAddr{};
        bindAddr.sin_family = AF_INET;
        bindAddr.sin_addr.s_addr = htonl(INADDR_ANY);
        bindAddr.sin_port = htons(port);

        if (bind(sock, reinterpret_cast<const sockaddr *>(&bindAddr), sizeof(bindAddr)) != 0)
        {
#ifdef _WIN32
            closesocket(sock);
#else
            close(sock);
#endif
            return false;
        }

        sockaddr_in actualAddr{};
#ifdef _WIN32
        int actualLen = sizeof(actualAddr);
#else
        socklen_t actualLen = sizeof(actualAddr);
#endif
        if (getsockname(sock, reinterpret_cast<sockaddr *>(&actualAddr), &actualLen) == 0)
        {
            m_boundPort = ntohs(actualAddr.sin_port);
        }
        else
        {
            m_boundPort = port;
        }

#ifdef _WIN32
        u_long nonBlocking = 1u;
        ioctlsocket(sock, FIONBIO, &nonBlocking);
#else
        const int flags = fcntl(sock, F_GETFL, 0);
        if (flags >= 0)
        {
            fcntl(sock, F_SETFL, flags | O_NONBLOCK);
        }
#endif

        m_socket = static_cast<uintptr_t>(sock);
        return true;
    }

    void ILinkNetBridge::closeSocketLocked()
    {
        const NativeSocket sock = static_cast<NativeSocket>(m_socket);
        if (sock != kInvalidNativeSocket)
        {
#ifdef _WIN32
            closesocket(sock);
#else
            close(sock);
#endif
            m_socket = static_cast<uintptr_t>(kInvalidNativeSocket);
        }
        m_boundPort = 0u;
    }

    bool ILinkNetBridge::configure(const BridgeConfig &config)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_envChecked = true;
        closeSocketLocked();
        m_nodes.clear();
        m_staticPeerEndpoints.clear();
        m_incomingEvents.clear();
        m_localStatusBlock.clear();
        m_localFrameHistory.clear();
        m_lastLocalFrameSeq = 0u;
        m_lockstepDelayFrames = std::min<uint32_t>(config.lockstepDelayFrames, 8u);
        m_enabled = false;
        m_verboseLog = config.verboseLog;

        if (!config.enabled)
        {
            return true;
        }

        if (!openSocketLocked(config.localPort))
        {
            std::cerr << "[PS2-ILINK-NET] Falha ao abrir socket UDP na porta " << config.localPort << std::endl;
            return false;
        }

        m_localGuid = config.localGuid != 0u ? config.localGuid : generateLocalGuid(m_boundPort);
        m_enabled = true;
        m_lastHelloMs = 0u;
        m_pfisOp3Stage = 0u;
        if (const char *logFileEnv = std::getenv("PS2_ILINK_LOG_FILE"))
        {
            m_logFilePath = logFileEnv;
        }

        // Default local GT3 status block (overwritten as soon as GT3 sends its own 0xAC1DCAFE block).
        m_localStatusBlock.assign(32u, 0u);
        writeU32LE(m_localStatusBlock.data(), kGt3StatusMagic);
        writeU64LE(m_localStatusBlock.data() + 8u, m_localGuid);

        PeerInfo self{};
        self.guid = m_localGuid;
        self.ipv4HostOrder = 0x7F000001u;
        self.port = m_boundPort;
        self.lastSeenMs = steadyNowMs();
        self.isLocal = true;
        self.statusBlock = m_localStatusBlock;
        self.frameSlot.assign(kFrameSlotBytes, 0u);
        m_nodes.push_back(std::move(self));

        for (const std::string &peerSpec : config.initialPeers)
        {
            uint32_t ipv4 = 0u;
            uint16_t port = 0u;
            if (parseHostPort(peerSpec, ipv4, port))
            {
                m_staticPeerEndpoints.emplace_back(ipv4, port);
            }
            else if (!peerSpec.empty())
            {
                std::cerr << "[PS2-ILINK-NET] Peer invalido ignorado: " << peerSpec << std::endl;
            }
        }

        {
            std::ostringstream oss;
            oss << "[PS2-ILINK-NET] Ponte i.Link UDP ativa na porta " << m_boundPort
                << " guid=0x" << std::hex << m_localGuid << std::dec
                << " peers_iniciais=" << m_staticPeerEndpoints.size()
                << " lockstep_delay=" << m_lockstepDelayFrames;
            logLineLocked(oss.str());
        }

        emitTopologySnapshotLocked();
        sendHelloBeaconLocked(steadyNowMs());
        return true;
    }

    void ILinkNetBridge::ensureInitializedFromEnv()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_envChecked)
            {
                return;
            }
        }

        BridgeConfig cfg{};
        const char *enableEnv = std::getenv("PS2_ILINK_NET");
        cfg.enabled = (enableEnv != nullptr && enableEnv[0] != '\0' && std::strcmp(enableEnv, "0") != 0);
        const char *logEnv = std::getenv("PS2_ILINK_LOG");
        cfg.verboseLog = (logEnv != nullptr && logEnv[0] != '\0' && std::strcmp(logEnv, "0") != 0);

        if (cfg.enabled)
        {
            if (const char *portEnv = std::getenv("PS2_ILINK_PORT"))
            {
                const unsigned long parsed = std::strtoul(portEnv, nullptr, 10);
                if (parsed > 0ul && parsed <= 65535ul)
                {
                    cfg.localPort = static_cast<uint16_t>(parsed);
                }
            }
            if (const char *peersEnv = std::getenv("PS2_ILINK_PEERS"))
            {
                std::stringstream ss(peersEnv);
                std::string item;
                while (std::getline(ss, item, ','))
                {
                    if (!item.empty())
                    {
                        cfg.initialPeers.push_back(item);
                    }
                }
            }
            if (const char *delayEnv = std::getenv("PS2_ILINK_DELAY"))
            {
                const unsigned long parsed = std::strtoul(delayEnv, nullptr, 10);
                cfg.lockstepDelayFrames = static_cast<uint32_t>(std::min<unsigned long>(parsed, 8ul));
            }
            else if (const char *srvEnv = std::getenv("GT3_ONLINE_SERVER"); srvEnv != nullptr && srvEnv[0] != '\0')
            {
                cfg.lockstepDelayFrames = kDefaultOnlineLockstepDelay;
            }
        }

        configure(cfg);
    }

    bool ILinkNetBridge::updatePeersLive(uint16_t localPort, const std::vector<std::string> &peers)
    {
        bool needReconfigure = false;
        bool verbose = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            verbose = m_verboseLog;
            if (!m_enabled || (localPort != 0u && m_boundPort != localPort))
            {
                needReconfigure = true;
            }
            else
            {
                m_staticPeerEndpoints.clear();
                for (const std::string &spec : peers)
                {
                    uint32_t ipv4 = 0u;
                    uint16_t port = 0u;
                    if (parseHostPort(spec, ipv4, port))
                    {
                        m_staticPeerEndpoints.emplace_back(ipv4, port);
                    }
                }
                sendHelloBeaconLocked(steadyNowMs());
                return true;
            }
        }
        if (needReconfigure)
        {
            BridgeConfig cfg{};
            cfg.enabled = true;
            cfg.verboseLog = verbose;
            cfg.localPort = localPort != 0u ? localPort : 13940u;
            if (const char *delayEnv = std::getenv("PS2_ILINK_DELAY"))
            {
                cfg.lockstepDelayFrames = static_cast<uint32_t>(std::min<unsigned long>(std::strtoul(delayEnv, nullptr, 10), 8ul));
            }
            else if (const char *srvEnv = std::getenv("GT3_ONLINE_SERVER"); srvEnv != nullptr && srvEnv[0] != '\0')
            {
                cfg.lockstepDelayFrames = kDefaultOnlineLockstepDelay;
            }
            cfg.initialPeers = peers;
            return configure(cfg);
        }
        return true;
    }

    void ILinkNetBridge::setOnlineCarPolicy(const std::string &equippedCarName,
                                            const std::vector<uint64_t> &allowedCarCodes,
                                            bool enforceLock)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_equippedCarName = equippedCarName;
        m_allowedCarCodes = allowedCarCodes;
        m_enforceCarLock = enforceLock;
    }

    bool ILinkNetBridge::getRecentCarLockAlert(std::string &outAlert) const
    {
        if (!m_hasCarLockAlert.load(std::memory_order_acquire))
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_carLockAlert.empty() || m_carLockAlertMs == 0u)
        {
            m_hasCarLockAlert.store(false, std::memory_order_release);
            return false;
        }
        const uint64_t nowMs = steadyNowMs();
        if (nowMs >= m_carLockAlertMs && (nowMs - m_carLockAlertMs) <= 6000u)
        {
            outAlert = m_carLockAlert;
            return true;
        }
        m_hasCarLockAlert.store(false, std::memory_order_release);
        return false;
    }

    void ILinkNetBridge::shutdown()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        closeSocketLocked();
        m_enabled = false;
        m_nodes.clear();
        m_incomingEvents.clear();
        m_localFrameHistory.clear();
        m_lastLocalFrameSeq = 0u;
    }

    bool ILinkNetBridge::isEnabled() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_enabled;
    }

    uint16_t ILinkNetBridge::boundPort() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_boundPort;
    }

    uint64_t ILinkNetBridge::localGuid() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_localGuid;
    }

    size_t ILinkNetBridge::connectedPeerCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        size_t count = 0u;
        for (const auto &node : m_nodes)
        {
            if (!node.isLocal)
            {
                ++count;
            }
        }
        return count;
    }

    void ILinkNetBridge::sendPacketToPeerLocked(uint32_t ipv4HostOrder,
                                                uint16_t port,
                                                uint32_t magic,
                                                const uint8_t *payload,
                                                size_t payloadLen)
    {
        const NativeSocket sock = static_cast<NativeSocket>(m_socket);
        if (sock == kInvalidNativeSocket || port == 0u)
        {
            return;
        }

        const size_t clampedLen = std::min<size_t>(payloadLen, kMaxPayloadBytes);
        uint8_t packet[kMaxDatagramBytes]{};
        writeU32LE(packet + 0u, magic);
        writeU16LE(packet + 4u, ++m_txSeq);
        writeU16LE(packet + 6u, static_cast<uint16_t>(kGuidSize + clampedLen));
        writeU64LE(packet + 8u, m_localGuid);
        if (clampedLen > 0u && payload != nullptr)
        {
            std::memcpy(packet + kHeaderSize + kGuidSize, payload, clampedLen);
        }

        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(ipv4HostOrder);
        dst.sin_port = htons(port);

        const int totalLen = static_cast<int>(kHeaderSize + kGuidSize + clampedLen);
        (void)sendto(sock,
                     reinterpret_cast<const char *>(packet),
                     totalLen,
                     0,
                     reinterpret_cast<const sockaddr *>(&dst),
                     sizeof(dst));
    }

    void ILinkNetBridge::sendFramePacketToPeerLocked(uint32_t ipv4HostOrder,
                                                     uint16_t port,
                                                     uint32_t frameSeq,
                                                     const uint8_t *frameData)
    {
        if (frameData == nullptr)
        {
            return;
        }
        uint8_t wire[kFrameWireBytes]{};
        writeU32LE(wire, frameSeq);
        std::memcpy(wire + 4u, frameData, kFrameSlotBytes);
        sendPacketToPeerLocked(ipv4HostOrder, port, kMagicFrame, wire, sizeof(wire));
    }

    void ILinkNetBridge::broadcastPacketLocked(uint32_t magic, const uint8_t *payload, size_t payloadLen)
    {
        std::vector<std::pair<uint32_t, uint16_t>> targets = m_staticPeerEndpoints;
        for (const auto &node : m_nodes)
        {
            if (node.isLocal)
                continue;
            const auto ep = std::make_pair(node.ipv4HostOrder, node.port);
            if (std::find(targets.begin(), targets.end(), ep) == targets.end())
            {
                targets.push_back(ep);
            }
        }
        for (const auto &[ipv4, port] : targets)
        {
            sendPacketToPeerLocked(ipv4, port, magic, payload, payloadLen);
        }
    }

    void ILinkNetBridge::broadcastFramePacketLocked(uint32_t frameSeq, const uint8_t *frameData)
    {
        if (frameData == nullptr)
        {
            return;
        }
        uint8_t wire[kFrameWireBytes]{};
        writeU32LE(wire, frameSeq);
        std::memcpy(wire + 4u, frameData, kFrameSlotBytes);
        broadcastPacketLocked(kMagicFrame, wire, sizeof(wire));
    }

    void ILinkNetBridge::sendFrameBundleToPeerLocked(uint32_t ipv4HostOrder,
                                                     uint16_t port,
                                                     uint32_t latestFrameSeq,
                                                     size_t maxCount)
    {
        if (latestFrameSeq == 0u || maxCount == 0u)
        {
            return;
        }
        const size_t clampedMax = std::min<size_t>(maxCount, kMaxBundleFrames);
        uint8_t wire[1u + kMaxBundleFrames * kFrameWireBytes]{};
        size_t count = 0u;
        const uint32_t startSeq = (latestFrameSeq > static_cast<uint32_t>(clampedMax - 1u))
                                      ? (latestFrameSeq - static_cast<uint32_t>(clampedMax - 1u))
                                      : 1u;
        for (uint32_t seq = startSeq; seq <= latestFrameSeq && count < clampedMax; ++seq)
        {
            const auto it = m_localFrameHistory.find(seq);
            if (it == m_localFrameHistory.end())
            {
                continue;
            }
            uint8_t *dst = wire + 1u + count * kFrameWireBytes;
            writeU32LE(dst, seq);
            std::memcpy(dst + 4u, it->second.data(), kFrameSlotBytes);
            ++count;
        }
        if (count == 0u)
        {
            return;
        }
        wire[0] = static_cast<uint8_t>(count);
        sendPacketToPeerLocked(ipv4HostOrder, port, kMagicFrameBundle, wire, 1u + count * kFrameWireBytes);
    }

    void ILinkNetBridge::broadcastFrameBundleLocked(uint32_t latestFrameSeq, size_t maxCount)
    {
        if (latestFrameSeq == 0u || maxCount == 0u)
        {
            return;
        }
        const size_t clampedMax = std::min<size_t>(maxCount, kMaxBundleFrames);
        uint8_t wire[1u + kMaxBundleFrames * kFrameWireBytes]{};
        size_t count = 0u;
        const uint32_t startSeq = (latestFrameSeq > static_cast<uint32_t>(clampedMax - 1u))
                                      ? (latestFrameSeq - static_cast<uint32_t>(clampedMax - 1u))
                                      : 1u;
        for (uint32_t seq = startSeq; seq <= latestFrameSeq && count < clampedMax; ++seq)
        {
            const auto it = m_localFrameHistory.find(seq);
            if (it == m_localFrameHistory.end())
            {
                continue;
            }
            uint8_t *dst = wire + 1u + count * kFrameWireBytes;
            writeU32LE(dst, seq);
            std::memcpy(dst + 4u, it->second.data(), kFrameSlotBytes);
            ++count;
        }
        if (count == 0u)
        {
            return;
        }
        wire[0] = static_cast<uint8_t>(count);
        broadcastPacketLocked(kMagicFrameBundle, wire, 1u + count * kFrameWireBytes);
    }

    bool ILinkNetBridge::hasAllRemoteFramesLocked(uint32_t frameSeq) const
    {
        for (const auto &node : m_nodes)
        {
            if (!node.isLocal && node.frameHistory.find(frameSeq) == node.frameHistory.end())
            {
                return false;
            }
        }
        return true;
    }

    bool ILinkNetBridge::waitForFrameLocked(std::unique_lock<std::mutex> &lock, uint32_t frameSeq, uint64_t timeoutMs)
    {
        if (frameSeq == 0u)
        {
            pollNetworkLocked();
            return true;
        }

        const uint64_t startMs = steadyNowMs();
        const uint64_t deadlineMs = startMs + timeoutMs;
        uint64_t lastRetransmitMs = startMs;

        for (;;)
        {
            pollNetworkLocked();
            if (hasAllRemoteFramesLocked(frameSeq))
            {
                return true;
            }

            const uint64_t nowMs = steadyNowMs();
            if (nowMs >= deadlineMs)
            {
                std::ostringstream oss;
                oss << "[PS2-ILINK-NET] Timeout aguardando frameSeq=" << frameSeq
                    << " (" << timeoutMs << "ms)";
                logLineLocked(oss.str());
                return false;
            }

            if (nowMs - lastRetransmitMs >= kFrameRetransmitIntervalMs)
            {
                lastRetransmitMs = nowMs;
                const uint32_t latestToSend = std::max(frameSeq, m_lastLocalFrameSeq);
                for (const auto &node : m_nodes)
                {
                    if (node.isLocal || node.frameHistory.find(frameSeq) != node.frameHistory.end())
                    {
                        continue;
                    }
                    sendFrameBundleToPeerLocked(node.ipv4HostOrder, node.port, latestToSend, kMaxBundleFrames);
                    if (latestToSend > frameSeq + kMaxBundleFrames - 1u)
                    {
                        const auto exactIt = m_localFrameHistory.find(frameSeq);
                        if (exactIt != m_localFrameHistory.end())
                        {
                            sendFramePacketToPeerLocked(node.ipv4HostOrder, node.port, frameSeq, exactIt->second.data());
                        }
                    }
                }
            }

            const NativeSocket sock = static_cast<NativeSocket>(m_socket);
            if (sock != kInvalidNativeSocket)
            {
                // Release m_mutex while sleeping in select() so render/HTTP threads never freeze.
                lock.unlock();
                fd_set readSet;
                FD_ZERO(&readSet);
                FD_SET(sock, &readSet);
                timeval tv{};
                tv.tv_sec = 0;
                tv.tv_usec = 500;
#ifdef _WIN32
                (void)select(0, &readSet, nullptr, nullptr, &tv);
#else
                (void)select(sock + 1, &readSet, nullptr, nullptr, &tv);
#endif
                lock.lock();
                if (!m_enabled)
                {
                    return false;
                }
            }
        }
    }

    void ILinkNetBridge::sendHelloBeaconLocked(uint64_t nowMs)
    {
        m_lastHelloMs = nowMs;
        broadcastPacketLocked(kMagicHello,
                              m_localStatusBlock.empty() ? nullptr : m_localStatusBlock.data(),
                              m_localStatusBlock.size());
    }

    int ILinkNetBridge::findNodeIndexByGuidLocked(uint64_t guid) const
    {
        for (size_t i = 0; i < m_nodes.size(); ++i)
        {
            if (m_nodes[i].guid == guid)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void ILinkNetBridge::emitTopologySnapshotLocked()
    {
        // GT3 PFWE cmd 0xFFFFFFFF copies 0x4C (76) bytes into 0x4acb40 + 0xB8 (sub_0026F7F8):
        //   +0x00..0x3F: uint64_t guids[8]     (slot 0 = local node, slots 1..N-1 = remote peers)
        //   +0x40:       uint32_t nodeCount    (1..8, must be < 9)
        //   +0x44:       uint32_t activeMask   (bit i = slot i active)
        //   +0x48:       uint32_t linkReady    (non-zero when connected to peers)
        static const bool onlineHubActive = []()
        {
            const char *env = std::getenv("GT3_ONLINE_SERVER");
            return env != nullptr && env[0] != '\0';
        }();
        const uint32_t realNodeCount = static_cast<uint32_t>(std::min<size_t>(m_nodes.size(), kMaxNodes));
        const bool virtualHubLobby = onlineHubActive && (realNodeCount == 1u);
        const uint32_t nodeCount = virtualHubLobby ? 2u : realNodeCount;
        const uint32_t activeMask = (nodeCount > 0u) ? ((1u << nodeCount) - 1u) : 0u;
        const uint32_t linkReady = (nodeCount >= 2u) ? 1u : 0u;

        IncomingEvent ev{};
        ev.cmd = kPfweCmdBusTopology;
        ev.payload.assign(kBusTopologyBytes, 0u);
        for (uint32_t i = 0u; i < realNodeCount; ++i)
        {
            writeU64LE(ev.payload.data() + static_cast<size_t>(i) * 8u, m_nodes[i].guid);
        }
        if (virtualHubLobby)
        {
            writeU64LE(ev.payload.data() + 8u, m_localGuid ^ 0x000000000000FFFFull);
        }
        writeU32LE(ev.payload.data() + 0x40u, nodeCount);
        writeU32LE(ev.payload.data() + 0x44u, activeMask);
        writeU32LE(ev.payload.data() + 0x48u, linkReady);

        if (m_verboseLog)
        {
            std::ostringstream oss;
            oss << "[PS2-ILINK-NET] Emitido PFWE(0xFFFFFFFF) topologia: nodeCount=" << nodeCount
                << " mask=0x" << std::hex << activeMask << std::dec
                << " linkReady=" << linkReady;
            logLineLocked(oss.str());
        }

        if (m_incomingEvents.size() >= kMaxQueuedEvents)
        {
            m_incomingEvents.pop_front();
        }
        m_incomingEvents.push_back(std::move(ev));
    }

    void ILinkNetBridge::rebuildSortedNodesLocked(bool emitTopologyEvents)
    {
        // Keep local node at index 0 (matches sub_0026FAC0 pushing local PFIM(0) to channel 0),
        // and sort remote peers deterministically by GUID at indices 1..kMaxNodes-1.
        std::sort(m_nodes.begin(),
                  m_nodes.end(),
                  [](const PeerInfo &a, const PeerInfo &b)
                  {
                      if (a.isLocal != b.isLocal)
                      {
                          return a.isLocal;
                      }
                      return a.guid < b.guid;
                  });
        if (m_nodes.size() > kMaxNodes)
        {
            m_nodes.resize(kMaxNodes);
        }
        if (emitTopologyEvents)
        {
            emitTopologySnapshotLocked();
        }
    }

    bool ILinkNetBridge::upsertRemotePeerLocked(uint64_t guid,
                                                uint32_t ipv4HostOrder,
                                                uint16_t port,
                                                uint64_t nowMs,
                                                const uint8_t *statusData,
                                                size_t statusLen)
    {
        if (guid == 0u || guid == m_localGuid)
        {
            return false;
        }

        for (auto &node : m_nodes)
        {
            if (node.guid == guid)
            {
                node.ipv4HostOrder = ipv4HostOrder;
                node.port = port;
                node.lastSeenMs = nowMs;
                if (statusData != nullptr && statusLen >= 4u)
                {
                    node.statusBlock.assign(statusData, statusData + std::min<size_t>(statusLen, kMaxPayloadBytes));
                }
                return false;
            }
        }

        if (m_nodes.size() >= kMaxNodes)
        {
            return false;
        }

        PeerInfo peer{};
        peer.guid = guid;
        peer.ipv4HostOrder = ipv4HostOrder;
        peer.port = port;
        peer.lastSeenMs = nowMs;
        peer.isLocal = false;
        peer.frameSlot.assign(kFrameSlotBytes, 0u);
        if (statusData != nullptr && statusLen >= 4u)
        {
            peer.statusBlock.assign(statusData, statusData + std::min<size_t>(statusLen, kMaxPayloadBytes));
        }
        else
        {
            peer.statusBlock.assign(32u, 0u);
            writeU32LE(peer.statusBlock.data(), kGt3StatusMagic);
            writeU64LE(peer.statusBlock.data() + 8u, guid);
        }
        m_nodes.push_back(std::move(peer));

        {
            std::ostringstream oss;
            oss << "[PS2-ILINK-NET] Jogador conectado! " << formatIpv4(ipv4HostOrder, port)
                << " guid=0x" << std::hex << guid << std::dec
                << " total_nos=" << m_nodes.size();
            logLineLocked(oss.str());
        }

        rebuildSortedNodesLocked(true);
        // Reply immediately with HELLO so the peer learns about us right away.
        sendPacketToPeerLocked(ipv4HostOrder,
                               port,
                               kMagicHello,
                               m_localStatusBlock.empty() ? nullptr : m_localStatusBlock.data(),
                               m_localStatusBlock.size());
        return true;
    }

    void ILinkNetBridge::logLineLocked(const std::string &line) const
    {
        std::cerr << line << std::endl;
        if (!m_logFilePath.empty())
        {
            std::ofstream ofs(m_logFilePath, std::ios::app);
            if (ofs)
            {
                ofs << line << '\n';
            }
        }
    }

    void ILinkNetBridge::fillFrameTableLocked(uint8_t *recvBuf, uint32_t recvSize, uint32_t frameSeq) const
    {
        if (!recvBuf || recvSize == 0u)
        {
            return;
        }
        std::memset(recvBuf, 0, recvSize);
        for (size_t idx = 0; idx < m_nodes.size() && idx < kMaxNodes; ++idx)
        {
            const size_t dstOff = idx * kFrameSlotBytes;
            if (dstOff >= recvSize)
            {
                break;
            }
            const uint8_t *srcData = m_nodes[idx].frameSlot.data();
            size_t srcLen = m_nodes[idx].frameSlot.size();
            if (frameSeq > 0u)
            {
                const auto &history = m_nodes[idx].isLocal ? m_localFrameHistory : m_nodes[idx].frameHistory;
                const auto it = history.find(frameSeq);
                if (it != history.end())
                {
                    srcData = it->second.data();
                    srcLen = it->second.size();
                }
            }
            const size_t copyLen = std::min<size_t>(
                std::min<size_t>(kFrameSlotBytes, srcLen),
                recvSize - dstOff);
            if (copyLen > 0u && srcData != nullptr)
            {
                std::memcpy(recvBuf + dstOff, srcData, copyLen);
            }
        }
    }

    int32_t ILinkNetBridge::handlePfimCall(uint32_t cmd,
                                           const uint8_t *sendBuf,
                                           uint32_t sendSize,
                                           uint8_t *recvBuf,
                                           uint32_t recvSize)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_enabled)
        {
            return -1;
        }

        if (m_verboseLog)
        {
            std::ostringstream oss;
            oss << "[PS2-ILINK-NET] PFIM cmd=0x" << std::hex << cmd
                << " sendSize=" << std::dec << sendSize;
            logLineLocked(oss.str());
        }

        if (recvBuf && recvSize > 0u)
        {
            std::memset(recvBuf, 0, recvSize);
        }

        const uint64_t nowMs = steadyNowMs();
        if (cmd == 0u && sendBuf != nullptr && sendSize >= 8u)
        {
            const uint64_t ctrlMsg = readU64LE(sendBuf);
            if (ctrlMsg == 0x340ull)
            {
                notifyOnlineMenuEntered();
            }

            // Opcao 1: Valida o CarCode 64-bit real do GT3 no stream PFIM(0) 0x...13 (offset 575 / 0x23f)
            if (sendBuf[0] == 0x13u)
            {
                if (m_carStreamBuf.size() < 640u)
                {
                    m_carStreamBuf.insert(m_carStreamBuf.end(), sendBuf + 1u, sendBuf + 8u);
                }
                if (!m_carStreamChecked && m_carStreamBuf.size() >= 583u)
                {
                    m_carStreamChecked = true;
                    const uint64_t carCode = readU64LE(m_carStreamBuf.data() + 575u);
                    if (m_verboseLog)
                    {
                        std::ostringstream oss;
                        oss << "[PS2-ILINK-NET] CarCode detectado=0x" << std::hex << carCode << std::dec;
                        logLineLocked(oss.str());
                    }
                    if (m_enforceCarLock && !m_allowedCarCodes.empty())
                    {
                        const bool owned = std::find(m_allowedCarCodes.begin(),
                                                     m_allowedCarCodes.end(),
                                                     carCode) != m_allowedCarCodes.end();
                        if (!owned)
                        {
                            m_carStreamBlocked = true;
                            m_carLockAlert = "CARRO BLOQUEADO! Selecione um carro da sua Garagem Online (" +
                                             (m_equippedCarName.empty() ? std::string("Mazda MX-5 Miata 1.8i") : m_equippedCarName) +
                                             ") ou compre na Loja Online!";
                            m_carLockAlertMs = nowMs;
                            m_hasCarLockAlert.store(true, std::memory_order_release);
                            logLineLocked("[PS2-ILINK-NET] " + m_carLockAlert);
                        }
                    }
                }
                if (m_carStreamBlocked)
                {
                    pollNetworkLocked();
                    return 0;
                }
            }
            else
            {
                m_carStreamBuf.clear();
                m_carStreamChecked = false;
                m_carStreamBlocked = false;
            }

            if (m_verboseLog)
            {
                std::ostringstream oss;
                oss << "[PS2-ILINK-NET] PFIM(0) ctrlMsg=0x" << std::hex << ctrlMsg << std::dec;
                logLineLocked(oss.str());
            }
            broadcastPacketLocked(kMagicCtrl, sendBuf, 8u);
            pollNetworkLocked();
        }
        else if (cmd == 0x40000000u)
        {
            // Bus reset / rescan request (sub_0026FDC8): re-announce and refresh topology snapshot.
            notifyOnlineMenuEntered();
            sendHelloBeaconLocked(nowMs);
            pollNetworkLocked();
            emitTopologySnapshotLocked();
        }
        else
        {
            sendHelloBeaconLocked(nowMs);
        }
        return 0;
    }

    int32_t ILinkNetBridge::handlePfisCall(uint32_t cmd,
                                           const uint8_t *sendBuf,
                                           uint32_t sendSize,
                                           uint8_t *recvBuf,
                                           uint32_t recvSize)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_enabled)
        {
            return -1;
        }

        const uint32_t opType = (cmd >> 27u) & 0x7u;
        const uint32_t targetNodeId = cmd & 0x07FFFFFFu;

        if (m_verboseLog)
        {
            std::ostringstream oss;
            oss << "[PS2-ILINK-NET] PFIS cmd=0x" << std::hex << cmd
                << " op=" << std::dec << opType
                << " target=" << targetNodeId
                << " sendSize=" << sendSize
                << " recvSize=" << recvSize
                << " stage=" << m_pfisOp3Stage;
            logLineLocked(oss.str());
        }

        const auto syncLockstepFrame = [&](uint32_t frameSeq, uint64_t waitTimeoutMs) -> uint32_t
        {
            for (auto &node : m_nodes)
            {
                if (node.isLocal)
                {
                    node.frameSlot.assign(sendBuf, sendBuf + kFrameSlotBytes);
                }
            }
            if (frameSeq > 0u)
            {
                recordFrameHistory(m_localFrameHistory, frameSeq, sendBuf);
                m_lastLocalFrameSeq = std::max(m_lastLocalFrameSeq, frameSeq);
                // Bundle up to 3 recent frames in 1 UDP datagram (FEC against packet loss).
                broadcastFrameBundleLocked(frameSeq, 3u);
                // Pipelined lockstep: both peers deterministically execute (frameSeq - D),
                // hiding WAN RTT so waitForFrameLocked() returns immediately at 60 FPS!
                const uint32_t execSeq = (frameSeq > m_lockstepDelayFrames)
                                             ? (frameSeq - m_lockstepDelayFrames)
                                             : 1u;
                waitForFrameLocked(lock, execSeq, waitTimeoutMs);
                return execSeq;
            }
            broadcastFramePacketLocked(frameSeq, sendBuf);
            pollNetworkLocked();
            return 0u;
        };

        if (opType == 0u)
        {
            m_pfisOp3Stage = 0u;
            uint32_t execFrameSeq = 0u;
            if (sendBuf != nullptr && sendSize >= kFrameSlotBytes)
            {
                const uint32_t frameSeq = targetNodeId;
                if (frameSeq == 1u)
                {
                    m_localFrameHistory.clear();
                    m_lastLocalFrameSeq = 0u;
                    for (auto &node : m_nodes)
                    {
                        if (node.isLocal)
                        {
                            continue;
                        }
                        for (auto it = node.frameHistory.begin(); it != node.frameHistory.end();)
                        {
                            if (it->first != 1u)
                            {
                                it = node.frameHistory.erase(it);
                            }
                            else
                            {
                                ++it;
                            }
                        }
                    }
                }
                execFrameSeq = syncLockstepFrame(frameSeq, kFrameStartWaitTimeoutMs);
            }
            else
            {
                pollNetworkLocked();
            }
            fillFrameTableLocked(recvBuf, recvSize, execFrameSeq);
            return 0;
        }

        if (opType == 1u || opType == 2u)
        {
            const uint32_t clampedSend = std::min<uint32_t>(sendSize, kMaxPayloadBytes);
            if (m_pfisOp3Stage == 1u)
            {
                // Call #2 inside sub_0026FB70(opType=3): expects 0xAC1DCAFE ACK in recvBuf[0..3].
                m_pfisOp3Stage = 2u;
                if (recvBuf && recvSize > 0u)
                {
                    std::memset(recvBuf, 0, recvSize);
                    if (recvSize >= 4u)
                    {
                        writeU32LE(recvBuf, kGt3StatusMagic);
                    }
                }
                return 0;
            }

            const bool completingOp3 = (m_pfisOp3Stage == 3u);
            m_pfisOp3Stage = 0u;

            const bool isStatusBlock =
                (sendBuf != nullptr && clampedSend >= 4u && readU32LE(sendBuf) == kGt3StatusMagic);
            if (isStatusBlock)
            {
                m_localStatusBlock.assign(sendBuf, sendBuf + clampedSend);
                for (auto &node : m_nodes)
                {
                    if (node.isLocal)
                    {
                        node.statusBlock = m_localStatusBlock;
                    }
                }
                broadcastPacketLocked(kMagicStatus, m_localStatusBlock.data(), m_localStatusBlock.size());
            }

            uint32_t activeFrameSeq = 0u;
            if (!isStatusBlock && sendBuf != nullptr && clampedSend == kFrameSlotBytes)
            {
                activeFrameSeq = syncLockstepFrame(targetNodeId, kFrameStepWaitTimeoutMs);
            }
            else
            {
                if (!isStatusBlock && sendBuf != nullptr && clampedSend > 0u)
                {
                    if (targetNodeId < m_nodes.size() && !m_nodes[targetNodeId].isLocal)
                    {
                        sendPacketToPeerLocked(m_nodes[targetNodeId].ipv4HostOrder,
                                               m_nodes[targetNodeId].port,
                                               kMagicData,
                                               sendBuf,
                                               clampedSend);
                    }
                    else
                    {
                        broadcastPacketLocked(kMagicData, sendBuf, clampedSend);
                    }
                }
                pollNetworkLocked();
            }

            if (recvBuf && recvSize >= kMaxPayloadBytes && (completingOp3 || clampedSend == kFrameSlotBytes))
            {
                fillFrameTableLocked(recvBuf, recvSize, activeFrameSeq);
            }
            else if (recvBuf && recvSize > 0u)
            {
                std::memset(recvBuf, 0, recvSize);
                if (recvSize >= 4u)
                {
                    writeU32LE(recvBuf, kGt3StatusMagic);
                }
            }
            return 0;
        }

        if (opType == 3u)
        {
            if (m_pfisOp3Stage == 2u)
            {
                m_pfisOp3Stage = 3u;
            }
            else
            {
                m_pfisOp3Stage = 1u;
            }
            if (recvBuf && recvSize > 0u)
            {
                std::memset(recvBuf, 0, recvSize);
                if (targetNodeId < m_nodes.size())
                {
                    const auto &node = m_nodes[targetNodeId];
                    if (!node.statusBlock.empty())
                    {
                        const size_t copyLen = std::min<size_t>(recvSize, node.statusBlock.size());
                        std::memcpy(recvBuf, node.statusBlock.data(), copyLen);
                    }
                    else if (recvSize >= 4u)
                    {
                        writeU32LE(recvBuf, kGt3StatusMagic);
                    }
                }
            }
            return 0;
        }

        if (recvBuf && recvSize > 0u)
        {
            std::memset(recvBuf, 0, recvSize);
        }
        return 0;
    }

    void ILinkNetBridge::pollNetwork()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        pollNetworkLocked();
    }

    void ILinkNetBridge::pollNetworkLocked()
    {
        if (!m_enabled)
        {
            return;
        }

        const NativeSocket sock = static_cast<NativeSocket>(m_socket);
        if (sock == kInvalidNativeSocket)
        {
            return;
        }

        const uint64_t nowMs = steadyNowMs();
        if (nowMs - m_lastHelloMs >= kHelloIntervalMs)
        {
            sendHelloBeaconLocked(nowMs);
        }

        uint8_t rxBuf[kMaxDatagramBytes]{};
        for (int iter = 0; iter < 64; ++iter)
        {
            sockaddr_in srcAddr{};
#ifdef _WIN32
            int srcLen = sizeof(srcAddr);
#else
            socklen_t srcLen = sizeof(srcAddr);
#endif
            const int received = recvfrom(sock,
                                          reinterpret_cast<char *>(rxBuf),
                                          static_cast<int>(sizeof(rxBuf)),
                                          0,
                                          reinterpret_cast<sockaddr *>(&srcAddr),
                                          &srcLen);
            if (received < static_cast<int>(kHeaderSize + kGuidSize))
            {
                break;
            }

            const uint32_t magic = readU32LE(rxBuf + 0u);
            const uint16_t payloadLen = readU16LE(rxBuf + 6u);
            if (static_cast<size_t>(received) < kHeaderSize + payloadLen || payloadLen < kGuidSize)
            {
                continue;
            }

            const uint64_t senderGuid = readU64LE(rxBuf + kHeaderSize);
            const uint8_t *body = rxBuf + kHeaderSize + kGuidSize;
            const size_t bodyLen = static_cast<size_t>(payloadLen) - kGuidSize;
            const uint32_t srcIp = ntohl(srcAddr.sin_addr.s_addr);
            const uint16_t srcPort = ntohs(srcAddr.sin_port);

            if (magic == kMagicHello || magic == kMagicStatus)
            {
                upsertRemotePeerLocked(senderGuid, srcIp, srcPort, nowMs, body, bodyLen);
            }
            else if (magic == kMagicCtrl)
            {
                upsertRemotePeerLocked(senderGuid, srcIp, srcPort, nowMs, nullptr, 0u);
                const int idx = findNodeIndexByGuidLocked(senderGuid);
                if (idx > 0 && bodyLen >= 8u)
                {
                    if (m_verboseLog)
                    {
                        std::ostringstream oss;
                        oss << "[PS2-ILINK-NET] RX ctrlMsg node=" << idx
                            << " msg=0x" << std::hex << readU64LE(body) << std::dec;
                        logLineLocked(oss.str());
                    }
                    IncomingEvent ev{};
                    ev.cmd = kPfweCmdTopology;
                    ev.payload.resize(12u, 0u);
                    writeU32LE(ev.payload.data(), static_cast<uint32_t>(idx));
                    std::memcpy(ev.payload.data() + 4u, body, 8u);
                    if (m_incomingEvents.size() >= kMaxQueuedEvents)
                    {
                        m_incomingEvents.pop_front();
                    }
                    m_incomingEvents.push_back(std::move(ev));
                }
            }
            else if (magic == kMagicFrameBundle)
            {
                upsertRemotePeerLocked(senderGuid, srcIp, srcPort, nowMs, nullptr, 0u);
                const int idx = findNodeIndexByGuidLocked(senderGuid);
                if (idx >= 0 && bodyLen >= 1u + kFrameWireBytes)
                {
                    auto &peerNode = m_nodes[static_cast<size_t>(idx)];
                    const size_t count = std::min<size_t>(body[0], kMaxBundleFrames);
                    uint32_t maxRxSeq = 0u;
                    for (size_t i = 0u; i < count; ++i)
                    {
                        const size_t off = 1u + i * kFrameWireBytes;
                        if (off + kFrameWireBytes > bodyLen)
                        {
                            break;
                        }
                        const uint32_t rxFrameSeq = readU32LE(body + off);
                        const uint8_t *slotPtr = body + off + 4u;
                        peerNode.frameSlot.assign(slotPtr, slotPtr + kFrameSlotBytes);
                        if (rxFrameSeq > 0u)
                        {
                            recordFrameHistory(peerNode.frameHistory, rxFrameSeq, slotPtr);
                            maxRxSeq = std::max(maxRxSeq, rxFrameSeq);
                        }
                    }
                    if (maxRxSeq > 0u && maxRxSeq + m_lockstepDelayFrames < m_lastLocalFrameSeq)
                    {
                        sendFrameBundleToPeerLocked(srcIp, srcPort, m_lastLocalFrameSeq, kMaxBundleFrames);
                    }
                }
            }
            else if (magic == kMagicFrame)
            {
                upsertRemotePeerLocked(senderGuid, srcIp, srcPort, nowMs, nullptr, 0u);
                const int idx = findNodeIndexByGuidLocked(senderGuid);
                if (idx >= 0)
                {
                    auto &peerNode = m_nodes[static_cast<size_t>(idx)];
                    if (bodyLen >= kFrameWireBytes)
                    {
                        const uint32_t rxFrameSeq = readU32LE(body);
                        const uint8_t *slotPtr = body + 4u;
                        peerNode.frameSlot.assign(slotPtr, slotPtr + kFrameSlotBytes);
                        if (rxFrameSeq > 0u)
                        {
                            recordFrameHistory(peerNode.frameHistory, rxFrameSeq, slotPtr);
                            if (rxFrameSeq < m_lastLocalFrameSeq)
                            {
                                const auto localIt = m_localFrameHistory.find(rxFrameSeq);
                                if (localIt != m_localFrameHistory.end())
                                {
                                    sendFramePacketToPeerLocked(srcIp, srcPort, rxFrameSeq, localIt->second.data());
                                }
                            }
                        }
                    }
                    else if (bodyLen >= kFrameSlotBytes)
                    {
                        peerNode.frameSlot.assign(body, body + kFrameSlotBytes);
                    }
                }
            }
            else if (magic == kMagicData)
            {
                // Keep peer alive; do NOT inject raw data into PFWE 0xFFFFFFFF because
                // sub_0026F7F8 reserves 0xFFFFFFFF exclusively for the 76-byte bus topology struct.
                upsertRemotePeerLocked(senderGuid, srcIp, srcPort, nowMs, nullptr, 0u);
            }
        }

        // Prune timed-out remote peers.
        bool removedAny = false;
        for (auto it = m_nodes.begin(); it != m_nodes.end();)
        {
            if (!it->isLocal && nowMs > it->lastSeenMs && (nowMs - it->lastSeenMs) >= kPeerTimeoutMs)
            {
                std::ostringstream oss;
                oss << "[PS2-ILINK-NET] Jogador desconectado: "
                    << formatIpv4(it->ipv4HostOrder, it->port)
                    << " guid=0x" << std::hex << it->guid << std::dec;
                logLineLocked(oss.str());
                it = m_nodes.erase(it);
                removedAny = true;
            }
            else
            {
                ++it;
            }
        }
        if (removedAny)
        {
            rebuildSortedNodesLocked(true);
        }
    }

    bool ILinkNetBridge::popIncomingEvent(IncomingEvent &outEvent)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_incomingEvents.empty())
        {
            return false;
        }
        outEvent = std::move(m_incomingEvents.front());
        m_incomingEvents.pop_front();
        return true;
    }

    ILinkNetBridge &globalBridge()
    {
        static ILinkNetBridge instance;
        return instance;
    }

    bool isEnabled()
    {
        auto &bridge = globalBridge();
        bridge.ensureInitializedFromEnv();
        return bridge.isEnabled();
    }

    namespace
    {
        std::atomic<bool> g_onlineMenuEntered{false};
        std::atomic<bool> g_onlineMenuBlockingInput{false};
    }

    void notifyOnlineMenuEntered()
    {
        g_onlineMenuEntered.store(true, std::memory_order_release);
    }

    bool consumeOnlineMenuEntered()
    {
        return g_onlineMenuEntered.exchange(false, std::memory_order_acq_rel);
    }

    void setOnlineMenuBlockingInput(bool blocking)
    {
        g_onlineMenuBlockingInput.store(blocking, std::memory_order_release);
    }

    bool isOnlineMenuBlockingInput()
    {
        return g_onlineMenuBlockingInput.load(std::memory_order_acquire);
    }

    bool httpRequest(const std::string &host,
                     uint16_t port,
                     const std::string &method,
                     const std::string &path,
                     const std::string &bearerToken,
                     const std::string &jsonBody,
                     int &outStatus,
                     std::string &outBody)
    {
        outStatus = 0;
        outBody.clear();
        ensureWinsockStarted();

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *res = nullptr;
        const std::string portStr = std::to_string(port);
        if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res)
        {
            return false;
        }

        NativeSocket sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (sock == kInvalidNativeSocket)
        {
            freeaddrinfo(res);
            return false;
        }

#ifdef _WIN32
        DWORD timeoutMs = 2500u;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
#else
        timeval tv{};
        tv.tv_sec = 2;
        tv.tv_usec = 500000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

        const bool connected = (connect(sock, res->ai_addr, static_cast<int>(res->ai_addrlen)) == 0);
        freeaddrinfo(res);
        if (!connected)
        {
#ifdef _WIN32
            closesocket(sock);
#else
            close(sock);
#endif
            return false;
        }

        std::ostringstream req;
        req << method << " " << path << " HTTP/1.1\r\n"
            << "Host: " << host << ":" << port << "\r\n"
            << "Connection: close\r\n";
        if (!bearerToken.empty())
        {
            req << "Authorization: Bearer " << bearerToken << "\r\n";
        }
        if (!jsonBody.empty())
        {
            req << "Content-Type: application/json\r\n"
                << "Content-Length: " << jsonBody.size() << "\r\n";
        }
        req << "\r\n" << jsonBody;
        const std::string reqStr = req.str();

        size_t totalSent = 0u;
        while (totalSent < reqStr.size())
        {
            const int n = send(sock,
                               reqStr.data() + totalSent,
                               static_cast<int>(reqStr.size() - totalSent),
                               0);
            if (n <= 0)
            {
                break;
            }
            totalSent += static_cast<size_t>(n);
        }

        std::string rawResp;
        char buf[4096];
        for (;;)
        {
            const int n = recv(sock, buf, static_cast<int>(sizeof(buf)), 0);
            if (n <= 0)
            {
                break;
            }
            rawResp.append(buf, static_cast<size_t>(n));
        }

#ifdef _WIN32
        closesocket(sock);
#else
        close(sock);
#endif

        const size_t hdrEnd = rawResp.find("\r\n\r\n");
        if (hdrEnd == std::string::npos)
        {
            return false;
        }
        const size_t sp1 = rawResp.find(' ');
        if (sp1 != std::string::npos)
        {
            outStatus = std::atoi(rawResp.c_str() + sp1 + 1);
        }
        outBody = rawResp.substr(hdrEnd + 4u);
        return outStatus > 0;
    }
} // namespace ps2_ilink_net

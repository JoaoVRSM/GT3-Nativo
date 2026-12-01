#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ps2_ilink_net
{
    inline constexpr uint32_t kSidPfim = 0x4D494650u; // "PFIM" - IOP Control RPC
    inline constexpr uint32_t kSidPfis = 0x53494650u; // "PFIS" - IOP Data Send/Query RPC
    inline constexpr uint32_t kSidPfwe = 0x45574650u; // "PFWE" - EE Callback RPC Server

    inline constexpr uint32_t kPfweCmdBusTopology = 0xFFFFFFFFu;
    inline constexpr uint32_t kPfweCmdControl = 0xFFFFFFFCu;
    inline constexpr uint32_t kPfweCmdData = kPfweCmdBusTopology;
    inline constexpr uint32_t kPfweCmdTopology = kPfweCmdControl;
    inline constexpr uint32_t kGt3StatusMagic = 0xAC1DCAFEu;
    inline constexpr uint32_t kBusTopologyBytes = 0x4Cu; // 76 bytes: 8*8 GUIDs + nodeCount + activeBitmask + linkReady
    inline constexpr uint32_t kFrameSlotBytes = 0x7Cu;   // 124 bytes per player slot
    inline constexpr uint32_t kMaxPayloadBytes = 0x3E0u; // 992 bytes (8 * 124 bytes GT3 PFIS recv buffer)
    inline constexpr uint32_t kMaxNodes = 6u;

    struct IncomingEvent
    {
        uint32_t cmd = 0u;
        std::vector<uint8_t> payload;
    };

    struct BridgeConfig
    {
        bool enabled = false;
        bool verboseLog = false;
        uint16_t localPort = 13940u;
        uint64_t localGuid = 0u;
        uint32_t lockstepDelayFrames = 0u; // Pipelined lockstep input buffer (0 = LAN/sync, 4 = internet WAN)
        std::vector<std::string> initialPeers; // "ip:port" entries
    };

    class ILinkNetBridge
    {
    public:
        ILinkNetBridge();
        ~ILinkNetBridge();

        ILinkNetBridge(const ILinkNetBridge &) = delete;
        ILinkNetBridge &operator=(const ILinkNetBridge &) = delete;

        // Initializes from explicit config (used by unit tests and env loader).
        bool configure(const BridgeConfig &config);

        // Lazy initialization from environment variables (PS2_ILINK_NET, PS2_ILINK_PORT, PS2_ILINK_PEERS).
        void ensureInitializedFromEnv();

        // Updates peer endpoints (and rebinds port if needed) live from the in-game Online Hub.
        bool updatePeersLive(uint16_t localPort, const std::vector<std::string> &peers);

        // Enforces that only cars owned in the player's Online Garage can enter i.Link races.
        void setOnlineCarPolicy(const std::string &equippedCarName,
                                const std::vector<uint64_t> &allowedCarCodes,
                                bool enforceLock);
        bool getRecentCarLockAlert(std::string &outAlert) const;

        void shutdown();

        [[nodiscard]] bool isEnabled() const noexcept;
        [[nodiscard]] uint16_t boundPort() const noexcept;
        [[nodiscard]] uint64_t localGuid() const noexcept;
        [[nodiscard]] size_t connectedPeerCount() const;

        // Handles SIF RPC call to "PFIM" (0x4D494650).
        int32_t handlePfimCall(uint32_t cmd,
                               const uint8_t *sendBuf,
                               uint32_t sendSize,
                               uint8_t *recvBuf,
                               uint32_t recvSize);

        // Handles SIF RPC call to "PFIS" (0x53494650).
        int32_t handlePfisCall(uint32_t cmd,
                               const uint8_t *sendBuf,
                               uint32_t sendSize,
                               uint8_t *recvBuf,
                               uint32_t recvSize);

        // Polls non-blocking UDP socket, sends periodic HELLO beacons, and updates peer topology.
        void pollNetwork();

        // Pops the next incoming event for the EE "PFWE" RPC server loop.
        bool popIncomingEvent(IncomingEvent &outEvent);

    private:
        struct PeerInfo
        {
            uint64_t guid = 0u;
            uint32_t ipv4HostOrder = 0u;
            uint16_t port = 0u;
            uint64_t lastSeenMs = 0u;
            bool isLocal = false;
            std::vector<uint8_t> statusBlock;
            std::vector<uint8_t> frameSlot;
            std::map<uint32_t, std::array<uint8_t, kFrameSlotBytes>> frameHistory;
        };

        bool openSocketLocked(uint16_t port);
        void closeSocketLocked();
        void pollNetworkLocked();
        void fillFrameTableLocked(uint8_t *recvBuf, uint32_t recvSize, uint32_t frameSeq = 0u) const;
        void logLineLocked(const std::string &line) const;
        void sendHelloBeaconLocked(uint64_t nowMs);
        void sendPacketToPeerLocked(uint32_t ipv4HostOrder,
                                    uint16_t port,
                                    uint32_t magic,
                                    const uint8_t *payload,
                                    size_t payloadLen);
        void sendFramePacketToPeerLocked(uint32_t ipv4HostOrder,
                                         uint16_t port,
                                         uint32_t frameSeq,
                                         const uint8_t *frameData);
        void broadcastPacketLocked(uint32_t magic, const uint8_t *payload, size_t payloadLen);
        void broadcastFramePacketLocked(uint32_t frameSeq, const uint8_t *frameData);
        void sendFrameBundleToPeerLocked(uint32_t ipv4HostOrder, uint16_t port, uint32_t latestFrameSeq, size_t maxCount);
        void broadcastFrameBundleLocked(uint32_t latestFrameSeq, size_t maxCount);
        bool hasAllRemoteFramesLocked(uint32_t frameSeq) const;
        bool waitForFrameLocked(std::unique_lock<std::mutex> &lock, uint32_t frameSeq, uint64_t timeoutMs);
        void rebuildSortedNodesLocked(bool emitTopologyEvents);
        void emitTopologySnapshotLocked();
        int findNodeIndexByGuidLocked(uint64_t guid) const;
        bool upsertRemotePeerLocked(uint64_t guid,
                                    uint32_t ipv4HostOrder,
                                    uint16_t port,
                                    uint64_t nowMs,
                                    const uint8_t *statusData,
                                    size_t statusLen);
        static bool parseHostPort(const std::string &spec, uint32_t &outIpv4HostOrder, uint16_t &outPort);
        static uint64_t steadyNowMs();

        mutable std::mutex m_mutex;
        bool m_envChecked = false;
        bool m_enabled = false;
        bool m_verboseLog = false;
        uintptr_t m_socket = ~static_cast<uintptr_t>(0u);
        uint16_t m_boundPort = 0u;
        uint64_t m_localGuid = 0u;
        uint16_t m_txSeq = 0u;
        uint64_t m_lastHelloMs = 0u;
        uint32_t m_pfisOp3Stage = 0u;
        std::string m_logFilePath;

        std::vector<uint8_t> m_localStatusBlock;
        std::vector<std::pair<uint32_t, uint16_t>> m_staticPeerEndpoints;
        std::vector<PeerInfo> m_nodes; // Sorted by GUID ascending (max kMaxNodes)
        std::deque<IncomingEvent> m_incomingEvents;
        std::map<uint32_t, std::array<uint8_t, kFrameSlotBytes>> m_localFrameHistory;
        uint32_t m_lastLocalFrameSeq = 0u;
        uint32_t m_lockstepDelayFrames = 0u;

        // Online Garage car enforcement (reads 64-bit GT3 CarCode at offset 575 of PFIM 0x13 stream).
        bool m_enforceCarLock = false;
        std::string m_equippedCarName;
        std::vector<uint64_t> m_allowedCarCodes;
        std::vector<uint8_t> m_carStreamBuf;
        bool m_carStreamChecked = false;
        bool m_carStreamBlocked = false;
        std::string m_carLockAlert;
        uint64_t m_carLockAlertMs = 0u;
        mutable std::atomic<bool> m_hasCarLockAlert{false};
    };

    ILinkNetBridge &globalBridge();
    bool isEnabled();

    // Native Modo Online menu bridge (triggered when selecting "Modo Online" in GT3's Arcade Menu).
    void notifyOnlineMenuEntered();
    bool consumeOnlineMenuEntered();
    void setOnlineMenuBlockingInput(bool blocking);
    bool isOnlineMenuBlockingInput();

    // Lightweight synchronous HTTP/1.1 helper (called on background worker thread by the native overlay).
    bool httpRequest(const std::string &host,
                     uint16_t port,
                     const std::string &method,
                     const std::string &path,
                     const std::string &bearerToken,
                     const std::string &jsonBody,
                     int &outStatus,
                     std::string &outBody);
}

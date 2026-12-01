#pragma once

#include "ps2_ilink_net.h"
#include "rlgl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameW(void *hModule, wchar_t *lpFilename, unsigned long nSize);
#endif

namespace ps2_online_overlay
{
    namespace detail
    {
        struct UserSummary
        {
            std::string id;
            std::string username;
            std::string driverName;
            int credits = 0;
            int level = 1;
            int wins = 0;
            int races = 0;
            std::string carName;
            std::string carId;
            std::string avatar = "helmet_red";
            std::string division = "Bronze";
            int skillRating = 1000;
            int seasonPoints = 0;
            int podiums = 0;
            int losses = 0;
            std::string winRate = "0.0";
            int reputation = 100;
            int playTimeSeconds = 0;
            int friendsOnline = 0;
        };

        struct PlayerRow
        {
            std::string id;
            std::string driverName;
            bool online = false;
            int level = 1;
            int wins = 0;
            int races = 0;
            std::string carName;
        };

        struct FriendRow
        {
            std::string status; // incoming / accepted / outgoing
            std::string id;
            std::string driverName;
            bool online = false;
            int level = 1;
            std::string carName;
        };

        struct RoomRow
        {
            std::string id;
            std::string code;
            std::string name;
            std::string track;
            int laps = 3;
            int count = 0;
            int maxPlayers = 6;
            bool isPrivate = false;
            std::string status;
            std::string hostId;
            bool isMine = false;
            int entryFee = 0;
            int prizePool = 0;
            std::string startType = "standing";
            bool collisions = true;
            int hpLimit = 0;
            std::string penaltyMode = "light";
            bool allowSpectators = true;
            bool hasPassword = false;
            int payoutP1 = 60;
            int payoutP2 = 25;
            int payoutP3 = 15;
            int rematchCount = 0;
        };

        struct MemberRow
        {
            std::string userId;
            std::string driverName;
            bool isHost = false;
            bool ready = false;
            std::string udpHost;
            int udpPort = 13940;
            std::string carName;
        };

        struct ChatRow
        {
            bool isSystem = false;
            std::string sender;
            std::string message;
        };

        struct InviteRow
        {
            std::string id;
            std::string roomId;
            std::string fromDriver;
            std::string roomName;
            std::string track;
            int laps = 3;
        };

        struct ShopRow
        {
            std::string carId;
            std::string name;
            std::string category;
            std::string drivetrain;
            int hp = 0;
            int price = 0;
            bool owned = false;
        };

        struct GarageRow
        {
            std::string carId;
            std::string name;
            std::string category;
            int hp = 0;
            bool equipped = false;
        };

        struct RankRow
        {
            int rank = 1;
            std::string driverName;
            bool online = false;
            int level = 1;
            int wins = 0;
            int races = 0;
            int credits = 0;
            std::string carName;
        };

        struct SkillRankRow
        {
            int rank = 1;
            std::string driverName;
            bool online = false;
            int level = 1;
            int skillRating = 1000;
            std::string division;
            int wins = 0;
            int races = 0;
            int seasonPoints = 0;
        };

        struct ShopItemRow
        {
            std::string itemId;
            std::string name;
            std::string category;
            int price = 0;
            std::string desc;
            bool owned = false;
        };

        struct InventoryRow
        {
            std::string itemId;
            std::string name;
            std::string category;
            std::string desc;
        };

        struct TournamentRow
        {
            std::string id;
            std::string name;
            int entryFee = 0;
            int prizePool = 0;
            int count = 0;
            int maxPlayers = 8;
            std::string status;
            int currentRound = 1;
            bool joined = false;
            std::string tracksCsv;
        };

        struct HistoryRow
        {
            std::string trackName;
            int position = 1;
            std::string carName;
            int creditsAwarded = 0;
            int xpAwarded = 0;
        };

        struct AchievementRow
        {
            std::string code;
            std::string title;
        };

        struct PrivateMsgRow
        {
            std::string fromName;
            std::string toName;
            std::string message;
        };

        struct Snapshot
        {
            bool serverReachable = false;
            bool loggedIn = false;
            UserSummary me;
            std::vector<PlayerRow> players;
            std::vector<FriendRow> friends;
            std::vector<RoomRow> rooms;
            std::vector<MemberRow> members;
            std::vector<ChatRow> chat;
            std::vector<InviteRow> invites;
            std::vector<ShopRow> shop;
            std::vector<ShopItemRow> shopItems;
            std::vector<InventoryRow> inventory;
            std::vector<GarageRow> garage;
            std::vector<RankRow> rankings;
            std::vector<SkillRankRow> skillRankings;
            std::vector<TournamentRow> tournaments;
            std::vector<HistoryRow> history;
            std::vector<AchievementRow> achievements;
            std::vector<PrivateMsgRow> privateMsgs;
            uint16_t ilinkLocalPort = 0;
            std::string ilinkPeersCsv;
            bool enforceCarLock = false;
            std::vector<uint64_t> allowedCarCodes;
        };

        struct PendingJob
        {
            std::string method;
            std::string path;
            std::string jsonBody;
            bool isAuth = false;
        };

        inline std::vector<std::string> splitPipe(const std::string &line)
        {
            std::vector<std::string> out;
            size_t start = 0u;
            for (;;)
            {
                const size_t pos = line.find('|', start);
                if (pos == std::string::npos)
                {
                    out.push_back(line.substr(start));
                    break;
                }
                out.push_back(line.substr(start, pos - start));
                start = pos + 1u;
            }
            return out;
        }

        inline std::string jsonEscape(const std::string &s)
        {
            std::string out;
            out.reserve(s.size() + 4u);
            for (char ch : s)
            {
                if (ch == '\\' || ch == '"')
                    out.push_back('\\');
                if (static_cast<unsigned char>(ch) >= 32u)
                    out.push_back(ch);
            }
            return out;
        }

        inline std::string formatCredits(int v)
        {
            std::string s = std::to_string(std::max(0, v));
            std::string out;
            int count = 0;
            for (int i = static_cast<int>(s.size()) - 1; i >= 0; --i)
            {
                if (count > 0 && count % 3 == 0)
                    out.push_back('.');
                out.push_back(s[static_cast<size_t>(i)]);
                ++count;
            }
            std::reverse(out.begin(), out.end());
            return "Cr. " + out;
        }

        // Sistema de Design Motorsport Moderno (inspirado em Gran Turismo 7 / GT Sport — Obsidiana, Platina, Ouro Champanhe & Vermelho GT)
        inline constexpr Color kGt3WingTop{18, 22, 31, 244};
        inline constexpr Color kGt3WingBot{9, 11, 16, 250};
        inline constexpr Color kGt3Red{225, 29, 56, 255};        // GT Racing Crimson
        inline constexpr Color kGt3Orange{229, 184, 105, 255};   // Champagne Motorsport Gold
        inline constexpr Color kGt3SelectBar{34, 41, 56, 245};   // Selecao neutra sofisticada
        inline constexpr Color kGt3Glass{11, 14, 20, 238};       // Vidro fosco obsidiana
        inline constexpr Color kGt3Surf{16, 20, 28, 234};        // Card base carbono
        inline constexpr Color kGt3SurfElev{23, 28, 39, 242};    // Card elevado
        inline constexpr Color kGt3RowBg{20, 25, 35, 210};       // Linha tabela par
        inline constexpr Color kGt3RowAlt{25, 31, 43, 210};      // Linha tabela impar
        inline constexpr Color kGt3Green{45, 196, 138, 255};     // Status online / equipado
        inline constexpr Color kGt3Blue{38, 46, 62, 245};        // Cinza-grafite neutro p/ botoes secundarios
        inline constexpr Color kGt3Silver{238, 242, 248, 255};   // Branco platina
        inline constexpr Color kGt3Muted{142, 154, 174, 255};    // Cinza tecnico
        inline constexpr Color kGt3Hairline{255, 255, 255, 22};  // Borda especular 1px

        class NativeOnlineHub
        {
        public:
            NativeOnlineHub() = default;
            ~NativeOnlineHub() { shutdown(); }

            bool isActive()
            {
                if (!m_checkedEnv)
                {
                    m_checkedEnv = true;
                    const char *srvEnv = std::getenv("GT3_ONLINE_SERVER");
                    const char *ilinkEnv = std::getenv("PS2_ILINK_NET");
                    const bool hasServer = (srvEnv && srvEnv[0] != '\0');
                    const bool hasIlink = (ilinkEnv && ilinkEnv[0] != '\0' && std::strcmp(ilinkEnv, "0") != 0);
                    m_active = hasServer || hasIlink;
                    if (m_active)
                    {
                        parseServerSpec(hasServer ? srvEnv : "127.0.0.1:8765");
                        startWorker();
                    }
                }
                return m_active;
            }

            void shutdown()
            {
                if (m_running.exchange(false))
                {
                    m_cv.notify_all();
                    if (m_worker.joinable())
                    {
                        m_worker.join();
                    }
                }
                if (m_carShowroomReady)
                {
                    UnloadRenderTexture(m_carShowroomRt);
                    m_carShowroomReady = false;
                }
                for (auto &kv : m_gt3CarModels)
                {
                    for (auto &b : kv.second.batches)
                    {
                        UnloadMesh(b.mesh);
                    }
                    for (auto &tx : kv.second.textures)
                    {
                        if (tx.id != 0u)
                            UnloadTexture(tx);
                    }
                    if (kv.second.hasMat)
                    {
                        kv.second.sharedMat.shader = LoadMaterialDefault().shader;
                        kv.second.sharedMat.maps[MATERIAL_MAP_DIFFUSE].texture = Texture2D{};
                        UnloadMaterial(kv.second.sharedMat);
                        kv.second.hasMat = false;
                    }
                }
                m_gt3CarModels.clear();
                if (m_carWhiteTex.id != 0u)
                {
                    UnloadTexture(m_carWhiteTex);
                    m_carWhiteTex = Texture2D{};
                }
                if (m_carLitShaderReady)
                {
                    UnloadShader(m_carLitShader);
                    m_carLitShaderReady = false;
                }
                if (m_fontsLoaded)
                {
                    const unsigned int defId = GetFontDefault().texture.id;
                    if (m_fontItalic.texture.id != 0u && m_fontItalic.texture.id != defId) UnloadFont(m_fontItalic);
                    if (m_fontHud.texture.id != 0u && m_fontHud.texture.id != defId) UnloadFont(m_fontHud);
                    if (m_fontBody.texture.id != 0u && m_fontBody.texture.id != defId) UnloadFont(m_fontBody);
                    if (m_fontDisplay.texture.id != 0u && m_fontDisplay.texture.id != defId) UnloadFont(m_fontDisplay);
                    m_fontsLoaded = false;
                }
            }

            void draw()
            {
                if (!isActive())
                {
                    ps2_ilink_net::setOnlineMenuBlockingInput(false);
                    return;
                }

                ensureFontsLoaded();

                const double now = GetTime();
                if (ps2_ilink_net::consumeOnlineMenuEntered())
                {
                    m_lastGameSignalTime = now;
                    if (!m_open && !m_inBattleFlow && now >= m_reopenCooldownUntil)
                    {
                        m_open = true;
                        m_focusField = 0;
                    }
                }
                else if (m_inBattleFlow && (now - m_lastGameSignalTime) > 3.5)
                {
                    m_inBattleFlow = false;
                }

                ps2_ilink_net::setOnlineMenuBlockingInput(m_open);
                m_inRaceAtomic.store(!m_open && m_inBattleFlow, std::memory_order_relaxed);

                const uint64_t ver = m_snapshotVersion.load(std::memory_order_acquire);
                if (ver != m_cachedSnapshotVersion)
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_cachedSnap = m_snapshot;
                    m_cachedToast = m_toast;
                    m_cachedToastTime = m_toastTime;
                    m_cachedSnapshotVersion = m_snapshotVersion.load(std::memory_order_relaxed);
                }
                const Snapshot &snap = m_cachedSnap;
                const std::string &toast = m_cachedToast;
                const double toastAge = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_cachedToastTime).count();

                const RoomRow *myRoom = nullptr;
                for (const auto &r : snap.rooms)
                {
                    if (r.isMine)
                    {
                        myRoom = &r;
                        break;
                    }
                }
                if (myRoom && myRoom->status == "racing" && m_lastRacingRoomId != myRoom->id)
                {
                    m_lastRacingRoomId = myRoom->id;
                    m_countdownEndTime = now + 3.5;
                    m_countdownTrack = myRoom->track;
                    applyIlinkPeersFromSnapshot(snap);
                    m_inBattleFlow = true;
                    m_open = false;
                    ps2_ilink_net::setOnlineMenuBlockingInput(false);
                }
                else if (!myRoom || myRoom->status != "racing")
                {
                    m_lastRacingRoomId.clear();
                }

                const int sw = GetScreenWidth();
                const int sh = GetScreenHeight();
                const Vector2 mouse = GetMousePosition();
                const bool clicked = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);

                if (!snap.invites.empty())
                {
                    drawGlobalInvitePopup(sw, sh, snap.invites[0], mouse, clicked);
                }

                if (now < m_countdownEndTime)
                {
                    drawCountdownBanner(sw, sh);
                }

                // HUD discreto estilo telemetria GT7 durante a corrida
                if (!m_open && m_inBattleFlow && snap.loggedIn)
                {
                    const std::string carHud = snap.me.carName + (snap.enforceCarLock ? "  •  HOMOLOGADO" : "");
                    const float cw = measureGt3Text(m_fontHud, carHud, 13.0f);
                    const Rectangle pill{16.0f, 14.0f, cw + 74.0f, 28.0f};
                    DrawRectangleRounded(pill, 0.35f, 6, Color{10, 13, 19, 224});
                    DrawRectangleRoundedLinesEx(pill, 0.35f, 6, 1.0f, Color{255, 255, 255, 26});
                    DrawRectangleRounded({pill.x + 6.0f, pill.y + 5.0f, 44.0f, 18.0f}, 0.35f, 4, kGt3Red);
                    drawGt3Text(m_fontHud, "GT ON", pill.x + 12.0f, pill.y + 8.0f, 11.0f, WHITE, false);
                    drawGt3Text(m_fontBody, carHud, pill.x + 58.0f, pill.y + 7.0f, 13.5f, kGt3Silver, false);
                }
                std::string carAlert;
                if (ps2_ilink_net::globalBridge().getRecentCarLockAlert(carAlert))
                {
                    const float aw = std::min<float>(static_cast<float>(sw - 40), measureGt3Text(m_fontHud, carAlert, 15.0f) + 40.0f);
                    const Rectangle ab{(sw - aw) * 0.5f, 50.0f, aw, 42.0f};
                    DrawRectangleRounded(ab, 0.25f, 6, Color{18, 12, 16, 245});
                    DrawRectangleRoundedLinesEx(ab, 0.25f, 6, 1.2f, kGt3Red);
                    DrawRectangleRounded({ab.x, ab.y + 6.0f, 3.0f, ab.height - 12.0f}, 0.5f, 4, kGt3Red);
                    drawGt3Text(m_fontHud, carAlert, ab.x + 18.0f, ab.y + 13.0f, 15.0f, WHITE, false);
                }

                if (m_open)
                {
                    handleTextTyping();
                    handleMenuNavigation(snap);
                    drawGt3NativeScreen(sw, sh, snap, myRoom, mouse, clicked, toast, toastAge);
                }
            }

        private:
            void ensureFontsLoaded()
            {
                if (m_fontsLoaded)
                    return;
                m_fontsLoaded = true;
                std::vector<int> codepoints;
                codepoints.reserve(256);
                for (int cp = 32; cp <= 255; ++cp)
                    codepoints.push_back(cp);
                // Simbolos tipograficos modernos (travessao, bullet, grau, setas, estrela)
                for (int extra : {0x2013, 0x2014, 0x2022, 0x2190, 0x2192, 0x25CF, 0x2605})
                    codepoints.push_back(extra);

                auto loadCrisp = [&](const char *path, const char *fallbackPath, int size) -> Font
                {
                    const char *chosen = FileExists(path) ? path : (FileExists(fallbackPath) ? fallbackPath : nullptr);
                    if (chosen)
                    {
                        Font f = LoadFontEx(chosen, size, codepoints.data(), static_cast<int>(codepoints.size()));
                        if (f.texture.id != 0u)
                        {
                            // Bilinear sem mipmaps evita sangramento entre glifos e mantem texto cristalino em 11px..28px
                            SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
                            return f;
                        }
                    }
                    return GetFontDefault();
                };

                // Fontes estaticas nativas em resolucao calibrada (sem variable-font fina nem mipmap blur)
                m_fontDisplay = loadCrisp("C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf", 34);
                m_fontItalic = loadCrisp("C:/Windows/Fonts/seguisb.ttf", "C:/Windows/Fonts/segoeuib.ttf", 28);
                m_fontHud = loadCrisp("C:/Windows/Fonts/seguisb.ttf", "C:/Windows/Fonts/segoeui.ttf", 22);
                m_fontBody = loadCrisp("C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/seguisb.ttf", 20);
            }

            void drawGt3Text(const Font &font,
                             const std::string &text,
                             float x,
                             float y,
                             float fontSize,
                             Color color,
                             bool shadow = false,
                             float extraTracking = 0.0f) const
            {
                const float rx = std::round(x);
                const float ry = std::round(y);
                const float spacing = fontSize * 0.014f + extraTracking;
                if (shadow)
                {
                    DrawTextEx(font, text.c_str(), {rx + 1.0f, ry + 1.0f}, fontSize, spacing, Color{0, 0, 0, 120});
                }
                DrawTextEx(font, text.c_str(), {rx, ry}, fontSize, spacing, color);
            }

            float measureGt3Text(const Font &font, const std::string &text, float fontSize, float extraTracking = 0.0f) const
            {
                return MeasureTextEx(font, text.c_str(), fontSize, fontSize * 0.014f + extraTracking).x;
            }

            void parseServerSpec(const std::string &spec)
            {
                const size_t colon = spec.rfind(':');
                if (colon != std::string::npos)
                {
                    m_serverHost = spec.substr(0, colon);
                    m_serverPort = static_cast<uint16_t>(std::atoi(spec.c_str() + colon + 1));
                }
                else
                {
                    m_serverHost = spec;
                    m_serverPort = 8765u;
                }
                if (m_serverHost.empty()) m_serverHost = "127.0.0.1";
                if (m_serverPort == 0u) m_serverPort = 8765u;
            }

            void startWorker()
            {
                m_running = true;
                m_worker = std::thread([this]() { workerLoop(); });
            }

            void enqueueJob(const std::string &method,
                            const std::string &path,
                            const std::string &jsonBody,
                            bool isAuth = false)
            {
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_jobs.push_back(PendingJob{method, path, jsonBody, isAuth});
                }
                m_cv.notify_one();
            }

            void setToast(const std::string &msg)
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                m_toast = msg;
                m_toastTime = std::chrono::steady_clock::now();
                m_snapshotVersion.fetch_add(1u, std::memory_order_release);
            }

            void applyIlinkPeersFromSnapshot(const Snapshot &snap)
            {
                if (snap.ilinkLocalPort == 0u)
                    return;
                const std::string sig = std::to_string(snap.ilinkLocalPort) + "|" + snap.ilinkPeersCsv;
                if (sig == m_lastAppliedIlinkSig)
                    return;
                m_lastAppliedIlinkSig = sig;
                std::vector<std::string> peers;
                std::stringstream ss(snap.ilinkPeersCsv);
                std::string item;
                while (std::getline(ss, item, ','))
                {
                    if (!item.empty())
                        peers.push_back(item);
                }
                if (ps2_ilink_net::globalBridge().updatePeersLive(snap.ilinkLocalPort, peers))
                {
                    setToast("i.LINK conectado na porta " + std::to_string(snap.ilinkLocalPort) + "!");
                }
            }

            void workerLoop()
            {
                auto nextPoll = std::chrono::steady_clock::now();
                while (m_running.load())
                {
                    PendingJob job{};
                    bool hasJob = false;
                    std::string token;
                    {
                        std::unique_lock<std::mutex> lk(m_mutex);
                        if (m_jobs.empty())
                            m_cv.wait_until(lk, nextPoll);
                        if (!m_running.load())
                            break;
                        if (!m_jobs.empty())
                        {
                            job = std::move(m_jobs.front());
                            m_jobs.pop_front();
                            hasJob = true;
                        }
                        token = m_token;
                    }

                    if (hasJob)
                    {
                        int status = 0;
                        std::string resp;
                        const bool ok = ps2_ilink_net::httpRequest(
                            m_serverHost, m_serverPort, job.method, job.path, token, job.jsonBody, status, resp);
                        if (!ok)
                        {
                            setToast("Servidor Online indisponivel (" + m_serverHost + ":" + std::to_string(m_serverPort) + ")");
                            std::lock_guard<std::mutex> lk(m_mutex);
                            m_snapshot.serverReachable = false;
                        }
                        else if (job.isAuth)
                        {
                            auto parts = splitPipe(resp);
                            if (parts.size() >= 3 && parts[0] == "OK")
                            {
                                {
                                    std::lock_guard<std::mutex> lk(m_mutex);
                                    m_token = parts[1];
                                    m_snapshot.loggedIn = true;
                                    m_snapshot.serverReachable = true;
                                }
                                std::string msg = "Bem-vindo, " + parts[2] + "!";
                                if (parts.size() >= 4 && !parts[3].empty())
                                    msg += " (Codigo: " + parts[3] + ")";
                                setToast(msg);
                                pollStateNow();
                            }
                            else
                            {
                                setToast(parts.size() >= 2 ? parts[1] : "Erro de autenticacao");
                            }
                        }
                        else
                        {
                            auto parts = splitPipe(resp);
                            if (parts.size() >= 2)
                                setToast(parts[1]);
                            pollStateNow();
                        }
                        const int pollMs = m_inRaceAtomic.load(std::memory_order_relaxed) ? 5000 : 1500;
                        nextPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(pollMs);
                    }
                    else if (std::chrono::steady_clock::now() >= nextPoll)
                    {
                        pollStateNow();
                        const int pollMs = m_inRaceAtomic.load(std::memory_order_relaxed) ? 5000 : 1500;
                        nextPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(pollMs);
                    }
                }
            }

            void pollStateNow()
            {
                std::string token;
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    token = m_token;
                }
                int status = 0;
                std::string body;
                if (token.empty())
                {
                    const bool ok = ps2_ilink_net::httpRequest(
                        m_serverHost, m_serverPort, "GET", "/api/meta", "", "", status, body);
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_snapshot.serverReachable = ok && status == 200;
                    m_snapshotVersion.fetch_add(1u, std::memory_order_release);
                    return;
                }

                const bool ok = ps2_ilink_net::httpRequest(
                    m_serverHost, m_serverPort, "GET", "/api/native/state", token, "", status, body);
                if (!ok)
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_snapshot.serverReachable = false;
                    m_snapshotVersion.fetch_add(1u, std::memory_order_release);
                    return;
                }
                if (status == 401)
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_token.clear();
                    m_snapshot = Snapshot{};
                    m_snapshot.serverReachable = true;
                    m_snapshotVersion.fetch_add(1u, std::memory_order_release);
                    return;
                }
                if (status != 200)
                    return;

                Snapshot parsed{};
                parsed.serverReachable = true;
                parsed.loggedIn = true;
                std::istringstream iss(body);
                std::string line;
                while (std::getline(iss, line))
                {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.empty()) continue;
                    auto f = splitPipe(line);
                    if (f.empty()) continue;
                    if (f[0] == "ME" && f.size() >= 10)
                    {
                        parsed.me.id = f[1];
                        parsed.me.username = f[2];
                        parsed.me.driverName = f[3];
                        parsed.me.credits = std::atoi(f[4].c_str());
                        parsed.me.level = std::atoi(f[5].c_str());
                        parsed.me.wins = std::atoi(f[6].c_str());
                        parsed.me.races = std::atoi(f[7].c_str());
                        parsed.me.carName = f[8];
                        parsed.me.carId = f[9];
                    }
                    else if (f[0] == "ME_EXT" && f.size() >= 11)
                    {
                        parsed.me.avatar = f[1];
                        parsed.me.division = f[2];
                        parsed.me.skillRating = std::atoi(f[3].c_str());
                        parsed.me.seasonPoints = std::atoi(f[4].c_str());
                        parsed.me.podiums = std::atoi(f[5].c_str());
                        parsed.me.losses = std::atoi(f[6].c_str());
                        parsed.me.winRate = f[7];
                        parsed.me.reputation = std::atoi(f[8].c_str());
                        parsed.me.playTimeSeconds = std::atoi(f[9].c_str());
                        parsed.me.friendsOnline = std::atoi(f[10].c_str());
                    }
                    else if (f[0] == "PLAYER" && f.size() >= 8)
                    {
                        parsed.players.push_back({f[1], f[2], f[3] == "1", std::atoi(f[4].c_str()), std::atoi(f[5].c_str()), std::atoi(f[6].c_str()), f[7]});
                    }
                    else if (f[0] == "FRIEND" && f.size() >= 7)
                    {
                        parsed.friends.push_back({f[1], f[2], f[3], f[4] == "1", std::atoi(f[5].c_str()), f[6]});
                    }
                    else if (f[0] == "ROOM" && f.size() >= 12)
                    {
                        RoomRow rr{};
                        rr.id = f[1];
                        rr.code = f[2];
                        rr.name = f[3];
                        rr.track = f[4];
                        rr.laps = std::atoi(f[5].c_str());
                        rr.count = std::atoi(f[6].c_str());
                        rr.maxPlayers = std::atoi(f[7].c_str());
                        rr.isPrivate = (f[8] == "1");
                        rr.status = f[9];
                        rr.hostId = f[10];
                        rr.isMine = (f[11] == "1");
                        parsed.rooms.push_back(std::move(rr));
                    }
                    else if (f[0] == "ROOM_EXT" && f.size() >= 14)
                    {
                        for (auto &rr : parsed.rooms)
                        {
                            if (rr.id == f[1])
                            {
                                rr.entryFee = std::atoi(f[2].c_str());
                                rr.prizePool = std::atoi(f[3].c_str());
                                rr.startType = f[4];
                                rr.collisions = (f[5] == "1");
                                rr.hpLimit = std::atoi(f[6].c_str());
                                rr.penaltyMode = f[7];
                                rr.allowSpectators = (f[8] == "1");
                                rr.hasPassword = (f[9] == "1");
                                rr.payoutP1 = std::atoi(f[10].c_str());
                                rr.payoutP2 = std::atoi(f[11].c_str());
                                rr.payoutP3 = std::atoi(f[12].c_str());
                                rr.rematchCount = std::atoi(f[13].c_str());
                                break;
                            }
                        }
                    }
                    else if (f[0] == "MEMBER" && f.size() >= 8)
                    {
                        parsed.members.push_back({f[1], f[2], f[3] == "1", f[4] == "1", f[5], std::atoi(f[6].c_str()), f[7]});
                    }
                    else if (f[0] == "CHAT" && f.size() >= 4)
                    {
                        parsed.chat.push_back({f[1] == "1", f[2], f[3]});
                    }
                    else if (f[0] == "INVITE" && f.size() >= 7)
                    {
                        parsed.invites.push_back({f[1], f[2], f[3], f[4], f[5], std::atoi(f[6].c_str())});
                    }
                    else if (f[0] == "SHOP" && f.size() >= 8)
                    {
                        parsed.shop.push_back({f[1], f[2], f[3], f[4], std::atoi(f[5].c_str()), std::atoi(f[6].c_str()), f[7] == "1"});
                    }
                    else if (f[0] == "SHOPITEM" && f.size() >= 7)
                    {
                        parsed.shopItems.push_back({f[1], f[2], f[3], std::atoi(f[4].c_str()), f[5], f[6] == "1"});
                    }
                    else if (f[0] == "INV" && f.size() >= 5)
                    {
                        parsed.inventory.push_back({f[1], f[2], f[3], f[4]});
                    }
                    else if (f[0] == "GARAGE" && f.size() >= 6)
                    {
                        parsed.garage.push_back({f[1], f[2], f[3], std::atoi(f[4].c_str()), f[5] == "1"});
                    }
                    else if (f[0] == "RANK" && f.size() >= 9)
                    {
                        parsed.rankings.push_back({std::atoi(f[1].c_str()), f[2], f[3] == "1", std::atoi(f[4].c_str()), std::atoi(f[5].c_str()), std::atoi(f[6].c_str()), std::atoi(f[7].c_str()), f[8]});
                    }
                    else if (f[0] == "RANK_SKILL" && f.size() >= 10)
                    {
                        parsed.skillRankings.push_back({std::atoi(f[1].c_str()), f[2], f[3] == "1", std::atoi(f[4].c_str()), std::atoi(f[5].c_str()), f[6], std::atoi(f[7].c_str()), std::atoi(f[8].c_str()), std::atoi(f[9].c_str())});
                    }
                    else if (f[0] == "TOURN" && f.size() >= 11)
                    {
                        parsed.tournaments.push_back({f[1], f[2], std::atoi(f[3].c_str()), std::atoi(f[4].c_str()), std::atoi(f[5].c_str()), std::atoi(f[6].c_str()), f[7], std::atoi(f[8].c_str()), f[9] == "1", f[10]});
                    }
                    else if (f[0] == "HIST" && f.size() >= 6)
                    {
                        parsed.history.push_back({f[1], std::atoi(f[2].c_str()), f[3], std::atoi(f[4].c_str()), std::atoi(f[5].c_str())});
                    }
                    else if (f[0] == "ACHV" && f.size() >= 3)
                    {
                        parsed.achievements.push_back({f[1], f[2]});
                    }
                    else if (f[0] == "PM" && f.size() >= 4)
                    {
                        parsed.privateMsgs.push_back({f[1], f[2], f[3]});
                    }
                    else if (f[0] == "ILINK" && f.size() >= 3)
                    {
                        parsed.ilinkLocalPort = static_cast<uint16_t>(std::atoi(f[1].c_str()));
                        parsed.ilinkPeersCsv = f[2];
                    }
                    else if (f[0] == "CARPOLICY" && f.size() >= 3)
                    {
                        parsed.enforceCarLock = (f[1] == "1");
                        std::stringstream ss(f[2]);
                        std::string item;
                        while (std::getline(ss, item, ','))
                        {
                            if (!item.empty())
                            {
                                parsed.allowedCarCodes.push_back(std::strtoull(item.c_str(), nullptr, 0));
                            }
                        }
                    }
                }

                ps2_ilink_net::globalBridge().setOnlineCarPolicy(
                    parsed.me.carName, parsed.allowedCarCodes, parsed.enforceCarLock);

                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_snapshot = std::move(parsed);
                    m_snapshotVersion.fetch_add(1u, std::memory_order_release);
                }
            }

            // ----------------------------------------------------------
            // Controles estilo GT3 (D-Pad/Setas + L1/R1 + X/Enter + Bola/Esc)
            // ----------------------------------------------------------

            static bool navLeft()
            {
                return IsKeyPressed(KEY_Q) || IsKeyPressed(KEY_LEFT) ||
                       (IsGamepadAvailable(0) && (IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_TRIGGER_1) ||
                                                  IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_FACE_LEFT)));
            }
            static bool navRight()
            {
                return IsKeyPressed(KEY_E) || IsKeyPressed(KEY_RIGHT) ||
                       (IsGamepadAvailable(0) && (IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_TRIGGER_1) ||
                                                  IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_FACE_RIGHT)));
            }
            static bool navUp()
            {
                return IsKeyPressed(KEY_UP) ||
                       (IsGamepadAvailable(0) && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_FACE_UP));
            }
            static bool navDown()
            {
                return IsKeyPressed(KEY_DOWN) ||
                       (IsGamepadAvailable(0) && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_FACE_DOWN));
            }
            static bool navConfirm()
            {
                return IsKeyPressed(KEY_ENTER) ||
                       (IsGamepadAvailable(0) && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_FACE_DOWN));
            }
            static bool navBack()
            {
                return IsKeyPressed(KEY_ESCAPE) ||
                       (IsGamepadAvailable(0) && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT));
            }

            void closeToGame()
            {
                m_open = false;
                m_reopenCooldownUntil = GetTime() + 2.0;
                m_inBattleFlow = true;
                ps2_ilink_net::setOnlineMenuBlockingInput(false);
            }

            void handleMenuNavigation(const Snapshot &snap)
            {
                if (m_focusField != 0)
                {
                    if (IsKeyPressed(KEY_ESCAPE))
                        m_focusField = 0;
                    return;
                }
                if (navBack())
                {
                    closeToGame();
                    return;
                }
                if (!snap.loggedIn)
                {
                    if (navConfirm() && snap.serverReachable)
                        enqueueJob("POST", "/api/native/auth", "{\"op\":\"guest\"}", true);
                    return;
                }

                const bool prevTabKey = navLeft() || IsKeyPressed(KEY_Q) ||
                                        (IsGamepadAvailable(0) && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_TRIGGER_1));
                const bool nextTabKey = navRight() || IsKeyPressed(KEY_E) ||
                                        (IsGamepadAvailable(0) && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_TRIGGER_1));
                if (prevTabKey)
                {
                    switchTab((m_tab + 7) % 8);
                }
                else if (nextTabKey)
                {
                    switchTab((m_tab + 1) % 8);
                }

                const float wheel = GetMouseWheelMove();
                if (wheel > 0.1f)
                    m_scroll = std::max(0, m_scroll - 2);
                else if (wheel < -0.1f)
                    m_scroll += 2;

                int listCount = 0;
                if (m_tab == 1) listCount = static_cast<int>(snap.rooms.size());
                else if (m_tab == 2) listCount = (m_shopFilter == 3) ? static_cast<int>(snap.shopItems.size()) : static_cast<int>(snap.shop.size());
                else if (m_tab == 3) listCount = static_cast<int>(snap.garage.size());
                else if (m_tab == 4) listCount = static_cast<int>(snap.tournaments.size());
                else if (m_tab == 5) listCount = m_socialSubTab == 0 ? static_cast<int>(snap.friends.size()) : static_cast<int>(snap.players.size());
                else if (m_tab == 6) listCount = m_rankBySkill ? static_cast<int>(snap.skillRankings.size()) : static_cast<int>(snap.rankings.size());

                if (listCount > 0)
                {
                    if (navUp()) m_selIndex = std::max(0, m_selIndex - 1);
                    if (navDown()) m_selIndex = std::min(listCount - 1, m_selIndex + 1);
                    m_scroll = std::min(m_scroll, std::max(0, listCount - 1));
                }
                else
                {
                    m_scroll = 0;
                }
            }

            void switchTab(int newTab)
            {
                if (newTab != m_tab)
                {
                    m_tab = newTab;
                    m_selIndex = 0;
                    m_scroll = 0;
                    m_tabAnim = 0.0f;
                    m_carYawVel = 36.0f;
                }
            }

            // ----------------------------------------------------------
            // Motor 3D de Showroom (Carros 3D Esculpidos + Iluminacao Studio)
            // ----------------------------------------------------------
            enum class CarBodyStyle
            {
                Roadster,
                Hatch,
                Coupe,
                Rally,
                GT,
                Supercar,
                JGTC,
                PikesPeak,
                Formula
            };

            struct CarVisualSpec
            {
                Color primary{220, 38, 38, 255};
                Color secondary{24, 28, 40, 255};
                Color stripe{0, 0, 0, 0};
                Color rimColor{218, 226, 240, 255};
                CarBodyStyle style = CarBodyStyle::Coupe;
                bool hasBigWing = false;
                bool hasTwoToneBottom = false;
                bool hasTwinStripes = false;
                bool hasHoodScoop = false;
                bool hasCarbonHood = false;
                bool hasQuadTailLights = false;
            };

            static CarVisualSpec carVisualFor(const std::string &carId, const std::string &category)
            {
                CarVisualSpec s{};
                if (carId == "mazda_mx5_1800")
                {
                    s.primary = Color{226, 36, 48, 255};
                    s.style = CarBodyStyle::Roadster;
                    s.rimColor = Color{226, 232, 240, 255};
                }
                else if (carId == "toyota_sprinter_trueno")
                {
                    s.primary = Color{240, 244, 248, 255};
                    s.secondary = Color{22, 24, 30, 255};
                    s.style = CarBodyStyle::Coupe;
                    s.hasTwoToneBottom = true;
                    s.rimColor = Color{42, 46, 56, 255};
                }
                else if (carId == "honda_civic_type_r")
                {
                    s.primary = Color{250, 212, 34, 255};
                    s.secondary = Color{220, 28, 40, 255};
                    s.style = CarBodyStyle::Hatch;
                    s.rimColor = Color{242, 246, 250, 255};
                }
                else if (carId == "nissan_silvia_s15")
                {
                    s.primary = Color{48, 178, 244, 255};
                    s.style = CarBodyStyle::Coupe;
                    s.hasBigWing = true;
                    s.rimColor = Color{224, 232, 244, 255};
                }
                else if (carId == "subaru_impreza_wrx_sti")
                {
                    s.primary = Color{24, 86, 224, 255};
                    s.style = CarBodyStyle::Rally;
                    s.hasBigWing = true;
                    s.hasHoodScoop = true;
                    s.rimColor = Color{234, 184, 36, 255};
                }
                else if (carId == "mitsubishi_lancer_evo6")
                {
                    s.primary = Color{218, 28, 36, 255};
                    s.style = CarBodyStyle::Rally;
                    s.hasBigWing = true;
                    s.hasHoodScoop = true;
                    s.rimColor = Color{238, 242, 248, 255};
                }
                else if (carId == "mazda_rx7_fd3s")
                {
                    s.primary = Color{248, 204, 24, 255};
                    s.style = CarBodyStyle::Coupe;
                    s.hasBigWing = true;
                    s.rimColor = Color{208, 216, 230, 255};
                }
                else if (carId == "toyota_supra_rz")
                {
                    s.primary = Color{246, 114, 22, 255};
                    s.style = CarBodyStyle::Coupe;
                    s.hasBigWing = true;
                    s.rimColor = Color{226, 234, 244, 255};
                }
                else if (carId == "nissan_skyline_r34_gtr")
                {
                    s.primary = Color{28, 92, 228, 255};
                    s.style = CarBodyStyle::GT;
                    s.hasBigWing = true;
                    s.hasQuadTailLights = true;
                    s.rimColor = Color{210, 184, 120, 255};
                }
                else if (carId == "honda_nsx_type_s_zero")
                {
                    s.primary = Color{248, 134, 38, 255};
                    s.secondary = Color{18, 22, 32, 255};
                    s.style = CarBodyStyle::Supercar;
                    s.hasBigWing = true;
                    s.rimColor = Color{220, 228, 238, 255};
                }
                else if (carId == "dodge_viper_gts")
                {
                    s.primary = Color{26, 68, 198, 255};
                    s.stripe = Color{244, 248, 255, 255};
                    s.style = CarBodyStyle::Supercar;
                    s.hasTwinStripes = true;
                    s.rimColor = Color{232, 238, 248, 255};
                }
                else if (carId == "chevrolet_corvette_z06")
                {
                    s.primary = Color{196, 24, 34, 255};
                    s.style = CarBodyStyle::Supercar;
                    s.hasQuadTailLights = true;
                    s.rimColor = Color{216, 224, 236, 255};
                }
                else if (carId == "toyota_castrol_toms_supra")
                {
                    s.primary = Color{242, 246, 250, 255};
                    s.secondary = Color{22, 168, 78, 255};
                    s.stripe = Color{226, 28, 42, 255};
                    s.style = CarBodyStyle::JGTC;
                    s.hasBigWing = true;
                    s.hasTwinStripes = true;
                    s.rimColor = Color{244, 248, 252, 255};
                }
                else if (carId == "nissan_pennzoil_nismo_gtr")
                {
                    s.primary = Color{244, 196, 18, 255};
                    s.secondary = Color{22, 24, 30, 255};
                    s.stripe = Color{224, 28, 36, 255};
                    s.style = CarBodyStyle::JGTC;
                    s.hasBigWing = true;
                    s.hasTwoToneBottom = true;
                    s.hasQuadTailLights = true;
                    s.rimColor = Color{36, 40, 50, 255};
                }
                else if (carId == "suzuki_escudo_pikes_peak")
                {
                    s.primary = Color{224, 24, 34, 255};
                    s.secondary = Color{245, 248, 252, 255};
                    s.stripe = Color{250, 204, 21, 255};
                    s.style = CarBodyStyle::PikesPeak;
                    s.hasBigWing = true;
                    s.rimColor = Color{240, 244, 248, 255};
                }
                else if (carId == "polyphony_f094_s")
                {
                    s.primary = Color{18, 158, 236, 255};
                    s.secondary = Color{242, 246, 252, 255};
                    s.stripe = Color{226, 28, 44, 255};
                    s.style = CarBodyStyle::Formula;
                    s.hasBigWing = true;
                    s.rimColor = Color{42, 48, 60, 255};
                }
                else if (category.find("Rally") != std::string::npos)
                {
                    s.primary = Color{32, 92, 224, 255};
                    s.style = CarBodyStyle::Rally;
                    s.hasBigWing = true;
                }
                else if (category.find("Super") != std::string::npos)
                {
                    s.primary = Color{226, 38, 48, 255};
                    s.style = CarBodyStyle::Supercar;
                }
                return s;
            }

            static Color shadeFace(Color base, float nx, float ny, float nz, float yawRad, bool metallic = true)
            {
                const float cs = std::cos(yawRad);
                const float sn = std::sin(yawRad);
                const float wnx = nx * cs + nz * sn;
                const float wny = ny;
                const float wnz = -nx * sn + nz * cs;

                // Luz principal studio (acima-frente-direita) + rim light azul frio (tras-esquerda)
                const float keyDot = std::max(0.0f, wnx * 0.42f + wny * 0.80f + wnz * 0.42f);
                const float rimDot = std::max(0.0f, -wnx * 0.65f + wny * 0.35f - wnz * 0.67f);
                const float spec = metallic ? std::pow(std::max(0.0f, wnx * 0.25f + wny * 0.90f + wnz * 0.36f), 10.0f) * 54.0f : 0.0f;
                const float lum = 0.34f + keyDot * 0.72f;
                const int r = std::clamp(static_cast<int>(base.r * lum + rimDot * 22.0f + spec), 0, 255);
                const int g = std::clamp(static_cast<int>(base.g * lum + rimDot * 34.0f + spec), 0, 255);
                const int b = std::clamp(static_cast<int>(base.b * lum + rimDot * 62.0f + spec), 0, 255);
                return Color{static_cast<unsigned char>(r), static_cast<unsigned char>(g), static_cast<unsigned char>(b), base.a};
            }

            static void drawShadedQuad(Vector3 a, Vector3 b, Vector3 c, Vector3 d, Color col)
            {
                rlColor4ub(col.r, col.g, col.b, col.a);
                rlVertex3f(a.x, a.y, a.z);
                rlVertex3f(b.x, b.y, b.z);
                rlVertex3f(c.x, c.y, c.z);
                rlVertex3f(a.x, a.y, a.z);
                rlVertex3f(c.x, c.y, c.z);
                rlVertex3f(d.x, d.y, d.z);
            }

            static void drawShadedPrism(float cx, float cy, float cz,
                                        float wBot, float wTop,
                                        float lBotF, float lBotB,
                                        float lTopF, float lTopB,
                                        float h, Color base, float yawRad, bool metallic = true)
            {
                const float hbF = cz + lBotF;
                const float hbB = cz - lBotB;
                const float htF = cz + lTopF;
                const float htB = cz - lTopB;
                const float yb = cy;
                const float yt = cy + h;
                const float wb = wBot * 0.5f;
                const float wt = wTop * 0.5f;

                const Vector3 bfl{cx - wb, yb, hbF};
                const Vector3 bfr{cx + wb, yb, hbF};
                const Vector3 bbl{cx - wb, yb, hbB};
                const Vector3 bbr{cx + wb, yb, hbB};
                const Vector3 tfl{cx - wt, yt, htF};
                const Vector3 tfr{cx + wt, yt, htF};
                const Vector3 tbl{cx - wt, yt, htB};
                const Vector3 tbr{cx + wt, yt, htB};

                rlBegin(RL_TRIANGLES);
                // Top
                drawShadedQuad(tfl, tfr, tbr, tbl, shadeFace(base, 0.0f, 1.0f, 0.0f, yawRad, metallic));
                // Bottom
                drawShadedQuad(bbl, bbr, bfr, bfl, shadeFace(base, 0.0f, -1.0f, 0.0f, yawRad, false));
                // Front
                {
                    const float dy = h;
                    const float dz = hbF - htF;
                    const float inv = 1.0f / std::max(0.001f, std::hypot(dy, dz));
                    drawShadedQuad(bfl, bfr, tfr, tfl, shadeFace(base, 0.0f, dz * inv, dy * inv, yawRad, metallic));
                }
                // Back
                {
                    const float dy = h;
                    const float dz = htB - hbB;
                    const float inv = 1.0f / std::max(0.001f, std::hypot(dy, dz));
                    drawShadedQuad(bbr, bbl, tbl, tbr, shadeFace(base, 0.0f, dz * inv, -dy * inv, yawRad, metallic));
                }
                // Left
                {
                    const float dx = wb - wt;
                    const float dy = h;
                    const float inv = 1.0f / std::max(0.001f, std::hypot(dx, dy));
                    drawShadedQuad(bbl, bfl, tfl, tbl, shadeFace(base, -dy * inv, dx * inv, 0.0f, yawRad, metallic));
                }
                // Right
                {
                    const float dx = wb - wt;
                    const float dy = h;
                    const float inv = 1.0f / std::max(0.001f, std::hypot(dx, dy));
                    drawShadedQuad(bfr, bbr, tbr, tfr, shadeFace(base, dy * inv, dx * inv, 0.0f, yawRad, metallic));
                }
                rlEnd();
            }

            static void drawShadedBox(float cx, float cy, float cz, float w, float h, float l, Color base, float yawRad, bool metallic = true)
            {
                drawShadedPrism(cx, cy - h * 0.5f, cz, w, w, l * 0.5f, l * 0.5f, l * 0.5f, l * 0.5f, h, base, yawRad, metallic);
            }

            static void drawCarWheel3D(float x, float y, float z, float radius, float width, Color rimColor, float yawRad)
            {
                const float side = (x >= 0.0f) ? 1.0f : -1.0f;
                const Vector3 pIn{x - side * width * 0.5f, y, z};
                const Vector3 pOut{x + side * width * 0.5f, y, z};
                // Pneu de borracha
                DrawCylinderEx(pIn, pOut, radius, radius, 18, Color{18, 20, 26, 255});
                // Parede interna escura
                const Vector3 rimIn{x + side * width * 0.42f, y, z};
                const Vector3 rimOut{x + side * (width * 0.52f), y, z};
                DrawCylinderEx(rimIn, rimOut, radius * 0.66f, radius * 0.64f, 16, shadeFace(rimColor, side, 0.2f, 0.0f, yawRad, true));
                // Disco de freio + cubo central
                const Vector3 hubIn{x + side * (width * 0.48f), y, z};
                const Vector3 hubOut{x + side * (width * 0.55f), y, z};
                DrawCylinderEx(hubIn, hubOut, radius * 0.22f, radius * 0.18f, 12, Color{225, 36, 48, 255});
                // Raios da roda
                for (int sp = 0; sp < 5; ++sp)
                {
                    const float a = static_cast<float>(sp) * 1.256637f;
                    const Vector3 p0{x + side * (width * 0.53f), y, z};
                    const Vector3 p1{x + side * (width * 0.53f), y + std::sin(a) * radius * 0.58f, z + std::cos(a) * radius * 0.58f};
                    DrawLine3D(p0, p1, Color{34, 40, 54, 255});
                }
            }

            struct Gt3BatchGpu
            {
                Mesh mesh{};
                int texIdx = -1;
                uint8_t passType = 0;    // 0 = Opaco (ABE=0), 1 = Alpha Blend (ABE=1, ALPHA=0x0044)
                uint8_t litMode = 1;     // 0 = Pre-lit interior/grades (b8=0), 1 = Pintura/verniz normal-lit (b8=1), 2 = Pneu/freio
                uint8_t alphaCutout = 0; // 1 = Recorte alpha real (ATE=1)
            };

            struct LoadedGt3CarModel
            {
                bool attempted = false;
                bool loaded = false;
                std::vector<Texture2D> textures;
                std::vector<Gt3BatchGpu> batches;
                Material sharedMat{};
                bool hasMat = false;
            };

            void ensureCarLitShader()
            {
                if (m_carLitShaderAttempted)
                    return;
                m_carLitShaderAttempted = true;
                static const char *kVert = R"GLSL(
#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec3 vertexNormal;
in vec4 vertexColor;

uniform mat4 mvp;
uniform mat4 matModel;
uniform vec4 uBatchParams;

out vec2 fragTexCoord;
out vec3 fragNormal;
out vec3 fragWorldPos;
out vec4 fragColor;

void main()
{
    fragTexCoord = vertexTexCoord;
    fragColor = vertexColor;
    fragWorldPos = (matModel * vec4(vertexPosition, 1.0)).xyz;
    fragNormal = normalize(mat3(matModel) * vertexNormal);
    vec4 clipPos = mvp * vec4(vertexPosition, 1.0);
    // Leve vies de profundidade para vidros/lentes/decalques coplanares (Passe 1 ABE=1)
    if (uBatchParams.x > 0.5)
        clipPos.z -= 0.00035 * clipPos.w;
    gl_Position = clipPos;
}
)GLSL";
                static const char *kFrag = R"GLSL(
#version 330
in vec2 fragTexCoord;
in vec3 fragNormal;
in vec3 fragWorldPos;
in vec4 fragColor;

uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec3 uViewPos;
uniform float uReflPass;
uniform vec4 uBatchParams; // x = passType, y = litMode, z = alphaCutout, w = hasTex

out vec4 finalColor;

// Ambiente procedural estilo concessionaria Gran Turismo (softboxes de teto + horizonte cromado)
vec3 sampleGtShowroomEnv(vec3 R)
{
    float up = clamp(R.y, -1.0, 1.0);
    vec3 sky = mix(vec3(0.05, 0.08, 0.16), vec3(0.22, 0.34, 0.58), smoothstep(-0.15, 0.85, up));
    float horizon = exp(-abs(up - 0.08) * 14.0);
    sky += vec3(0.45, 0.54, 0.72) * horizon * 0.55;
    float strip1 = smoothstep(0.55, 0.72, up) * exp(-pow((R.x - 0.32) * 2.6, 2.0));
    float strip2 = smoothstep(0.48, 0.68, up) * exp(-pow((R.x + 0.38) * 2.8, 2.0));
    sky += vec3(1.15, 1.10, 1.02) * strip1 * 0.85;
    sky += vec3(0.75, 0.90, 1.15) * strip2 * 0.65;
    return sky;
}

void main()
{
    bool isBlendPass = (uBatchParams.x > 0.5);
    int litMode = int(uBatchParams.y + 0.5);
    bool useCutout = (uBatchParams.z > 0.5);
    bool hasTex = (uBatchParams.w > 0.5);

    vec4 texC = hasTex ? texture(texture0, fragTexCoord) : vec4(1.0);
    if (!isBlendPass)
    {
        if (useCutout && hasTex && texC.a < 0.04)
            discard;
    }
    else
    {
        if (texC.a < 0.015)
            discard;
    }

    if (uReflPass > 0.5)
    {
        if (fragWorldPos.y > 0.01 || length(fragWorldPos.xz) > 2.34)
            discard;
    }

    vec3 V = normalize(uViewPos - fragWorldPos);
    vec3 N = normalize(fragNormal);
    float ndotvSigned = dot(N, V);

    // Forro interno de teto/carroceria voltado para dentro da cabine nao deve refletir o sol externo
    bool isInteriorBack = (litMode == 1 && !isBlendPass && ndotvSigned < -0.12);
    if (!isInteriorBack && ndotvSigned < -0.15)
        N = -N;

    vec3 baseAlb = (litMode == 1) ? texC.rgb : (texC.rgb * fragColor.rgb);

    vec3 finalRgb;
    if (isInteriorBack)
    {
        finalRgb = baseAlb * 0.08;
    }
    else
    {
        float gloss = 0.16;
        if (isBlendPass)
            gloss = 0.90;
        else if (litMode == 1)
            gloss = clamp(texC.a, 0.14, 0.95);
        else if (litMode == 2)
            gloss = 0.12;
        float gloss2 = gloss * gloss;

        vec3 L1 = normalize(vec3(0.42, 0.88, 0.52));
        vec3 L2 = normalize(vec3(-0.72, 0.38, -0.58));
        vec3 L3 = normalize(vec3(0.0, 0.25, 0.96));
        float diff1 = max(dot(N, L1), 0.0);
        float diff2 = max(dot(N, L2), 0.0);
        float diff3 = max(dot(N, L3), 0.0);

        float hAbs = abs(fragWorldPos.y);
        float ao = mix(0.72, 1.0, smoothstep(0.02, 0.34, hAbs));

        vec3 H1 = normalize(L1 + V);
        vec3 H2 = normalize(L2 + V);
        float specPow = mix(14.0, 96.0, gloss);
        float spec1 = pow(max(dot(N, H1), 0.0), specPow) * (0.08 + 0.62 * gloss2);
        float spec2 = pow(max(dot(N, H2), 0.0), 32.0) * (0.05 + 0.25 * gloss2);

        float ndotv = max(dot(N, V), 0.0);
        float fresnel = pow(1.0 - ndotv, 3.6) * gloss2;
        vec3 R = reflect(-V, N);
        vec3 envCol = sampleGtShowroomEnv(R);

        vec3 ambient = vec3(0.46, 0.50, 0.56) * ao;
        vec3 baseLit = baseAlb * (ambient
                                + vec3(0.88, 0.86, 0.82) * diff1
                                + vec3(0.22, 0.32, 0.50) * diff2
                                + vec3(0.14, 0.16, 0.20) * diff3);

        vec3 clearcoat = envCol * (0.05 * gloss2 + 0.38 * fresnel)
                       + vec3(1.0, 0.98, 0.95) * spec1
                       + vec3(0.60, 0.78, 1.0) * spec2;

        finalRgb = clamp(baseLit + clearcoat, 0.0, 1.0);
    }

    float outAlpha = isBlendPass ? (texC.a * colDiffuse.a) : colDiffuse.a;
    if (uReflPass > 0.5)
    {
        float distFade = exp(fragWorldPos.y * 2.35);
        float edgeFade = 1.0 - smoothstep(1.85, 2.34, length(fragWorldPos.xz));
        outAlpha *= distFade * edgeFade;
        finalRgb *= 0.82;
    }
    finalColor = vec4(finalRgb, outAlpha);
}
)GLSL";
                m_carLitShader = LoadShaderFromMemory(kVert, kFrag);
                if (IsShaderValid(m_carLitShader))
                {
                    m_carLitShaderReady = true;
                    m_carLitViewPosLoc = GetShaderLocation(m_carLitShader, "uViewPos");
                    m_carLitReflPassLoc = GetShaderLocation(m_carLitShader, "uReflPass");
                    m_carLitBatchParamsLoc = GetShaderLocation(m_carLitShader, "uBatchParams");
                }
                if (m_carWhiteTex.id == 0u)
                {
                    Image wImg = GenImageColor(1, 1, WHITE);
                    m_carWhiteTex = LoadTextureFromImage(wImg);
                    UnloadImage(wImg);
                }
            }

            std::filesystem::path resolveCarros3dDir()
            {
                if (m_carros3dDirResolved)
                    return m_carros3dDir;
                m_carros3dDirResolved = true;

                std::error_code ec;
                std::vector<std::filesystem::path> roots;
#if defined(_WIN32)
                wchar_t modBuf[4096]{};
                const unsigned long modLen = GetModuleFileNameW(nullptr, modBuf, 4096u);
                if (modLen > 0u && modLen < 4096u)
                {
                    std::filesystem::path p = std::filesystem::path(modBuf).parent_path();
                    for (int depth = 0; depth < 5 && !p.empty(); ++depth)
                    {
                        roots.push_back(p);
                        p = p.parent_path();
                    }
                }
#endif
                std::filesystem::path cwd = std::filesystem::current_path(ec);
                for (int depth = 0; depth < 4 && !cwd.empty(); ++depth)
                {
                    roots.push_back(cwd);
                    cwd = cwd.parent_path();
                }

                for (const auto &base : roots)
                {
                    const std::filesystem::path cand1 = base / L"online" / L"carros_3d";
                    if (std::filesystem::is_directory(cand1, ec))
                    {
                        m_carros3dDir = cand1;
                        return m_carros3dDir;
                    }
                    const std::filesystem::path cand2 = base / L"carros_3d";
                    if (std::filesystem::is_directory(cand2, ec))
                    {
                        m_carros3dDir = cand2;
                        return m_carros3dDir;
                    }
                }
                return m_carros3dDir;
            }

            static bool loadGt3ModelBinaryWide(const std::filesystem::path &gt3mPath, LoadedGt3CarModel &out)
            {
                std::ifstream in(gt3mPath, std::ios::binary | std::ios::ate);
                if (!in)
                    return false;
                const std::streamsize sz = in.tellg();
                if (sz < 16 || sz > 64 * 1024 * 1024)
                    return false;
                in.seekg(0, std::ios::beg);
                std::vector<uint8_t> buf(static_cast<size_t>(sz));
                if (!in.read(reinterpret_cast<char *>(buf.data()), sz))
                    return false;

                if (std::memcmp(buf.data(), "GT3M", 4) != 0)
                    return false;

                uint32_t ver = 0, numTex = 0, numBatches = 0;
                std::memcpy(&ver, buf.data() + 4, 4);
                std::memcpy(&numTex, buf.data() + 8, 4);
                std::memcpy(&numBatches, buf.data() + 12, 4);
                if (ver != 1u || numTex > 512u || numBatches == 0u || numBatches > 512u)
                    return false;

                size_t off = 16u;
                out.textures.reserve(numTex);
                for (uint32_t ti = 0; ti < numTex; ++ti)
                {
                    if (off + 8u > buf.size())
                        return false;
                    uint16_t tw = 0, th = 0;
                    std::memcpy(&tw, buf.data() + off, 2);
                    std::memcpy(&th, buf.data() + off + 2u, 2);
                    const uint8_t wrapS = buf[off + 4u];
                    const uint8_t wrapT = buf[off + 5u];
                    off += 8u;

                    const size_t pxBytes = static_cast<size_t>(tw) * static_cast<size_t>(th) * 4u;
                    if (tw == 0u || th == 0u || off + pxBytes > buf.size())
                        return false;

                    Image img{};
                    img.data = const_cast<uint8_t *>(buf.data() + off);
                    img.width = static_cast<int>(tw);
                    img.height = static_cast<int>(th);
                    img.mipmaps = 1;
                    img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;

                    Texture2D tex = LoadTextureFromImage(img);
                    if (tex.id != 0u)
                    {
                        const bool potW = (tw & (tw - 1u)) == 0u;
                        const bool potH = (th & (th - 1u)) == 0u;
                        if (potW && potH && tw >= 4u && th >= 4u)
                        {
                            GenTextureMipmaps(&tex);
                            SetTextureFilter(tex, TEXTURE_FILTER_TRILINEAR);
                        }
                        else
                        {
                            SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
                        }
                        rlTextureParameters(tex.id, RL_TEXTURE_WRAP_S, wrapS ? RL_TEXTURE_WRAP_CLAMP : RL_TEXTURE_WRAP_REPEAT);
                        rlTextureParameters(tex.id, RL_TEXTURE_WRAP_T, wrapT ? RL_TEXTURE_WRAP_CLAMP : RL_TEXTURE_WRAP_REPEAT);
                    }
                    out.textures.push_back(tex);
                    off += pxBytes;
                }

                out.batches.reserve(numBatches);
                for (uint32_t bi = 0; bi < numBatches; ++bi)
                {
                    if (off + 12u > buf.size())
                        break;
                    int32_t gtid = -1;
                    std::memcpy(&gtid, buf.data() + off, 4);
                    const uint8_t passType = buf[off + 4u];
                    const uint8_t litMode = buf[off + 5u];
                    const uint8_t alphaCut = buf[off + 6u];
                    uint32_t nVerts = 0;
                    std::memcpy(&nVerts, buf.data() + off + 8u, 4);
                    off += 12u;

                    const size_t vBytes = static_cast<size_t>(nVerts) * 36u;
                    if (nVerts < 3u || (nVerts % 3u) != 0u || off + vBytes > buf.size())
                    {
                        if (off + vBytes <= buf.size())
                            off += vBytes;
                        else
                            break;
                        continue;
                    }

                    Mesh mesh{};
                    mesh.vertexCount = static_cast<int>(nVerts);
                    mesh.triangleCount = static_cast<int>(nVerts / 3u);
                    mesh.vertices = static_cast<float *>(MemAlloc(static_cast<unsigned int>(nVerts * 3u * sizeof(float))));
                    mesh.normals = static_cast<float *>(MemAlloc(static_cast<unsigned int>(nVerts * 3u * sizeof(float))));
                    mesh.texcoords = static_cast<float *>(MemAlloc(static_cast<unsigned int>(nVerts * 2u * sizeof(float))));
                    mesh.colors = static_cast<unsigned char *>(MemAlloc(static_cast<unsigned int>(nVerts * 4u)));

                    for (uint32_t vi = 0; vi < nVerts; ++vi)
                    {
                        const uint8_t *vp = buf.data() + off + static_cast<size_t>(vi) * 36u;
                        std::memcpy(&mesh.vertices[vi * 3u], vp + 0u, 12u);
                        std::memcpy(&mesh.normals[vi * 3u], vp + 12u, 12u);
                        std::memcpy(&mesh.texcoords[vi * 2u], vp + 24u, 8u);
                        std::memcpy(&mesh.colors[vi * 4u], vp + 32u, 4u);
                    }
                    off += vBytes;

                    UploadMesh(&mesh, false);
                    Gt3BatchGpu gpuBatch{};
                    gpuBatch.mesh = mesh;
                    gpuBatch.texIdx = gtid;
                    gpuBatch.passType = passType;
                    gpuBatch.litMode = litMode;
                    gpuBatch.alphaCutout = alphaCut;
                    out.batches.push_back(gpuBatch);
                }

                return !out.batches.empty();
            }

            LoadedGt3CarModel *getOrLoadGt3CarModel(const std::string &carId)
            {
                if (carId.empty())
                    return nullptr;
                auto &entry = m_gt3CarModels[carId];
                if (entry.attempted)
                    return entry.loaded ? &entry : nullptr;
                entry.attempted = true;

                const std::filesystem::path dir = resolveCarros3dDir();
                if (dir.empty())
                    return nullptr;

                std::error_code ec;
                const std::filesystem::path gt3mPath = dir / (carId + ".gt3m");
                if (!std::filesystem::exists(gt3mPath, ec))
                    return nullptr;

                ensureCarLitShader();
                if (!loadGt3ModelBinaryWide(gt3mPath, entry))
                    return nullptr;

                entry.sharedMat = LoadMaterialDefault();
                if (m_carLitShaderReady)
                    entry.sharedMat.shader = m_carLitShader;
                entry.hasMat = true;
                entry.loaded = true;
                return &entry;
            }

            void drawGt3CarModel(LoadedGt3CarModel &car, Vector3 pos, float yawDeg, Vector3 scale, Color tint)
            {
                if (!car.loaded || !car.hasMat)
                    return;

                const float rad = yawDeg * 0.0174532925f;
                const float cy = std::cos(rad);
                const float sy = std::sin(rad);

                Matrix mat{};
                mat.m0 = cy * scale.x;  mat.m4 = 0.0f;    mat.m8 = sy * scale.z;  mat.m12 = pos.x;
                mat.m1 = 0.0f;          mat.m5 = scale.y; mat.m9 = 0.0f;          mat.m13 = pos.y;
                mat.m2 = -sy * scale.x; mat.m6 = 0.0f;    mat.m10 = cy * scale.z; mat.m14 = pos.z;
                mat.m3 = 0.0f;          mat.m7 = 0.0f;    mat.m11 = 0.0f;          mat.m15 = 1.0f;

                car.sharedMat.maps[MATERIAL_MAP_DIFFUSE].color = tint;

                auto drawPass = [&](uint8_t targetPass)
                {
                    for (auto &b : car.batches)
                    {
                        if (b.passType != targetPass)
                            continue;
                        const bool validTex = (b.texIdx >= 0 && static_cast<size_t>(b.texIdx) < car.textures.size() && car.textures[static_cast<size_t>(b.texIdx)].id != 0u);
                        car.sharedMat.maps[MATERIAL_MAP_DIFFUSE].texture = validTex ? car.textures[static_cast<size_t>(b.texIdx)] : m_carWhiteTex;
                        if (m_carLitShaderReady && m_carLitBatchParamsLoc >= 0)
                        {
                            const float bp[4] = {
                                static_cast<float>(b.passType),
                                static_cast<float>(b.litMode),
                                static_cast<float>(b.alphaCutout),
                                validTex ? 1.0f : 0.0f};
                            SetShaderValue(m_carLitShader, m_carLitBatchParamsLoc, bp, SHADER_UNIFORM_VEC4);
                        }
                        DrawMesh(b.mesh, car.sharedMat, mat);
                    }
                };

                // Passe 0: Geometria opaca (pintura, interior 3D, grades, farois internos, rodas esculpidas GTTW e pneus GTTR)
                rlEnableDepthMask();
                drawPass(0u);
                rlDrawRenderBatchActive();

                // Passe 1: Vidros fume, lentes de acrilico e emblemas em Alpha Blending real do GS (ABE=1, ALPHA=0x0044)
                rlDisableDepthMask();
                drawPass(1u);
                rlDrawRenderBatchActive();
                rlEnableDepthMask();
            }

            void ensureShowroomTarget()
            {
                if (!m_carShowroomReady)
                {
                    // 1536x864 (2x SSAA Super-Sampling) elimina qualquer serrilhado nas linhas e adesivos!
                    m_carShowroomRt = LoadRenderTexture(1536, 864);
                    if (m_carShowroomRt.id != 0u)
                    {
                        SetTextureFilter(m_carShowroomRt.texture, TEXTURE_FILTER_BILINEAR);
                        m_carShowroomReady = true;
                    }
                }
            }

            void renderCarShowroom3D(const std::string &carId,
                                     const std::string &category,
                                     const Snapshot &snap,
                                     bool applyGarageCosmetics,
                                     float yawDeg,
                                     float t)
            {
                ensureShowroomTarget();
                if (!m_carShowroomReady)
                    return;

                const int rtW = m_carShowroomRt.texture.width;
                const int rtH = m_carShowroomRt.texture.height;

                CarVisualSpec spec = carVisualFor(carId, category);
                if (applyGarageCosmetics)
                {
                    for (const auto &it : snap.inventory)
                    {
                        if (it.itemId == "wheel_bbs_gold") spec.rimColor = Color{240, 192, 44, 255};
                        else if (it.itemId == "wheel_te37_bronze") spec.rimColor = Color{186, 128, 72, 255};
                        else if (it.itemId == "wheel_oz_white") spec.rimColor = Color{246, 248, 252, 255};
                        else if (it.itemId == "cosm_livery_carbon") spec.hasCarbonHood = true;
                    }
                }

                const float yawRad = yawDeg * 0.0174532925f;
                Camera3D cam{};
                cam.position = Vector3{0.0f, m_carCamHeight + std::sin(t * 0.8f) * 0.02f, m_carCamDist};
                cam.target = Vector3{0.0f, 0.38f, 0.0f};
                cam.up = Vector3{0.0f, 1.0f, 0.0f};
                cam.fovy = 35.0f;
                cam.projection = CAMERA_PERSPECTIVE;

                BeginTextureMode(m_carShowroomRt);
                ClearBackground(Color{8, 10, 14, 255});

                // Estudio arquitetonico escuro estilo Gran Turismo 7 Brand Central (ciclorama neutro + softbox difuso de teto)
                rlDisableDepthMask();
                DrawRectangleGradientV(0, 0, rtW, static_cast<int>(rtH * 0.62f), Color{19, 23, 32, 255}, Color{9, 11, 16, 255});
                DrawRectangleGradientV(0, static_cast<int>(rtH * 0.62f), rtW, rtH - static_cast<int>(rtH * 0.62f), Color{9, 11, 16, 255}, Color{5, 6, 10, 255});
                // Halo horizontal de ciclorama atras da silhueta do carro
                DrawCircleGradient(rtW / 2, static_cast<int>(rtH * 0.44f), rtW * 0.46f, Color{205, 218, 240, 24}, Color{0, 0, 0, 0});
                // Softbox linear superior de estudio automotivo
                DrawRectangleGradientH(static_cast<int>(rtW * 0.16f), static_cast<int>(rtH * 0.04f), static_cast<int>(rtW * 0.34f), 3, Color{255, 255, 255, 0}, Color{236, 242, 252, 34});
                DrawRectangleGradientH(static_cast<int>(rtW * 0.50f), static_cast<int>(rtH * 0.04f), static_cast<int>(rtW * 0.34f), 3, Color{236, 242, 252, 34}, Color{255, 255, 255, 0});
                rlDrawRenderBatchActive();
                rlEnableDepthMask();

                BeginMode3D(cam);
                rlDisableBackfaceCulling();

                LoadedGt3CarModel *realCar = getOrLoadGt3CarModel(carId);
                if (realCar && realCar->loaded)
                {
                    if (m_carLitShaderReady && m_carLitViewPosLoc >= 0)
                    {
                        const float vp[3] = {cam.position.x, cam.position.y, cam.position.z};
                        SetShaderValue(m_carLitShader, m_carLitViewPosLoc, vp, SHADER_UNIFORM_VEC3);
                    }

                    // 1. Plataforma giratoria em obsidiana polida (sem depth write p/ reflexo espelhado)
                    rlDisableDepthMask();
                    rlPushMatrix();
                    rlRotatef(yawDeg, 0.0f, 1.0f, 0.0f);
                    DrawCylinder(Vector3{0.0f, -0.15f, 0.0f}, 2.52f, 2.62f, 0.14f, 64, Color{9, 11, 16, 255});
                    DrawCylinder(Vector3{0.0f, -0.012f, 0.0f}, 2.42f, 2.42f, 0.012f, 64, Color{7, 9, 13, 255});
                    rlPopMatrix();
                    rlDrawRenderBatchActive();

                    // 2. Reflexo espelhado 3D em tempo real no piso polido
                    rlEnableDepthMask();
                    if (m_carLitShaderReady && m_carLitReflPassLoc >= 0)
                    {
                        const float rp = 1.0f;
                        SetShaderValue(m_carLitShader, m_carLitReflPassLoc, &rp, SHADER_UNIFORM_FLOAT);
                    }
                    drawGt3CarModel(*realCar, Vector3{0.0f, -0.015f, 0.0f}, yawDeg, Vector3{1.0f, -1.0f, 1.0f}, Color{255, 255, 255, 68});

                    // 3. Verniz escuro do piso + anel tecnico minimalista + sombra AO de contato sob o chassi
                    rlDisableDepthTest();
                    rlDisableDepthMask();
                    rlPushMatrix();
                    rlRotatef(yawDeg, 0.0f, 1.0f, 0.0f);
                    DrawCylinder(Vector3{0.0f, 0.002f, 0.0f}, 2.42f, 2.42f, 0.002f, 64, Color{8, 10, 15, 148});
                    DrawCircle3D(Vector3{0.0f, 0.009f, 0.0f}, 2.42f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, Color{255, 255, 255, 34});
                    DrawCircle3D(Vector3{0.0f, 0.008f, 0.0f}, 1.98f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, Color{229, 184, 105, 28});
                    // Sombra AO suave sob o carro
                    DrawCylinder(Vector3{0.0f, 0.011f, 0.0f}, 1.50f, 1.50f, 0.002f, 36, Color{1, 2, 4, 80});
                    DrawCylinder(Vector3{0.0f, 0.012f, 0.0f}, 1.24f, 1.24f, 0.002f, 36, Color{1, 2, 4, 125});
                    DrawCylinder(Vector3{0.0f, 0.013f, 0.0f}, 0.96f, 0.96f, 0.002f, 36, Color{0, 1, 2, 168});
                    rlPopMatrix();
                    rlDrawRenderBatchActive();
                    rlEnableDepthTest();
                    rlEnableDepthMask();

                    // 4. Modelo 3D multi-passe original do Gran Turismo 3
                    if (m_carLitShaderReady && m_carLitReflPassLoc >= 0)
                    {
                        const float rp = 0.0f;
                        SetShaderValue(m_carLitShader, m_carLitReflPassLoc, &rp, SHADER_UNIFORM_FLOAT);
                    }
                    drawGt3CarModel(*realCar, Vector3{0.0f, 0.018f, 0.0f}, yawDeg, Vector3{1.0f, 1.0f, 1.0f}, WHITE);
                    rlEnableBackfaceCulling();
                    EndMode3D();

                    // Vinheta cinematografica sutil integrando o estudio ao painel de vidro
                    DrawRectangleGradientV(0, 0, rtW, 56, Color{6, 8, 12, 120}, Color{0, 0, 0, 0});
                    DrawRectangleGradientV(0, rtH - 76, rtW, 76, Color{0, 0, 0, 0}, Color{6, 8, 12, 165});
                    EndTextureMode();
                    return;
                }

                rlPushMatrix();
                rlRotatef(yawDeg, 0.0f, 1.0f, 0.0f);
                DrawCylinder(Vector3{0.0f, -0.14f, 0.0f}, 2.48f, 2.58f, 0.14f, 40, Color{14, 22, 42, 255});
                DrawCylinder(Vector3{0.0f, -0.01f, 0.0f}, 2.38f, 2.38f, 0.02f, 40, Color{18, 28, 52, 255});
                const unsigned char ringA = static_cast<unsigned char>(175 + static_cast<int>(55.0f * std::sin(t * 2.6f)));
                DrawCircle3D(Vector3{0.0f, 0.015f, 0.0f}, 2.40f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, Color{spec.primary.r, spec.primary.g, spec.primary.b, ringA});
                DrawCircle3D(Vector3{0.0f, 0.012f, 0.0f}, 1.92f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, Color{90, 150, 255, 85});
                DrawCylinder(Vector3{0.0f, 0.016f, 0.0f}, 1.15f, 1.15f, 0.005f, 24, Color{2, 4, 10, 195});

                const Color carbon{26, 30, 38, 255};
                const Color glass{20, 32, 54, 235};
                const Color headGlow{235, 248, 255, 255};
                const Color tailGlow{255, 36, 46, 255};
                const Color hoodCol = spec.hasCarbonHood ? carbon : spec.primary;

                if (spec.style == CarBodyStyle::Formula)
                {
                    // Formula F094/S open-wheel
                    drawShadedPrism(0.0f, 0.22f, 0.35f, 0.44f, 0.32f, 1.55f, 0.45f, 1.38f, 0.38f, 0.24f, spec.primary, yawRad);
                    drawShadedPrism(0.0f, 0.22f, -0.65f, 0.72f, 0.56f, 0.55f, 1.10f, 0.45f, 1.00f, 0.30f, spec.secondary, yawRad);
                    // Sidepods
                    drawShadedPrism(-0.56f, 0.20f, -0.35f, 0.42f, 0.34f, 0.62f, 0.78f, 0.52f, 0.72f, 0.28f, spec.primary, yawRad);
                    drawShadedPrism(0.56f, 0.20f, -0.35f, 0.42f, 0.34f, 0.62f, 0.78f, 0.52f, 0.72f, 0.28f, spec.primary, yawRad);
                    // Cockpit + Airbox + Capacete
                    drawShadedPrism(0.0f, 0.50f, -0.45f, 0.28f, 0.16f, 0.30f, 0.90f, 0.18f, 0.72f, 0.32f, spec.stripe, yawRad);
                    DrawSphere(Vector3{0.0f, 0.58f, -0.02f}, 0.14f, Color{240, 244, 252, 255});
                    // Asa dianteira & traseira F1
                    drawShadedBox(0.0f, 0.18f, 1.82f, 1.62f, 0.06f, 0.36f, spec.secondary, yawRad);
                    drawShadedBox(-0.80f, 0.22f, 1.82f, 0.05f, 0.22f, 0.42f, spec.stripe, yawRad);
                    drawShadedBox(0.80f, 0.22f, 1.82f, 0.05f, 0.22f, 0.42f, spec.stripe, yawRad);
                    drawShadedBox(0.0f, 0.80f, -1.68f, 1.24f, 0.07f, 0.34f, spec.primary, yawRad);
                    drawShadedBox(-0.62f, 0.64f, -1.68f, 0.05f, 0.42f, 0.40f, spec.secondary, yawRad);
                    drawShadedBox(0.62f, 0.64f, -1.68f, 0.05f, 0.42f, 0.40f, spec.secondary, yawRad);
                    // Bracos de suspensao
                    DrawLine3D(Vector3{-0.88f, 0.26f, 1.25f}, Vector3{0.88f, 0.26f, 1.25f}, carbon);
                    DrawLine3D(Vector3{-0.88f, 0.28f, -1.25f}, Vector3{0.88f, 0.28f, -1.25f}, carbon);
                    // Rodas slick largas expostas
                    drawCarWheel3D(-0.90f, 0.31f, 1.25f, 0.30f, 0.28f, spec.rimColor, yawRad);
                    drawCarWheel3D(0.90f, 0.31f, 1.25f, 0.30f, 0.28f, spec.rimColor, yawRad);
                    drawCarWheel3D(-0.92f, 0.33f, -1.25f, 0.32f, 0.34f, spec.rimColor, yawRad);
                    drawCarWheel3D(0.92f, 0.33f, -1.25f, 0.32f, 0.34f, spec.rimColor, yawRad);
                }
                else
                {
                    const bool isWide = (spec.style == CarBodyStyle::Supercar || spec.style == CarBodyStyle::JGTC || spec.style == CarBodyStyle::PikesPeak);
                    const bool isLow = (spec.style == CarBodyStyle::Supercar || spec.style == CarBodyStyle::JGTC || spec.style == CarBodyStyle::Roadster);
                    const float bodyW = isWide ? 1.56f : 1.42f;
                    const float bodyL = (spec.style == CarBodyStyle::Roadster || spec.style == CarBodyStyle::Hatch) ? 3.22f : 3.56f;
                    const float halfL = bodyL * 0.5f;
                    const float deckH = isLow ? 0.34f : 0.39f;

                    // Saia inferior / splitter / difusor
                    drawShadedBox(0.0f, 0.20f, 0.0f, bodyW + 0.04f, 0.12f, bodyL + 0.08f, spec.hasTwoToneBottom ? spec.secondary : carbon, yawRad, false);
                    // Corpo principal esculpido (frente inclinada + traseira firme)
                    drawShadedPrism(0.0f, 0.25f, 0.0f, bodyW, bodyW - 0.10f, halfL, halfL, halfL - 0.16f, halfL - 0.08f, deckH, spec.primary, yawRad);
                    // Capo com leve elevacao (ou carbono)
                    drawShadedPrism(0.0f, 0.25f + deckH - 0.02f, halfL * 0.42f, bodyW - 0.26f, bodyW - 0.42f, halfL * 0.50f, 0.22f, halfL * 0.40f, 0.16f, 0.07f, hoodCol, yawRad);

                    if (spec.hasHoodScoop)
                    {
                        drawShadedPrism(0.0f, 0.25f + deckH + 0.04f, halfL * 0.45f, 0.42f, 0.32f, 0.22f, 0.26f, 0.14f, 0.22f, 0.08f, hoodCol, yawRad);
                    }
                    if (spec.hasTwinStripes && spec.stripe.a > 0)
                    {
                        drawShadedBox(-0.18f, 0.25f + deckH + 0.055f, 0.0f, 0.14f, 0.015f, bodyL - 0.22f, spec.stripe, yawRad, false);
                        drawShadedBox(0.18f, 0.25f + deckH + 0.055f, 0.0f, 0.14f, 0.015f, bodyL - 0.22f, spec.stripe, yawRad, false);
                    }

                    // Cabine / teto / vidros
                    const float cabBaseY = 0.25f + deckH;
                    if (spec.style == CarBodyStyle::Roadster)
                    {
                        // Para-brisa baixo + interior aberto + santantonio cromado
                        drawShadedPrism(0.0f, cabBaseY, 0.22f, bodyW - 0.24f, bodyW - 0.32f, 0.26f, 0.06f, 0.04f, 0.06f, 0.28f, glass, yawRad);
                        drawShadedBox(0.0f, cabBaseY + 0.03f, -0.30f, bodyW - 0.34f, 0.08f, 0.85f, Color{24, 24, 30, 255}, yawRad, false);
                        DrawCircle3D(Vector3{-0.28f, cabBaseY + 0.16f, -0.58f}, 0.14f, Vector3{0.0f, 0.0f, 1.0f}, 0.0f, Color{226, 232, 240, 255});
                        DrawCircle3D(Vector3{0.28f, cabBaseY + 0.16f, -0.58f}, 0.14f, Vector3{0.0f, 0.0f, 1.0f}, 0.0f, Color{226, 232, 240, 255});
                    }
                    else if (spec.style == CarBodyStyle::Hatch)
                    {
                        drawShadedPrism(0.0f, cabBaseY, -0.22f, bodyW - 0.22f, bodyW - 0.44f, 0.82f, 1.12f, 0.34f, 0.88f, 0.42f, glass, yawRad);
                        drawShadedPrism(0.0f, cabBaseY + 0.38f, -0.26f, bodyW - 0.44f, bodyW - 0.48f, 0.34f, 0.88f, 0.30f, 0.84f, 0.06f, spec.primary, yawRad);
                        drawShadedBox(0.0f, cabBaseY + 0.43f, -1.16f, bodyW - 0.38f, 0.06f, 0.22f, spec.secondary, yawRad);
                    }
                    else
                    {
                        const float cabH = isLow ? 0.34f : 0.39f;
                        const float cabZ = (spec.style == CarBodyStyle::Supercar) ? -0.08f : -0.20f;
                        const float cabBack = (spec.style == CarBodyStyle::Rally) ? 0.84f : 1.08f;
                        drawShadedPrism(0.0f, cabBaseY, cabZ, bodyW - 0.22f, bodyW - 0.48f, 0.88f, cabBack, 0.26f, 0.56f, cabH, glass, yawRad);
                        const Color roofCol = (carId == "honda_nsx_type_s_zero") ? spec.secondary : spec.primary;
                        drawShadedPrism(0.0f, cabBaseY + cabH - 0.03f, cabZ - 0.14f, bodyW - 0.48f, bodyW - 0.52f, 0.40f, 0.42f, 0.36f, 0.38f, 0.05f, roofCol, yawRad);
                    }

                    // Retrovisores
                    drawShadedBox(-bodyW * 0.52f, cabBaseY + 0.10f, 0.38f, 0.14f, 0.08f, 0.12f, spec.primary, yawRad);
                    drawShadedBox(bodyW * 0.52f, cabBaseY + 0.10f, 0.38f, 0.14f, 0.08f, 0.12f, spec.primary, yawRad);

                    // Grade frontal / intercooler
                    drawShadedBox(0.0f, 0.30f, halfL + 0.01f, bodyW * 0.54f, 0.14f, 0.06f, Color{18, 22, 30, 255}, yawRad, false);
                    drawShadedBox(0.0f, 0.28f, halfL + 0.03f, bodyW * 0.42f, 0.09f, 0.03f, Color{150, 168, 192, 255}, yawRad, true);

                    // Farois xenon dianteiros
                    drawShadedBox(-bodyW * 0.34f, 0.25f + deckH * 0.68f, halfL - 0.04f, 0.30f, 0.10f, 0.10f, headGlow, yawRad, false);
                    drawShadedBox(bodyW * 0.34f, 0.25f + deckH * 0.68f, halfL - 0.04f, 0.30f, 0.10f, 0.10f, headGlow, yawRad, false);

                    // Lanternas traseiras (4 redondas no R34/Corvette ou barra esportiva)
                    if (spec.hasQuadTailLights)
                    {
                        for (float tx : {-0.46f, -0.28f, 0.28f, 0.46f})
                            DrawCylinderEx(Vector3{tx, 0.25f + deckH * 0.64f, -halfL + 0.04f},
                                           Vector3{tx, 0.25f + deckH * 0.64f, -halfL - 0.03f}, 0.072f, 0.072f, 12, tailGlow);
                    }
                    else
                    {
                        drawShadedBox(-bodyW * 0.32f, 0.25f + deckH * 0.66f, -halfL + 0.02f, 0.36f, 0.10f, 0.08f, tailGlow, yawRad, false);
                        drawShadedBox(bodyW * 0.32f, 0.25f + deckH * 0.66f, -halfL + 0.02f, 0.36f, 0.10f, 0.08f, tailGlow, yawRad, false);
                    }

                    // Escapamento duplo cromado
                    DrawCylinderEx(Vector3{-0.36f, 0.20f, -halfL + 0.05f}, Vector3{-0.36f, 0.20f, -halfL - 0.10f}, 0.045f, 0.045f, 10, Color{198, 208, 224, 255});
                    DrawCylinderEx(Vector3{0.36f, 0.20f, -halfL + 0.05f}, Vector3{0.36f, 0.20f, -halfL - 0.10f}, 0.045f, 0.045f, 10, Color{198, 208, 224, 255});

                    // Aerofolio / GT Wing / Pikes Peak Aero
                    if (spec.style == CarBodyStyle::PikesPeak)
                    {
                        // Asa colossal dianteira + traseira dupla do Escudo!
                        drawShadedBox(0.0f, 0.22f, halfL + 0.22f, bodyW + 0.24f, 0.06f, 0.36f, spec.primary, yawRad);
                        drawShadedBox(0.0f, cabBaseY + 0.42f, -halfL + 0.05f, bodyW + 0.28f, 0.07f, 0.46f, spec.primary, yawRad);
                        drawShadedBox(0.0f, cabBaseY + 0.24f, -halfL + 0.08f, bodyW + 0.24f, 0.05f, 0.34f, spec.secondary, yawRad);
                        drawShadedBox(-(bodyW * 0.5f + 0.13f), cabBaseY + 0.28f, -halfL + 0.06f, 0.05f, 0.48f, 0.52f, spec.stripe, yawRad);
                        drawShadedBox((bodyW * 0.5f + 0.13f), cabBaseY + 0.28f, -halfL + 0.06f, 0.05f, 0.48f, 0.52f, spec.stripe, yawRad);
                    }
                    else if (spec.hasBigWing)
                    {
                        const Color wingCol = (spec.style == CarBodyStyle::JGTC || spec.hasCarbonHood) ? carbon : spec.primary;
                        const float wingH = (spec.style == CarBodyStyle::JGTC) ? 0.34f : 0.22f;
                        const float wingW = (spec.style == CarBodyStyle::JGTC) ? (bodyW + 0.08f) : (bodyW - 0.10f);
                        drawShadedBox(0.0f, cabBaseY + wingH, -halfL + 0.14f, wingW, 0.05f, 0.24f, wingCol, yawRad);
                        drawShadedBox(-wingW * 0.34f, cabBaseY + wingH * 0.5f, -halfL + 0.14f, 0.05f, wingH, 0.16f, carbon, yawRad);
                        drawShadedBox(wingW * 0.34f, cabBaseY + wingH * 0.5f, -halfL + 0.14f, 0.05f, wingH, 0.16f, carbon, yawRad);
                        drawShadedBox(-wingW * 0.5f, cabBaseY + wingH, -halfL + 0.14f, 0.04f, 0.18f, 0.28f, spec.stripe.a > 0 ? spec.stripe : wingCol, yawRad);
                        drawShadedBox(wingW * 0.5f, cabBaseY + wingH, -halfL + 0.14f, 0.04f, 0.18f, 0.28f, spec.stripe.a > 0 ? spec.stripe : wingCol, yawRad);
                    }

                    // Detalhes JGTC laterais
                    if (spec.style == CarBodyStyle::JGTC)
                    {
                        drawShadedBox(0.0f, 0.14f, halfL + 0.10f, bodyW + 0.10f, 0.04f, 0.24f, carbon, yawRad, false);
                        drawShadedBox(-bodyW * 0.50f, 0.36f, 0.0f, 0.04f, 0.14f, 1.40f, spec.secondary, yawRad, false);
                        drawShadedBox(bodyW * 0.50f, 0.36f, 0.0f, 0.04f, 0.14f, 1.40f, spec.secondary, yawRad, false);
                    }

                    // 4 Rodas 3D com aros, discos e raios
                    const float wheelX = bodyW * 0.5f - 0.03f;
                    const float wheelZ = halfL * 0.62f;
                    const float wheelR = isWide ? 0.31f : 0.29f;
                    const float wheelW = isWide ? 0.24f : 0.20f;
                    drawCarWheel3D(-wheelX, wheelR, wheelZ, wheelR, wheelW, spec.rimColor, yawRad);
                    drawCarWheel3D(wheelX, wheelR, wheelZ, wheelR, wheelW, spec.rimColor, yawRad);
                    drawCarWheel3D(-wheelX, wheelR, -wheelZ, wheelR, wheelW, spec.rimColor, yawRad);
                    drawCarWheel3D(wheelX, wheelR, -wheelZ, wheelR, wheelW, spec.rimColor, yawRad);
                }

                rlPopMatrix();
                rlDrawRenderBatchActive();
                rlEnableBackfaceCulling();
                EndMode3D();

                EndTextureMode();
            }

            void drawShowroomViewport(Rectangle r,
                                      const std::string &carId,
                                      const std::string &category,
                                      const Snapshot &snap,
                                      bool applyGarageCosmetics,
                                      Vector2 mouse,
                                      bool interactiveDrag = true)
            {
                const float dt = std::min(0.05f, GetFrameTime());
                const float t = static_cast<float>(GetTime());
                const bool hovered = CheckCollisionPointRec(mouse, r);

                if (interactiveDrag)
                {
                    if (hovered && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
                    {
                        m_draggingCar = true;
                        m_lastDragMouseX = mouse.x;
                        m_lastDragMouseY = mouse.y;
                    }
                    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT))
                    {
                        m_draggingCar = false;
                    }
                    if (hovered && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT))
                    {
                        m_carCamTargetDist = 3.72f;
                        m_carCamTargetHeight = 1.32f;
                    }
                    if (hovered)
                    {
                        const float wheel = GetMouseWheelMove();
                        if (std::fabs(wheel) > 0.01f)
                        {
                            m_carCamTargetDist = std::clamp(m_carCamTargetDist - wheel * 0.28f, 2.45f, 4.65f);
                        }
                    }
                    if (m_draggingCar)
                    {
                        const float dx = mouse.x - m_lastDragMouseX;
                        const float dy = mouse.y - m_lastDragMouseY;
                        m_lastDragMouseX = mouse.x;
                        m_lastDragMouseY = mouse.y;
                        m_carYawDeg += dx * 0.65f;
                        m_carYawVel = dx * 12.0f;
                        m_carCamTargetHeight = std::clamp(m_carCamTargetHeight + dy * 0.0065f, 0.72f, 2.15f);
                    }
                    else
                    {
                        m_carYawDeg += (15.0f + m_carYawVel) * dt;
                        m_carYawVel *= std::max(0.0f, 1.0f - dt * 4.0f);
                    }
                    const float camLerp = std::min(1.0f, dt * 10.0f);
                    m_carCamDist += (m_carCamTargetDist - m_carCamDist) * camLerp;
                    m_carCamHeight += (m_carCamTargetHeight - m_carCamHeight) * camLerp;
                }
                else
                {
                    m_carYawDeg += 16.0f * dt;
                    m_carCamDist = 3.72f;
                    m_carCamHeight = 1.32f;
                }
                if (m_carYawDeg > 3600.0f || m_carYawDeg < -3600.0f)
                    m_carYawDeg = std::fmod(m_carYawDeg, 360.0f);

                renderCarShowroom3D(carId, category, snap, applyGarageCosmetics, m_carYawDeg, t);

                if (m_carShowroomReady)
                {
                    const Rectangle src{0.0f, 0.0f, static_cast<float>(m_carShowroomRt.texture.width), -static_cast<float>(m_carShowroomRt.texture.height)};
                    DrawTexturePro(m_carShowroomRt.texture, src, r, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                    // Moldura arquitetonica sutil de 1px + cantoneiras de telemetria (sem caixa colorida gritante!)
                    DrawRectangleLinesEx(r, 1.0f, hovered ? Color{255, 255, 255, 48} : Color{255, 255, 255, 18});
                    const Color cTick = hovered ? kGt3Orange : Color{255, 255, 255, 55};
                    const float tl = 8.0f;
                    DrawLineEx({r.x, r.y}, {r.x + tl, r.y}, 1.5f, cTick);
                    DrawLineEx({r.x, r.y}, {r.x, r.y + tl}, 1.5f, cTick);
                    DrawLineEx({r.x + r.width - tl, r.y}, {r.x + r.width, r.y}, 1.5f, cTick);
                    DrawLineEx({r.x + r.width, r.y}, {r.x + r.width, r.y + tl}, 1.5f, cTick);
                    DrawLineEx({r.x, r.y + r.height}, {r.x + tl, r.y + r.height}, 1.5f, cTick);
                    DrawLineEx({r.x, r.y + r.height - tl}, {r.x, r.y + r.height}, 1.5f, cTick);
                    DrawLineEx({r.x + r.width - tl, r.y + r.height}, {r.x + r.width, r.y + r.height}, 1.5f, cTick);
                    DrawLineEx({r.x + r.width, r.y + r.height - tl}, {r.x + r.width, r.y + r.height}, 1.5f, cTick);

                    if (interactiveDrag)
                    {
                        const std::string hint = "360\xC2\xB0 ORBIT  \xE2\x80\xA2  SCROLL ZOOM";
                        const float hw = measureGt3Text(m_fontBody, hint, 11.0f);
                        const Rectangle hp{r.x + r.width - hw - 22.0f, r.y + r.height - 28.0f, hw + 14.0f, 20.0f};
                        DrawRectangleRounded(hp, 0.4f, 4, Color{8, 10, 15, 185});
                        DrawRectangleRoundedLinesEx(hp, 0.4f, 4, 1.0f, Color{255, 255, 255, 22});
                        drawGt3Text(m_fontBody, hint, hp.x + 7.0f, hp.y + 4.0f, 11.0f, hovered ? kGt3Silver : kGt3Muted, false);
                    }
                }
            }

            static int calcCarPp(int hp, const std::string &drivetrain)
            {
                const float dtBonus = (drivetrain == "4WD") ? 24.0f : ((drivetrain == "MR") ? 18.0f : ((drivetrain == "FR") ? 10.0f : 0.0f));
                return std::clamp(static_cast<int>(290.0f + std::sqrt(static_cast<float>(std::max(80, hp))) * 16.5f + dtBonus), 320, 960);
            }

            void drawPpBadge(float x, float y, int pp) const
            {
                const std::string val = std::to_string(pp);
                const float vw = measureGt3Text(m_fontDisplay, val, 15.0f);
                const float totalW = 28.0f + vw + 14.0f;
                const Rectangle box{x, y, totalW, 23.0f};
                DrawRectangleRounded(box, 0.22f, 4, Color{12, 15, 22, 235});
                DrawRectangleRounded({x, y, 26.0f, 23.0f}, 0.22f, 4, kGt3Silver);
                DrawRectangle(static_cast<int>(x + 20.0f), static_cast<int>(y), 6, 23, kGt3Silver);
                DrawRectangleRoundedLinesEx(box, 0.22f, 4, 1.0f, Color{255, 255, 255, 55});
                drawGt3Text(m_fontDisplay, "PP", x + 5.5f, y + 4.5f, 13.5f, Color{10, 12, 18, 255}, false);
                drawGt3Text(m_fontDisplay, val, x + 32.5f, y + 4.0f, 15.0f, WHITE, false);
            }

            void drawKeycap(float x, float y, const std::string &keyLabel, Color accent = Color{255, 255, 255, 38}) const
            {
                const float kw = measureGt3Text(m_fontHud, keyLabel, 11.0f) + 12.0f;
                const Rectangle kr{x, y, kw, 19.0f};
                DrawRectangleRounded(kr, 0.32f, 4, Color{22, 27, 38, 240});
                DrawRectangleRoundedLinesEx(kr, 0.32f, 4, 1.0f, accent);
                drawGt3Text(m_fontHud, keyLabel, x + 6.0f, y + 4.0f, 11.0f, kGt3Silver, false);
            }

            void drawGtLogoMark(float x, float y, float h) const
            {
                // Emblema geometrico duplo estilo Gran Turismo Motorsport (asa platina + asa carmesim)
                rlDisableBackfaceCulling();
                const float sl = h * 0.34f;
                const float w1 = h * 0.52f;
                const float w2 = h * 0.48f;
                DrawTriangle({x + sl, y}, {x, y + h}, {x + w1, y + h}, kGt3Silver);
                DrawTriangle({x + sl, y}, {x + w1, y + h}, {x + sl + w1, y}, kGt3Silver);
                const float x2 = x + w1 + 4.0f;
                DrawTriangle({x2 + sl, y}, {x2, y + h}, {x2 + w2, y + h}, kGt3Red);
                DrawTriangle({x2 + sl, y}, {x2 + w2, y + h}, {x2 + sl + w2, y}, kGt3Red);
                rlEnableBackfaceCulling();
            }

            void drawAnimatedStatBar(float x, float y, float w, const std::string &label, float ratio, const std::string &valText, Color fillCol) const
            {
                drawGt3Text(m_fontBody, label, x, y, 11.5f, kGt3Muted, false, 0.4f);
                const float vw = measureGt3Text(m_fontDisplay, valText, 13.5f);
                drawGt3Text(m_fontDisplay, valText, x + w - vw, y - 1.0f, 13.5f, kGt3Silver, false);
                const float barY = y + 17.0f;
                DrawRectangleRounded({x, barY, w, 4.0f}, 0.5f, 4, Color{255, 255, 255, 20});
                const float fw = std::max(4.0f, w * std::clamp(ratio, 0.0f, 1.0f));
                DrawRectangleRounded({x, barY, fw, 4.0f}, 0.5f, 4, fillCol);
                DrawCircle(static_cast<int>(x + fw), static_cast<int>(barY + 2.0f), 2.5f, WHITE);
            }

            // ----------------------------------------------------------
            // Primitivas visuais modernas (GT7 / PS5 Dark Glass Design System)
            // ----------------------------------------------------------

            static Color avatarColorFor(const std::string &avatarId)
            {
                if (avatarId == "helmet_blue") return Color{56, 132, 244, 255};
                if (avatarId == "helmet_gold") return Color{229, 184, 105, 255};
                if (avatarId == "helmet_green") return Color{45, 196, 138, 255};
                if (avatarId == "helmet_purple") return Color{148, 108, 242, 255};
                if (avatarId == "helmet_cyan") return Color{56, 189, 248, 255};
                return Color{225, 29, 56, 255};
            }

            static Color divisionColorFor(const std::string &div)
            {
                if (div == "Platina") return Color{125, 211, 252, 255};
                if (div == "Ouro") return Color{229, 184, 105, 255};
                if (div == "Prata") return Color{212, 220, 232, 255};
                return Color{196, 132, 82, 255};
            }

            static std::string truncateText(const std::string &s, size_t maxChars)
            {
                if (s.size() <= maxChars) return s;
                if (maxChars <= 3) return s.substr(0, maxChars);
                return s.substr(0, maxChars - 3) + "...";
            }

            void uiCard(Rectangle r,
                        Color bg,
                        Color border = Color{255, 255, 255, 20},
                        Color accentTop = Color{0, 0, 0, 0},
                        float roundness = 0.04f) const
            {
                const float rnd = std::min(0.06f, roundness);
                // Sombra difusa de elevacao
                DrawRectangleRounded({r.x + 1.0f, r.y + 5.0f, r.width, r.height}, rnd, 6, Color{0, 0, 0, 95});
                // Superficie neutra em carbono/obsidiana (ignora tons azulados antigos mantendo alpha)
                const Color cleanBg = (bg.b > bg.r + 18 && bg.r < 30) ? Color{15, 19, 27, bg.a} : bg;
                DrawRectangleRounded(r, rnd, 6, cleanBg);
                // Brilho especular superior de 1px (efeito painel de vidro temperado)
                DrawLineEx({r.x + 8.0f, r.y + 0.5f}, {r.x + r.width - 8.0f, r.y + 0.5f}, 1.0f, Color{255, 255, 255, 26});
                // Borda perimetral fina e discreta
                const Color cleanBorder = (border.b > 140 && border.r < 90) ? Color{255, 255, 255, 20} : Color{border.r, border.g, border.b, static_cast<unsigned char>(std::min<int>(border.a, 85))};
                DrawRectangleRoundedLinesEx(r, rnd, 6, 1.0f, cleanBorder);
                // Micro-acento arquitetonico de 2px (em vez de barra grossa de 4px!)
                if (accentTop.a > 0)
                {
                    DrawLineEx({r.x + 12.0f, r.y + 1.0f}, {r.x + std::min(r.width - 12.0f, 76.0f), r.y + 1.0f}, 2.0f, accentTop);
                }
            }

            bool uiButton(Rectangle r,
                          const std::string &label,
                          Color bg,
                          Vector2 mouse,
                          bool clicked,
                          float fontSize = 13.5f,
                          bool activeBorder = false) const
            {
                const bool hover = CheckCollisionPointRec(mouse, r);
                const bool isPrimaryRed = (bg.r >= 195 && bg.g <= 55 && bg.b <= 80);
                const bool isDangerSubtle = (bg.r >= 115 && bg.r < 195 && bg.g <= 40);
                const bool isGoldAccent = (bg.r >= 210 && bg.g >= 145 && bg.b <= 125);
                const bool isGreenConfirm = (bg.g >= 150 && bg.r <= 70);

                // Estilo PS5 / GT7: abas/filtros selecionados viram pilula Branca-Platina com texto escuro;
                // botoes primarios usam Vermelho GT puro; secundarios usam grafite fosco elegante!
                Color fill{};
                Color textCol = kGt3Silver;
                Color rimCol = Color{255, 255, 255, 28};

                if (activeBorder && !isPrimaryRed)
                {
                    fill = hover ? WHITE : Color{234, 239, 246, 255};
                    textCol = Color{10, 13, 19, 255};
                    rimCol = WHITE;
                }
                else if (isPrimaryRed)
                {
                    fill = hover ? Color{240, 38, 66, 255} : Color{214, 24, 50, 250};
                    textCol = WHITE;
                    rimCol = hover ? Color{255, 190, 200, 180} : Color{255, 255, 255, 45};
                }
                else if (isGreenConfirm)
                {
                    fill = hover ? Color{36, 62, 52, 248} : Color{22, 38, 34, 240};
                    textCol = Color{110, 236, 186, 255};
                    rimCol = hover ? Color{72, 218, 162, 190} : Color{52, 196, 138, 95};
                }
                else if (isGoldAccent)
                {
                    fill = hover ? Color{54, 44, 28, 248} : Color{34, 29, 22, 242};
                    textCol = kGt3Orange;
                    rimCol = hover ? Color{240, 198, 122, 195} : Color{229, 184, 105, 95};
                }
                else if (isDangerSubtle)
                {
                    fill = hover ? Color{68, 22, 30, 248} : Color{32, 18, 24, 238};
                    textCol = hover ? WHITE : Color{248, 148, 162, 255};
                    rimCol = hover ? Color{235, 68, 88, 175} : Color{225, 55, 78, 70};
                }
                else
                {
                    fill = hover ? Color{38, 46, 62, 248} : Color{23, 28, 39, 236};
                    textCol = hover ? WHITE : kGt3Silver;
                    rimCol = hover ? Color{255, 255, 255, 95} : Color{255, 255, 255, 26};
                }

                const float rnd = (r.height <= 32.0f) ? 0.24f : 0.18f;
                const Rectangle br{r.x, r.y + (hover ? -1.0f : 0.0f), r.width, r.height};

                DrawRectangleRounded({br.x, br.y + 3.0f, br.width, br.height}, rnd, 6, Color{0, 0, 0, static_cast<unsigned char>(hover ? 115 : 70)});
                if (hover && isPrimaryRed)
                {
                    DrawRectangleRounded({br.x - 2.0f, br.y - 2.0f, br.width + 4.0f, br.height + 4.0f}, rnd, 6, Color{225, 29, 56, 52});
                }
                DrawRectangleRounded(br, rnd, 6, fill);
                DrawRectangleRoundedLinesEx(br, rnd, 6, 1.0f, rimCol);

                const float tw = measureGt3Text(m_fontHud, label, fontSize);
                drawGt3Text(m_fontHud, label, br.x + (br.width - tw) * 0.5f, br.y + (br.height - fontSize) * 0.5f - 0.5f, fontSize, textCol, false);
                return hover && clicked;
            }

            void drawHelmetAvatar(float cx, float cy, float radius, Color shellColor) const
            {
                DrawCircle(static_cast<int>(cx), static_cast<int>(cy), radius + 2.5f, Color{255, 255, 255, 28});
                DrawCircle(static_cast<int>(cx), static_cast<int>(cy), radius, shellColor);
                DrawRectangleRounded({cx - radius * 0.12f, cy - radius * 0.34f, radius * 0.92f, radius * 0.42f}, 0.5f, 4, Color{9, 12, 18, 248});
                DrawLineEx({cx + radius * 0.06f, cy - radius * 0.20f}, {cx + radius * 0.60f, cy - radius * 0.20f}, 1.5f, Color{220, 235, 255, 165});
            }

            void drawBadge(float x, float y, const std::string &text, Color bg, Color fg = WHITE, float fontSize = 11.0f) const
            {
                const float tw = measureGt3Text(m_fontHud, text, fontSize, 0.3f);
                const Rectangle r{x, y, tw + 14.0f, fontSize + 8.0f};
                const Color cleanBg = (bg.b > bg.r + 22 && bg.r < 35) ? Color{22, 27, 38, 230} : Color{bg.r, bg.g, bg.b, 220};
                DrawRectangleRounded(r, 0.28f, 4, cleanBg);
                DrawRectangleRoundedLinesEx(r, 0.28f, 4, 1.0f, Color{fg.r, fg.g, fg.b, 52});
                drawGt3Text(m_fontHud, text, x + 7.0f, y + 4.0f, fontSize, fg, false, 0.3f);
            }

            void drawInputField(Rectangle r,
                                const std::string &label,
                                std::string &value,
                                int fieldId,
                                bool isPassword,
                                Vector2 mouse,
                                bool clicked,
                                const std::string &placeholder = "")
            {
                if (!label.empty())
                    drawGt3Text(m_fontBody, label, r.x + 1.0f, r.y - 19.0f, 12.5f, kGt3Muted, false);
                const bool hov = CheckCollisionPointRec(mouse, r);
                const bool active = (m_focusField == fieldId);
                if (hov && clicked)
                    m_focusField = fieldId;
                DrawRectangleRounded(r, 0.16f, 6, Color{9, 12, 17, 246});
                DrawRectangleRoundedLinesEx(r, 0.16f, 6, 1.0f, active ? Color{255, 255, 255, 95} : (hov ? Color{255, 255, 255, 48} : Color{255, 255, 255, 22}));
                if (active)
                {
                    DrawLineEx({r.x + 6.0f, r.y + r.height - 1.0f}, {r.x + r.width - 6.0f, r.y + r.height - 1.0f}, 2.0f, kGt3Red);
                }
                if (value.empty() && !active && !placeholder.empty())
                {
                    drawGt3Text(m_fontBody, placeholder, r.x + 12.0f, r.y + (r.height - 14.0f) * 0.5f, 14.0f, Color{102, 114, 134, 215}, false);
                    return;
                }
                std::string shown = isPassword ? std::string(value.size(), '*') : value;
                if (active && (static_cast<int>(GetTime() * 2.2) % 2 == 0))
                    shown.push_back('|');
                drawGt3Text(m_fontBody, shown, r.x + 12.0f, r.y + (r.height - 15.0f) * 0.5f, 15.0f, WHITE, false);
            }

            void handleTextTyping()
            {
                std::string *target = nullptr;
                size_t maxLen = 32u;
                if (m_focusField == 1) target = &m_inUser;
                else if (m_focusField == 2) target = &m_inPass;
                else if (m_focusField == 3) target = &m_inDriver;
                else if (m_focusField == 4) { target = &m_inChat; maxLen = 120u; }
                else if (m_focusField == 5) { target = &m_inRoomCode; maxLen = 12u; }
                else if (m_focusField == 6) { target = &m_inSearchPlayer; maxLen = 28u; }
                else if (m_focusField == 7) { target = &m_inPmText; maxLen = 120u; }
                if (!target) return;

                int ch = GetCharPressed();
                while (ch > 0)
                {
                    if (ch >= 32 && ch <= 126 && target->size() < maxLen)
                        target->push_back(static_cast<char>(ch));
                    ch = GetCharPressed();
                }
                if (IsKeyPressed(KEY_BACKSPACE) && !target->empty())
                    target->pop_back();
            }

            void drawTrackSilhouette(Rectangle r, int trackIdx) const
            {
                // Grade de telemetria sutil ao fundo do mapa do circuito
                for (int gx = 1; gx < 5; ++gx)
                {
                    const float x = r.x + (r.width * static_cast<float>(gx)) / 5.0f;
                    DrawLineEx({x, r.y + 6.0f}, {x, r.y + r.height - 6.0f}, 1.0f, Color{255, 255, 255, 8});
                }
                for (int gy = 1; gy < 3; ++gy)
                {
                    const float y = r.y + (r.height * static_cast<float>(gy)) / 3.0f;
                    DrawLineEx({r.x + 6.0f, y}, {r.x + r.width - 6.0f, y}, 1.0f, Color{255, 255, 255, 8});
                }

                const float cx = r.x + r.width * 0.5f;
                const float cy = r.y + r.height * 0.5f;
                const float rx = r.width * 0.37f;
                const float ry = r.height * 0.34f;
                constexpr int kSegs = 32;
                Vector2 pts[kSegs]{};
                const bool isOval = (trackIdx == 9 || trackIdx == 13);
                for (int i = 0; i < kSegs; ++i)
                {
                    const float ang = static_cast<float>(i) * (6.2831853f / static_cast<float>(kSegs));
                    float radX = rx;
                    float radY = ry;
                    if (isOval)
                    {
                        const float sq = 1.0f - 0.14f * std::cos(ang * 2.0f);
                        radX *= 1.08f * sq;
                        radY *= 0.72f;
                    }
                    else
                    {
                        const float f1 = static_cast<float>(2 + (trackIdx % 3));
                        const float f2 = static_cast<float>(3 + ((trackIdx + 1) % 3));
                        const float ph = static_cast<float>(trackIdx) * 0.85f;
                        const float wob = 0.82f + 0.16f * std::sin(ang * f1 + ph) + 0.10f * std::cos(ang * f2 - ph * 0.7f);
                        radX *= wob;
                        radY *= (0.84f + 0.16f * std::cos(ang * 2.0f + ph));
                    }
                    pts[i] = {cx + std::cos(ang) * radX, cy + std::sin(ang) * radY};
                }
                for (int i = 0; i < kSegs; ++i)
                {
                    const Vector2 &a = pts[i];
                    const Vector2 &b = pts[(i + 1) % kSegs];
                    DrawLineEx(a, b, 7.0f, Color{30, 36, 48, 240});
                    DrawLineEx(a, b, 2.2f, (i < 6) ? kGt3Red : kGt3Silver);
                }
                // Portico da linha de largada
                DrawCircleV(pts[0], 5.0f, WHITE);
                DrawCircleV(pts[0], 3.0f, kGt3Red);
            }

            void drawGlobalInvitePopup(int sw, int sh, const InviteRow &inv, Vector2 mouse, bool clicked)
            {
                const Rectangle box{static_cast<float>(sw - 404), static_cast<float>(sh - 148), 384.0f, 128.0f};
                uiCard(box, Color{14, 18, 26, 248}, Color{255, 255, 255, 34}, kGt3Red, 0.06f);
                drawGt3Text(m_fontHud, "CONVITE DE LOBBY", box.x + 18.0f, box.y + 13.0f, 11.5f, kGt3Red, false, 0.8f);
                drawGt3Text(m_fontItalic, truncateText(inv.fromDriver + " convidou você", 32), box.x + 18.0f, box.y + 30.0f, 17.0f, WHITE);
                drawGt3Text(m_fontBody, inv.track + "  \xE2\x80\xA2  " + std::to_string(inv.laps) + " voltas", box.x + 18.0f, box.y + 55.0f, 13.5f, kGt3Muted, false);

                if (uiButton({box.x + 18, box.y + 84, 168, 30}, "ENTRAR NO LOBBY", kGt3Red, mouse, clicked, 12.5f))
                {
                    enqueueJob("POST", "/api/native/action",
                               "{\"op\":\"invite_respond\",\"invite_id\":\"" + jsonEscape(inv.id) + "\",\"accept\":true}");
                    m_open = true;
                    m_tab = 1;
                }
                if (uiButton({box.x + 198, box.y + 84, 168, 30}, "IGNORAR", kGt3Blue, mouse, clicked, 12.5f))
                {
                    enqueueJob("POST", "/api/native/action",
                               "{\"op\":\"invite_respond\",\"invite_id\":\"" + jsonEscape(inv.id) + "\",\"accept\":false}");
                }
            }

            void drawCountdownBanner(int sw, int sh) const
            {
                const double rem = m_countdownEndTime - GetTime();
                const Rectangle box{static_cast<float>(sw / 2 - 240), static_cast<float>(sh / 2 - 96), 480.0f, 192.0f};
                uiCard(box, Color{11, 14, 20, 246}, Color{255, 255, 255, 35}, kGt3Red, 0.05f);

                // Semaforo de portico F1 / GT7 (5 luzes)
                const int num = static_cast<int>(rem);
                const bool go = (rem <= 0.8);
                for (int i = 0; i < 5; ++i)
                {
                    Color lc = Color{28, 34, 46, 255};
                    if (go) lc = kGt3Green;
                    else if (i <= (4 - num)) lc = kGt3Red;
                    const int lx = sw / 2 - 88 + i * 44;
                    DrawCircle(lx, static_cast<int>(box.y + 42), 11.0f, lc);
                    DrawCircleLines(lx, static_cast<int>(box.y + 42), 11.0f, Color{255, 255, 255, 55});
                }

                std::string big = go ? "START" : std::to_string(std::max(1, num));
                const float bw = measureGt3Text(m_fontDisplay, big, 52.0f);
                drawGt3Text(m_fontDisplay, big, sw * 0.5f - bw * 0.5f, box.y + 72.0f, 52.0f, go ? kGt3Green : WHITE);

                std::string sub = m_countdownTrack + "   \xE2\x80\xA2   i.LINK LOCKSTEP ATIVO";
                const float subw = measureGt3Text(m_fontBody, sub, 13.5f);
                drawGt3Text(m_fontBody, sub, sw * 0.5f - subw * 0.5f, box.y + 148.0f, 13.5f, kGt3Muted);
            }

            // ----------------------------------------------------------
            // TELA PRINCIPAL: GRAN TURISMO 7 / SPORT MODERN ARCHITECTURE
            // ----------------------------------------------------------

            void drawGt3NativeScreen(int sw,
                                     int sh,
                                     const Snapshot &snap,
                                     const RoomRow *myRoom,
                                     Vector2 mouse,
                                     bool clicked,
                                     const std::string &toast,
                                     double toastAge)
            {
                const float dt = std::min(0.05f, GetFrameTime());
                const float t = static_cast<float>(GetTime());
                m_tabAnim = std::min(1.0f, m_tabAnim + dt * 6.0f);
                const float easeOut = 1.0f - (1.0f - m_tabAnim) * (1.0f - m_tabAnim) * (1.0f - m_tabAnim);
                const float slideOffsetY = (1.0f - easeOut) * 10.0f;

                if (snap.loggedIn)
                {
                    if (!m_creditsAnimInit)
                    {
                        m_dispCredits = static_cast<float>(snap.me.credits);
                        m_creditsAnimInit = true;
                    }
                    else
                    {
                        m_dispCredits += (static_cast<float>(snap.me.credits) - m_dispCredits) * std::min(1.0f, dt * 8.0f);
                    }
                }
                else
                {
                    m_creditsAnimInit = false;
                }

                // Backdrop arquitetonico escuro em carbono/obsidiana (zero listras amadoras!)
                DrawRectangleGradientV(0, 0, sw, sh, Color{10, 13, 19, 246}, Color{6, 8, 12, 252});
                DrawCircleGradient(static_cast<int>(sw * 0.24f), 0, static_cast<float>(sw) * 0.45f, Color{225, 29, 56, 20}, Color{0, 0, 0, 0});
                DrawCircleGradient(static_cast<int>(sw * 0.78f), sh, static_cast<float>(sw) * 0.48f, Color{180, 198, 230, 16}, Color{0, 0, 0, 0});

                // 1) HEADER MINIMALISTA GT7 (56px)
                const float topH = 56.0f;
                DrawRectangle(0, 0, sw, static_cast<int>(topH), Color{9, 12, 17, 248});
                DrawLineEx({0.0f, topH}, {static_cast<float>(sw), topH}, 1.0f, Color{255, 255, 255, 20});

                drawGtLogoMark(22.0f, 16.0f, 24.0f);
                drawGt3Text(m_fontDisplay, "GRAN TURISMO 3", 68.0f, 13.0f, 20.0f, WHITE, false, 0.8f);
                drawGt3Text(m_fontHud, "ONLINE  \xE2\x80\xA2  WORLD PADDOCK", 69.0f, 34.0f, 10.5f, kGt3Orange, false, 0.9f);

                // Botao discreto Voltar ao Jogo no canto superior direito
                if (uiButton({static_cast<float>(sw) - 132.0f, 13.0f, 112.0f, 30.0f}, "ESC  Voltar", Color{23, 28, 39, 236}, mouse, clicked, 12.0f))
                {
                    closeToGame();
                    return;
                }

                // Capsula de Telemetria do Piloto na Top Bar (estilo GT7 Credits + DR/SR)
                if (snap.loggedIn)
                {
                    const std::string crText = formatCredits(static_cast<int>(m_dispCredits + 0.5f));
                    const float crW = measureGt3Text(m_fontDisplay, crText, 17.0f);
                    const float capW = std::min(500.0f, std::max(310.0f, crW + 250.0f));
                    if (static_cast<float>(sw) - 148.0f - capW > 265.0f)
                    {
                        const float capX = static_cast<float>(sw) - 144.0f - capW;
                        const Rectangle cap{capX, 9.0f, capW, 38.0f};
                        DrawRectangleRounded(cap, 0.25f, 6, Color{16, 20, 28, 240});
                        DrawRectangleRoundedLinesEx(cap, 0.25f, 6, 1.0f, Color{255, 255, 255, 22});

                        // Creditos em destaque estilo GT7
                        drawGt3Text(m_fontHud, "CR.", capX + 14.0f, 22.0f, 11.0f, kGt3Muted, false, 0.4f);
                        const std::string justNum = crText.size() > 4 ? crText.substr(4) : crText;
                        drawGt3Text(m_fontDisplay, justNum, capX + 38.0f, 19.0f, 18.0f, kGt3Orange, false);

                        const float sepX = capX + 52.0f + measureGt3Text(m_fontDisplay, justNum, 18.0f);
                        DrawLineEx({sepX, 15.0f}, {sepX, 41.0f}, 1.0f, Color{255, 255, 255, 22});

                        drawHelmetAvatar(sepX + 20.0f, 28.0f, 10.5f, avatarColorFor(snap.me.avatar));
                        drawGt3Text(m_fontHud, truncateText(snap.me.driverName, 14), sepX + 38.0f, 12.5f, 13.0f, WHITE, false);
                        drawGt3Text(m_fontBody, snap.me.division + "  \xE2\x80\xA2  Nv." + std::to_string(snap.me.level),
                                    sepX + 38.0f, 29.0f, 11.5f, divisionColorFor(snap.me.division), false);

                        const Color dotCol = snap.serverReachable ? kGt3Green : kGt3Red;
                        DrawCircle(static_cast<int>(capX + capW - 15.0f), 28, 3.5f, dotCol);
                        DrawCircleLines(static_cast<int>(capX + capW - 15.0f), 28, 6.5f, Color{dotCol.r, dotCol.g, dotCol.b, 70});
                    }
                }

                // 2) BARRA DE ABAS COM SUBLINHADO DESLIZANTE FINO (Estilo PS5 / GT7 - 42px)
                const float navY = topH;
                const float navH = 42.0f;
                if (snap.loggedIn)
                {
                    DrawRectangle(0, static_cast<int>(navY), sw, static_cast<int>(navH), Color{12, 15, 22, 242});
                    DrawLineEx({0.0f, navY + navH}, {static_cast<float>(sw), navY + navH}, 1.0f, Color{255, 255, 255, 18});

                    drawKeycap(20.0f, navY + 11.5f, "L1");
                    drawKeycap(static_cast<float>(sw) - 48.0f, navY + 11.5f, "R1");

                    static const char *kTabs[8] = {
                        "IN\xC3\x8D" "CIO",
                        "LOBBIES",
                        "CONCESSION\xC3\x81RIA",
                        "GARAGEM",
                        "EVENTOS",
                        "COMUNIDADE",
                        "CLASSIFICA\xC3\x87\xC3\x83O",
                        "LICEN\xC3\x87" "A"
                    };
                    const float padX = 58.0f;
                    const float tabW = (static_cast<float>(sw) - padX * 2.0f) / 8.0f;
                    const float targetSliderX = padX + m_tab * tabW;
                    if (!m_tabSliderInit)
                    {
                        m_tabSliderX = targetSliderX;
                        m_tabSliderInit = true;
                    }
                    else
                    {
                        m_tabSliderX += (targetSliderX - m_tabSliderX) * std::min(1.0f, dt * 18.0f);
                    }

                    // Halo suave + sublinhado de 2px na aba ativa (zero blocos vermelhos pesados!)
                    DrawRectangleGradientV(static_cast<int>(m_tabSliderX + 6.0f), static_cast<int>(navY + 6.0f),
                                           static_cast<int>(tabW - 12.0f), static_cast<int>(navH - 6.0f),
                                           Color{225, 29, 56, 0}, Color{225, 29, 56, 36});
                    DrawRectangle(static_cast<int>(m_tabSliderX + 10.0f), static_cast<int>(navY + navH - 2.0f),
                                  static_cast<int>(tabW - 20.0f), 2, kGt3Red);

                    for (int i = 0; i < 8; ++i)
                    {
                        const Rectangle tr{padX + i * tabW, navY, tabW, navH};
                        const bool hov = CheckCollisionPointRec(mouse, tr);
                        const bool act = (m_tab == i);
                        if (!act && hov)
                        {
                            DrawRectangle(static_cast<int>(tr.x + 4.0f), static_cast<int>(tr.y + 4.0f),
                                          static_cast<int>(tr.width - 8.0f), static_cast<int>(tr.height - 8.0f), Color{255, 255, 255, 10});
                        }
                        std::string lbl = kTabs[i];
                        if (i == 1 && myRoom) lbl = "SALA ATIVA";
                        const float fs = (tabW >= 122.0f) ? 12.5f : 11.0f;
                        const float tw = measureGt3Text(m_fontHud, lbl, fs, 0.5f);
                        drawGt3Text(m_fontHud, lbl, tr.x + (tr.width - tw) * 0.5f, tr.y + (tr.height - fs) * 0.5f, fs,
                                    act ? WHITE : (hov ? kGt3Silver : kGt3Muted), false, 0.5f);

                        if (i == 1 && myRoom)
                        {
                            DrawCircle(static_cast<int>(tr.x + (tr.width + tw) * 0.5f + 8.0f), static_cast<int>(tr.y + tr.height * 0.5f), 3.0f, kGt3Green);
                        }

                        if (hov && clicked)
                        {
                            switchTab(i);
                        }
                    }
                }

                // 3) AREA DE CONTEUDO PRINCIPAL
                const float contentTop = snap.loggedIn ? (navY + navH + 14.0f) : (topH + 16.0f);
                const float footerH = 34.0f;
                const Rectangle contentRec{22.0f, contentTop + slideOffsetY, static_cast<float>(sw) - 44.0f, static_cast<float>(sh) - contentTop - footerH - 12.0f};

                if (!snap.serverReachable)
                {
                    uiCard(contentRec, kGt3Surf, Color{255, 255, 255, 24}, kGt3Red, 0.03f);
                    drawGt3Text(m_fontHud, "STATUS DE REDE", contentRec.x + 36.0f, contentRec.y + 34.0f, 11.5f, kGt3Red, false, 0.9f);
                    drawGt3Text(m_fontDisplay, "SERVIDOR ONLINE INDISPON\xC3\x8DVEL", contentRec.x + 36.0f, contentRec.y + 54.0f, 28.0f, WHITE);
                    drawGt3Text(m_fontBody, "Verifique sua conex\xC3\xA3o ou inicie a sess\xC3\xA3o pelo atalho oficial JOGAR_HUB_ONLINE_GT3.cmd.", contentRec.x + 36.0f, contentRec.y + 92.0f, 15.0f, kGt3Muted);
                }
                else if (!snap.loggedIn)
                {
                    drawAuthScreen(contentRec, snap, mouse, clicked, toast, toastAge);
                }
                else
                {
                    if (m_tab == 0) drawTabHome(contentRec, snap, myRoom, mouse, clicked);
                    else if (m_tab == 1) drawTabRooms(contentRec, snap, myRoom, mouse, clicked);
                    else if (m_tab == 2) drawTabShop(contentRec, snap, mouse, clicked);
                    else if (m_tab == 3) drawTabGarage(contentRec, snap, mouse, clicked);
                    else if (m_tab == 4) drawTabTournaments(contentRec, snap, mouse, clicked);
                    else if (m_tab == 5) drawTabSocial(contentRec, snap, myRoom, mouse, clicked);
                    else if (m_tab == 6) drawTabRankings(contentRec, snap, mouse, clicked);
                    else if (m_tab == 7) drawTabProfile(contentRec, snap, mouse, clicked);
                }

                // Toast estilo notificacao PS5 (vidro obsidiana + filete lateral fino)
                if (!toast.empty() && toastAge < 5.5)
                {
                    const float slideIn = std::min(1.0f, static_cast<float>(toastAge) * 5.5f);
                    const float easeToast = 1.0f - (1.0f - slideIn) * (1.0f - slideIn);
                    const float tw = std::min(static_cast<float>(sw) - 60.0f, std::max(280.0f, measureGt3Text(m_fontBody, toast, 14.0f) + 42.0f));
                    const float tx = static_cast<float>(sw) - (tw + 24.0f) * easeToast;
                    const Rectangle tb{tx, static_cast<float>(sh) - footerH - 48.0f, tw, 38.0f};
                    DrawRectangleRounded({tb.x, tb.y + 4.0f, tb.width, tb.height}, 0.22f, 6, Color{0, 0, 0, 120});
                    DrawRectangleRounded(tb, 0.22f, 6, Color{18, 22, 31, 248});
                    DrawRectangleRoundedLinesEx(tb, 0.22f, 6, 1.0f, Color{255, 255, 255, 36});
                    DrawRectangleRounded({tb.x + 5.0f, tb.y + 7.0f, 3.0f, tb.height - 14.0f}, 0.5f, 4, kGt3Orange);
                    drawGt3Text(m_fontBody, toast, tb.x + 16.0f, tb.y + 11.0f, 14.0f, WHITE, false);
                }

                // 4) RODAPE TECNICO COM KEYCAPS ESTILO CONSOLE
                DrawRectangle(0, static_cast<int>(sh - footerH), sw, static_cast<int>(footerH), Color{8, 10, 15, 248});
                DrawLineEx({0.0f, static_cast<float>(sh - footerH)}, {static_cast<float>(sw), static_cast<float>(sh - footerH)}, 1.0f, Color{255, 255, 255, 16});

                float kx = 22.0f;
                const float ky = static_cast<float>(sh) - 26.5f;
                drawKeycap(kx, ky, "Q / E"); kx += 50.0f;
                drawGt3Text(m_fontBody, "Trocar Se\xC3\xA7\xC3\xA3o", kx, ky + 2.5f, 12.0f, kGt3Muted, false); kx += 96.0f;
                drawKeycap(kx, ky, "MOUSE"); kx += 62.0f;
                drawGt3Text(m_fontBody, "\xC3\x93rbita 3D & Scroll", kx, ky + 2.5f, 12.0f, kGt3Muted, false); kx += 126.0f;
                drawKeycap(kx, ky, "ESC"); kx += 44.0f;
                drawGt3Text(m_fontBody, "Retornar \xC3\xA0 Pista", kx, ky + 2.5f, 12.0f, kGt3Muted, false);

                const std::string brand = "POLYPHONY DIGITAL  \xE2\x80\xA2  i.LINK NETWORK";
                const float bw = measureGt3Text(m_fontHud, brand, 10.5f, 0.8f);
                drawGt3Text(m_fontHud, brand, static_cast<float>(sw) - bw - 22.0f, ky + 4.0f, 10.5f, Color{110, 122, 142, 200}, false, 0.8f);
            }

            void drawAuthScreen(Rectangle panel, const Snapshot &snap, Vector2 mouse, bool clicked, const std::string &toast, double toastAge)
            {
                const float w = std::min(920.0f, panel.width - 24.0f);
                const float h = std::min(456.0f, panel.height - 16.0f);
                const Rectangle card{panel.x + (panel.width - w) * 0.5f, panel.y + (panel.height - h) * 0.5f, w, h};
                uiCard(card, Color{13, 17, 24, 246}, Color{255, 255, 255, 26}, kGt3Red, 0.03f);

                const bool wideSplit = (w >= 720.0f);
                const float leftW = wideSplit ? (w * 0.52f) : 0.0f;
                if (wideSplit)
                {
                    // Vitrine 3D ao vivo na tela de Login (Skyline GT-R R34 girando no estudio obsidiana!)
                    const Rectangle stage{card.x + 14.0f, card.y + 14.0f, leftW - 20.0f, h - 28.0f};
                    drawShowroomViewport(stage, "nissan_skyline_r34_gtr", "GT", snap, false, mouse, true);
                    DrawRectangleGradientV(static_cast<int>(stage.x), static_cast<int>(stage.y), static_cast<int>(stage.width), 78, Color{8, 10, 15, 210}, Color{0, 0, 0, 0});
                    drawGt3Text(m_fontHud, "WORLD CIRCUITS  \xE2\x80\xA2  MULTIPLAYER NATIVO", stage.x + 16.0f, stage.y + 14.0f, 10.5f, kGt3Orange, false, 0.8f);
                    drawGt3Text(m_fontDisplay, "THE REAL DRIVING SIMULATOR", stage.x + 16.0f, stage.y + 31.0f, 19.0f, WHITE, false, 0.4f);
                    drawPpBadge(stage.x + 16.0f, stage.y + stage.height - 34.0f, calcCarPp(280, "4WD"));
                }

                const float fx = card.x + leftW + 28.0f;
                const float fw = card.width - leftW - 56.0f;
                drawGt3Text(m_fontHud, "SUPER LICEN\xC3\x87" "A ONLINE", fx, card.y + 24.0f, 11.0f, kGt3Orange, false, 0.9f);
                drawGt3Text(m_fontDisplay, "ACESSAR PADDOCK", fx, card.y + 41.0f, 24.0f, WHITE);
                drawGt3Text(m_fontBody, "Dispute lobbies i.LINK, acumule cr\xC3\xA9" "ditos e colecione carros oficiais.", fx, card.y + 69.0f, 13.0f, kGt3Muted, false);

                if (uiButton({fx, card.y + 98.0f, fw, 38.0f}, "ACESSO R\xC3\x81PIDO COMO VISITANTE  [ENTER]", kGt3Red, mouse, clicked, 13.0f))
                    enqueueJob("POST", "/api/native/auth", "{\"op\":\"guest\"}", true);

                // Seletor segmentado limpo (Entrar vs Criar Licenca)
                const float segY = card.y + 150.0f;
                DrawRectangleRounded({fx, segY, fw, 32.0f}, 0.22f, 6, Color{9, 12, 17, 240});
                if (uiButton({fx + 2.0f, segY + 2.0f, fw * 0.5f - 3.0f, 28.0f}, "J\xC3\x81 TENHO CONTA", kGt3Blue, mouse, clicked, 12.0f, !m_registerMode))
                    m_registerMode = false;
                if (uiButton({fx + fw * 0.5f + 1.0f, segY + 2.0f, fw * 0.5f - 3.0f, 28.0f}, "NOVA LICEN\xC3\x87" "A", kGt3Blue, mouse, clicked, 12.0f, m_registerMode))
                    m_registerMode = true;

                drawInputField({fx, card.y + 208.0f, fw, 34.0f}, "Identifica\xC3\xA7\xC3\xA3o de Usu\xC3\xA1rio", m_inUser, 1, false, mouse, clicked, "Digite seu usu\xC3\xA1rio...");
                float nextY = card.y + 266.0f;
                if (m_registerMode)
                {
                    drawInputField({fx, nextY, fw, 34.0f}, "Nome de Piloto (Exibido nas pistas)", m_inDriver, 3, false, mouse, clicked, "Ex: AyrtonBR");
                    nextY += 56.0f;
                }
                drawInputField({fx, nextY, fw, 34.0f}, "Senha", m_inPass, 2, true, mouse, clicked, "Sua senha...");

                const std::string submitLabel = m_registerMode ? "EMITIR LICEN\xC3\x87" "A E ENTRAR" : "AUTENTICAR PILOTO";
                if (uiButton({fx, nextY + 46.0f, fw, 36.0f}, submitLabel, m_registerMode ? kGt3Red : Color{234, 239, 246, 255}, mouse, clicked, 13.0f, !m_registerMode))
                {
                    if (m_registerMode)
                        enqueueJob("POST", "/api/native/auth",
                                   "{\"op\":\"register\",\"username\":\"" + jsonEscape(m_inUser) +
                                       "\",\"driver_name\":\"" + jsonEscape(m_inDriver) +
                                       "\",\"password\":\"" + jsonEscape(m_inPass) + "\"}",
                                   true);
                    else
                        enqueueJob("POST", "/api/native/auth",
                                   "{\"op\":\"login\",\"username\":\"" + jsonEscape(m_inUser) +
                                       "\",\"password\":\"" + jsonEscape(m_inPass) + "\"}",
                                   true);
                }

                if (!toast.empty() && toastAge < 6.0)
                    drawGt3Text(m_fontBody, toast, fx, card.y + card.height - 24.0f, 12.5f, kGt3Orange, false);
            }

            // ----------------------------------------------------------
            // ABA 0: INICIO (LAYOUT BENTO GT7: VITRINE 3D + SPORT MODE)
            // ----------------------------------------------------------
            void drawTabHome(Rectangle b, const Snapshot &snap, const RoomRow *myRoom, Vector2 mouse, bool clicked)
            {
                const float gap = 14.0f;
                const float stageW = b.width * 0.52f - gap * 0.5f;
                const float rightW = b.width - stageW - gap;

                // COLUNA ESQUERDA (52% Altura Total): Vitrine 3D do Carro Equipado no Paddock!
                const Rectangle heroStage{b.x, b.y, stageW, b.height};
                uiCard(heroStage, kGt3Surf, Color{255, 255, 255, 22}, kGt3Orange, 0.03f);

                drawGt3Text(m_fontHud, "VE\xC3\x8D" "CULO ATUALMENTE EQUIPADO", heroStage.x + 18.0f, heroStage.y + 14.0f, 10.5f, kGt3Orange, false, 0.9f);
                drawGt3Text(m_fontDisplay, truncateText(snap.me.carName, 34), heroStage.x + 18.0f, heroStage.y + 30.0f, 22.0f, WHITE);

                int eqHp = 280;
                std::string eqCat = "Sport";
                for (const auto &g : snap.garage)
                {
                    if (g.carId == snap.me.carId) { eqHp = g.hp; eqCat = g.category; break; }
                }
                drawPpBadge(heroStage.x + heroStage.width - 102.0f, heroStage.y + 18.0f, calcCarPp(eqHp, "FR"));

                const float footBtnY = heroStage.y + heroStage.height - 46.0f;
                const Rectangle vpRec{heroStage.x + 12.0f, heroStage.y + 60.0f, heroStage.width - 24.0f, std::max(140.0f, footBtnY - (heroStage.y + 72.0f))};
                drawShowroomViewport(vpRec, snap.me.carId, eqCat, snap, true, mouse, true);

                // Telemetria discreta sobre o canto inferior esquerdo do estudio 3D
                drawBadge(vpRec.x + 10.0f, vpRec.y + 10.0f, eqCat + "  \xE2\x80\xA2  " + std::to_string(eqHp) + " HP", Color{10, 13, 19, 215}, kGt3Silver, 10.5f);

                const float hwBtn = (heroStage.width - 36.0f) * 0.5f;
                if (uiButton({heroStage.x + 12.0f, footBtnY, hwBtn, 34.0f}, "TROCAR NA GARAGEM", kGt3Blue, mouse, clicked, 12.5f))
                    switchTab(3);
                if (uiButton({heroStage.x + 24.0f + hwBtn, footBtnY, hwBtn, 34.0f}, "CONCESSION\xC3\x81RIA 3D", kGt3Orange, mouse, clicked, 12.5f))
                    switchTab(2);

                // COLUNA DIREITA TOPO: Sport Mode (Partida Rapida + Criar Sala + Codigo)
                const float rx = b.x + stageW + gap;
                const float sportH = std::min(198.0f, b.height * 0.44f);
                const Rectangle sportCard{rx, b.y, rightW, sportH};
                uiCard(sportCard, kGt3Surf, Color{255, 255, 255, 22}, kGt3Red, 0.03f);

                drawGt3Text(m_fontHud, "SPORT MODE  \xE2\x80\xA2  MATCHMAKING & LOBBIES", sportCard.x + 18.0f, sportCard.y + 14.0f, 10.5f, kGt3Red, false, 0.9f);
                drawGt3Text(m_fontDisplay, myRoom ? ("EM SALA: " + truncateText(myRoom->name, 24)) : "ENTRAR NA PISTA AGORA",
                            sportCard.x + 18.0f, sportCard.y + 31.0f, 21.0f, WHITE);
                drawGt3Text(m_fontBody,
                            myRoom ? ("Circuito: " + myRoom->track + " (" + std::to_string(myRoom->laps) + " voltas)")
                                   : "Entre direto na pr\xC3\xB3xima corrida ou configure um lobby personalizado.",
                            sportCard.x + 18.0f, sportCard.y + 58.0f, 13.0f, kGt3Muted, false);

                const float actBtnW = (rightW - 46.0f) * 0.5f;
                const float actBtnY = sportCard.y + 88.0f;
                if (uiButton({sportCard.x + 18.0f, actBtnY, actBtnW, 38.0f}, myRoom ? "ABRIR MEU LOBBY" : "PARTIDA R\xC3\x81PIDA", kGt3Red, mouse, clicked, 13.0f))
                {
                    if (!myRoom)
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"quick_match\"}");
                    m_tab = 1;
                }
                if (uiButton({sportCard.x + 28.0f + actBtnW, actBtnY, actBtnW, 38.0f}, "+ CRIAR LOBBY", kGt3Blue, mouse, clicked, 13.0f))
                {
                    m_roomSubTab = 1;
                    m_tab = 1;
                }

                // Barra integrada de acesso rapido por codigo de sala
                const float codeY = sportCard.y + sportCard.height - 46.0f;
                drawInputField({sportCard.x + 18.0f, codeY, rightW - 158.0f, 32.0f}, "", m_inRoomCode, 5, false, mouse, clicked, "C\xC3\xB3" "digo de sala (ex: GT3-AB12)");
                if (uiButton({sportCard.x + rightW - 132.0f, codeY, 114.0f, 32.0f}, "ENTRAR", kGt3Blue, mouse, clicked, 12.5f) && !m_inRoomCode.empty())
                {
                    enqueueJob("POST", "/api/native/action", "{\"op\":\"join_by_code\",\"code\":\"" + jsonEscape(m_inRoomCode) + "\"}");
                    m_inRoomCode.clear();
                    m_tab = 1;
                }

                // COLUNA DIREITA FUNDO: Lobbies Abertos em Tempo Real
                const float listY = b.y + sportH + gap;
                const float listH = b.height - sportH - gap;
                const Rectangle roomsCard{rx, listY, rightW, listH};
                uiCard(roomsCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);

                drawGt3Text(m_fontHud, "LOBBIES ATIVOS (" + std::to_string(snap.rooms.size()) + ")", roomsCard.x + 18.0f, roomsCard.y + 14.0f, 11.5f, kGt3Silver, false, 0.7f);
                if (uiButton({roomsCard.x + roomsCard.width - 114.0f, roomsCard.y + 9.0f, 96.0f, 25.0f}, "Ver todos \xE2\x86\x92", kGt3Blue, mouse, clicked, 11.5f))
                {
                    m_roomSubTab = 0;
                    m_tab = 1;
                }

                float ry = roomsCard.y + 44.0f;
                if (snap.rooms.empty())
                {
                    drawGt3Text(m_fontBody, "Nenhum lobby p\xC3\xBAblico aguardando pilotos no momento.", roomsCard.x + 18.0f, ry + 14.0f, 13.5f, kGt3Muted, false);
                    drawGt3Text(m_fontBody, "Use PARTIDA R\xC3\x81PIDA ou + CRIAR LOBBY acima para abrir uma sess\xC3\xA3o.", roomsCard.x + 18.0f, ry + 36.0f, 12.5f, Color{108, 120, 140, 220}, false);
                }
                else
                {
                    for (size_t i = 0; i < snap.rooms.size() && ry + 48.0f < roomsCard.y + roomsCard.height - 8.0f; ++i)
                    {
                        const auto &r = snap.rooms[i];
                        const Rectangle rr{roomsCard.x + 14.0f, ry, roomsCard.width - 28.0f, 44.0f};
                        DrawRectangleRounded(rr, 0.16f, 4, (i % 2 == 0) ? kGt3RowBg : kGt3RowAlt);
                        DrawRectangleRoundedLinesEx(rr, 0.16f, 4, 1.0f, Color{255, 255, 255, 14});
                        drawGt3Text(m_fontHud, truncateText(r.name, 24) + "  [" + r.code + "]", rr.x + 12.0f, rr.y + 6.0f, 13.5f, WHITE, false);
                        std::string meta = r.track + " \xE2\x80\xA2 " + std::to_string(r.laps) + "v \xE2\x80\xA2 " + std::to_string(r.count) + "/" + std::to_string(r.maxPlayers) + " pilotos";
                        if (r.entryFee > 0) meta += " \xE2\x80\xA2 Pr\xC3\xAAmio " + formatCredits(r.prizePool);
                        drawGt3Text(m_fontBody, truncateText(meta, 52), rr.x + 12.0f, rr.y + 24.0f, 12.0f, r.entryFee > 0 ? kGt3Orange : kGt3Muted, false);
                        if (uiButton({rr.x + rr.width - 88.0f, rr.y + 8.0f, 76.0f, 28.0f}, "Entrar", kGt3Red, mouse, clicked, 12.0f))
                        {
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"join_room\",\"room_id\":\"" + jsonEscape(r.id) + "\"}");
                            m_tab = 1;
                        }
                        ry += 50.0f;
                    }
                }
            }

            // ----------------------------------------------------------
            // ABA 1: LOBBIES (EXPLORAR / CRIAR LOBBY / SALA DE CORRIDA)
            // ----------------------------------------------------------
            void drawTabRooms(Rectangle b, const Snapshot &snap, const RoomRow *myRoom, Vector2 mouse, bool clicked)
            {
                static const char *kTracks[14] = {
                    "Mid-Field Raceway", "Trial Mountain", "Deep Forest Raceway", "Grand Valley Speedway",
                    "Laguna Seca Raceway", "Tokyo R246", "Seattle Circuit", "Special Stage Route 5",
                    "Apricot Hill Raceway", "Super Speedway", "Cote d'Azur", "Rome Circuit", "Autumn Ring", "Test Course"
                };
                static const char *kTrackMeta[14] = {
                    "Original \xE2\x80\xA2 3.56 km \xE2\x80\xA2 R\xC3\xA1pido e t\xC3\xA9" "cnico", "Original \xE2\x80\xA2 3.98 km \xE2\x80\xA2 Curvas em S",
                    "Original \xE2\x80\xA2 3.60 km \xE2\x80\xA2 Floresta & t\xC3\xBAneis", "Original \xE2\x80\xA2 4.94 km \xE2\x80\xA2 Circuito cl\xC3\xA1ssico",
                    "EUA \xE2\x80\xA2 3.60 km \xE2\x80\xA2 Saca-Rolhas famoso", "Jap\xC3\xA3o \xE2\x80\xA2 5.12 km \xE2\x80\xA2 Urbano de alta velocidade",
                    "EUA \xE2\x80\xA2 3.82 km \xE2\x80\xA2 Ruas com saltos", "Jap\xC3\xA3o \xE2\x80\xA2 3.78 km \xE2\x80\xA2 Circuito noturno",
                    "Original \xE2\x80\xA2 3.86 km \xE2\x80\xA2 Fluxo equilibrado", "EUA \xE2\x80\xA2 2.41 km \xE2\x80\xA2 Oval de alt\xC3\xADssima veloc.",
                    "M\xC3\xB4naco \xE2\x80\xA2 3.35 km \xE2\x80\xA2 Rua t\xC3\xA9" "cnica de GP", "It\xC3\xA1lia \xE2\x80\xA2 3.96 km \xE2\x80\xA2 Ruas hist\xC3\xB3ricas",
                    "Original \xE2\x80\xA2 2.95 km \xE2\x80\xA2 T\xC3\xA9" "cnico e fluido", "Original \xE2\x80\xA2 10.34 km \xE2\x80\xA2 Velocidade m\xC3\xA1xima"
                };
                static const int kLapOpts[4] = {1, 3, 5, 10};
                static const int kBetOpts[4] = {0, 2000, 5000, 10000};
                static const int kHpOpts[4] = {0, 250, 350, 500};

                if (!myRoom)
                {
                    if (uiButton({b.x, b.y, 172.0f, 30.0f}, "LOBBIES ABERTOS", kGt3Blue, mouse, clicked, 12.0f, m_roomSubTab == 0))
                        m_roomSubTab = 0;
                    if (uiButton({b.x + 180.0f, b.y, 182.0f, 30.0f}, "+ CONFIGURAR LOBBY", kGt3Blue, mouse, clicked, 12.0f, m_roomSubTab == 1))
                        m_roomSubTab = 1;
                    if (uiButton({b.x + b.width - 168.0f, b.y, 168.0f, 30.0f}, "PARTIDA R\xC3\x81PIDA", kGt3Red, mouse, clicked, 12.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"quick_match\"}");

                    const Rectangle area{b.x, b.y + 40.0f, b.width, b.height - 40.0f};
                    if (m_roomSubTab == 1)
                    {
                        const float gap = 14.0f;
                        const float colW = (area.width - gap) * 0.5f;
                        const Rectangle leftCard{area.x, area.y, colW, area.height};
                        const Rectangle rightCard{area.x + colW + gap, area.y, colW, area.height};

                        uiCard(leftCard, kGt3Surf, Color{255, 255, 255, 20}, kGt3Orange, 0.03f);
                        drawGt3Text(m_fontHud, "ETAPA 01  \xE2\x80\xA2  SELE\xC3\x87\xC3\x83O DE CIRCUITO", leftCard.x + 18.0f, leftCard.y + 14.0f, 11.0f, kGt3Orange, false, 0.8f);

                        const Rectangle mapBox{leftCard.x + 18.0f, leftCard.y + 40.0f, leftCard.width - 36.0f, std::min(168.0f, leftCard.height - 150.0f)};
                        DrawRectangleRounded(mapBox, 0.04f, 6, Color{10, 13, 19, 248});
                        DrawRectangleRoundedLinesEx(mapBox, 0.04f, 6, 1.0f, Color{255, 255, 255, 20});
                        drawTrackSilhouette(mapBox, m_cfgTrackIdx);

                        const float infoY = mapBox.y + mapBox.height + 14.0f;
                        drawGt3Text(m_fontDisplay, kTracks[m_cfgTrackIdx], leftCard.x + 18.0f, infoY, 21.0f, WHITE);
                        drawGt3Text(m_fontBody, kTrackMeta[m_cfgTrackIdx], leftCard.x + 18.0f, infoY + 26.0f, 13.0f, kGt3Muted, false);
                        drawGt3Text(m_fontHud, "CIRCUITO " + std::to_string(m_cfgTrackIdx + 1) + " / 14", leftCard.x + 18.0f, infoY + 46.0f, 11.0f, kGt3Orange, false, 0.6f);

                        const float navBtnY = leftCard.y + leftCard.height - 46.0f;
                        const float navBtnW = (leftCard.width - 48.0f) * 0.5f;
                        if (uiButton({leftCard.x + 18.0f, navBtnY, navBtnW, 32.0f}, "\xE2\x86\x90  ANTERIOR", kGt3Blue, mouse, clicked, 12.0f))
                            m_cfgTrackIdx = (m_cfgTrackIdx + 13) % 14;
                        if (uiButton({leftCard.x + 30.0f + navBtnW, navBtnY, navBtnW, 32.0f}, "PR\xC3\x93XIMO  \xE2\x86\x92", kGt3Blue, mouse, clicked, 12.0f))
                            m_cfgTrackIdx = (m_cfgTrackIdx + 1) % 14;

                        uiCard(rightCard, kGt3Surf, Color{255, 255, 255, 20}, kGt3Red, 0.03f);
                        drawGt3Text(m_fontHud, "ETAPA 02  \xE2\x80\xA2  REGULAMENTO & PREMIA\xC3\x87\xC3\x83O", rightCard.x + 18.0f, rightCard.y + 14.0f, 11.0f, kGt3Red, false, 0.8f);

                        float ry = rightCard.y + 42.0f;
                        const float rw = rightCard.width - 36.0f;
                        const float bw4 = (rw - 18.0f) / 4.0f;

                        drawGt3Text(m_fontBody, "Dura\xC3\xA7\xC3\xA3o da Prova (Voltas)", rightCard.x + 18.0f, ry, 12.5f, kGt3Muted, false);
                        ry += 18.0f;
                        for (int i = 0; i < 4; ++i)
                        {
                            if (uiButton({rightCard.x + 18.0f + i * (bw4 + 6.0f), ry, bw4, 28.0f},
                                         std::to_string(kLapOpts[i]) + (kLapOpts[i] == 1 ? " volta" : " voltas"), kGt3Blue, mouse, clicked, 12.0f, m_cfgLapIdx == i))
                                m_cfgLapIdx = i;
                        }

                        ry += 38.0f;
                        drawGt3Text(m_fontBody, "Inscri\xC3\xA7\xC3\xA3o / Bolsa de Pr\xC3\xAAmios", rightCard.x + 18.0f, ry, 12.5f, kGt3Muted, false);
                        ry += 18.0f;
                        for (int i = 0; i < 4; ++i)
                        {
                            std::string bl = (kBetOpts[i] == 0) ? "Livre" : formatCredits(kBetOpts[i]);
                            if (uiButton({rightCard.x + 18.0f + i * (bw4 + 6.0f), ry, bw4, 28.0f},
                                         bl, kGt3Blue, mouse, clicked, 11.5f, m_cfgBetIdx == i))
                                m_cfgBetIdx = i;
                        }

                        ry += 38.0f;
                        const float bw3 = (rw - 12.0f) / 3.0f;
                        if (uiButton({rightCard.x + 18.0f, ry, bw3, 30.0f}, m_cfgRollingStart ? "Largada: Lan\xC3\xA7" "ada" : "Largada: Grid", kGt3Blue, mouse, clicked, 11.5f))
                            m_cfgRollingStart = !m_cfgRollingStart;
                        if (uiButton({rightCard.x + 24.0f + bw3, ry, bw3, 30.0f}, m_cfgCollisions ? "Colis\xC3\xB5" "es: Ativas" : "Colis\xC3\xB5" "es: Fantasma", m_cfgCollisions ? kGt3Green : kGt3Blue, mouse, clicked, 11.5f))
                            m_cfgCollisions = !m_cfgCollisions;
                        const std::string hpLbl = (kHpOpts[m_cfgHpIdx] == 0) ? "BoP: Livre" : ("M\xC3\xA1x " + std::to_string(kHpOpts[m_cfgHpIdx]) + " HP");
                        if (uiButton({rightCard.x + 30.0f + bw3 * 2.0f, ry, bw3, 30.0f}, hpLbl, kGt3Blue, mouse, clicked, 11.5f))
                            m_cfgHpIdx = (m_cfgHpIdx + 1) % 4;

                        ry += 40.0f;
                        const int estPool = kBetOpts[m_cfgBetIdx] * 6;
                        DrawRectangleRounded({rightCard.x + 18.0f, ry, rw, 44.0f}, 0.14f, 4, Color{11, 14, 20, 240});
                        DrawRectangleRoundedLinesEx({rightCard.x + 18.0f, ry, rw, 44.0f}, 0.14f, 4, 1.0f, Color{255, 255, 255, 16});
                        if (kBetOpts[m_cfgBetIdx] > 0)
                        {
                            drawGt3Text(m_fontHud, "BOLSA ESTIMADA (6 PILOTOS):  " + formatCredits(estPool), rightCard.x + 28.0f, ry + 7.0f, 12.5f, kGt3Orange);
                            drawGt3Text(m_fontBody, "1\xC2\xBA: 60% (" + formatCredits(estPool * 60 / 100) + ")   \xE2\x80\xA2   2\xC2\xBA: 25%   \xE2\x80\xA2   3\xC2\xBA: 15%", rightCard.x + 28.0f, ry + 25.0f, 12.0f, kGt3Muted, false);
                        }
                        else
                        {
                            drawGt3Text(m_fontHud, "PREMIA\xC3\x87\xC3\x83O PADR\xC3\x83O FIA / GT ONLINE", rightCard.x + 28.0f, ry + 7.0f, 12.5f, kGt3Silver);
                            drawGt3Text(m_fontBody, "1\xC2\xBA: Cr. 10.000   \xE2\x80\xA2   2\xC2\xBA: Cr. 7.000   \xE2\x80\xA2   3\xC2\xBA: Cr. 5.000", rightCard.x + 28.0f, ry + 25.0f, 12.0f, kGt3Muted, false);
                        }

                        auto makeCreatePayload = [&](bool priv) -> std::string
                        {
                            return std::string("{\"op\":\"create_room\",\"is_private\":") + (priv ? "true" : "false") +
                                   ",\"track_name\":\"" + kTracks[m_cfgTrackIdx] +
                                   "\",\"laps\":" + std::to_string(kLapOpts[m_cfgLapIdx]) +
                                   ",\"entry_fee\":" + std::to_string(kBetOpts[m_cfgBetIdx]) +
                                   ",\"start_type\":\"" + (m_cfgRollingStart ? "rolling" : "standing") +
                                   "\",\"collisions\":" + (m_cfgCollisions ? "true" : "false") +
                                   ",\"hp_limit\":" + std::to_string(kHpOpts[m_cfgHpIdx]) + "}";
                        };
                        const float cBtnY = rightCard.y + rightCard.height - 46.0f;
                        const float cBtnW = (rw - 10.0f) * 0.5f;
                        if (uiButton({rightCard.x + 18.0f, cBtnY, cBtnW, 34.0f}, "ABRIR LOBBY P\xC3\x9ABLICO", kGt3Red, mouse, clicked, 12.5f))
                        {
                            enqueueJob("POST", "/api/native/action", makeCreatePayload(false));
                            m_roomSubTab = 0;
                        }
                        if (uiButton({rightCard.x + 28.0f + cBtnW, cBtnY, cBtnW, 34.0f}, "LOBBY PRIVADO (C\xC3\x93" "DIGO)", kGt3Blue, mouse, clicked, 12.5f))
                        {
                            enqueueJob("POST", "/api/native/action", makeCreatePayload(true));
                            m_roomSubTab = 0;
                        }
                        return;
                    }

                    uiCard(area, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                    float y = area.y + 16.0f;
                    if (snap.rooms.empty())
                    {
                        drawGt3Text(m_fontDisplay, "NENHUM LOBBY ABERTO NO MOMENTO", area.x + 24.0f, y + 20.0f, 20.0f, kGt3Silver);
                        drawGt3Text(m_fontBody, "Clique em '+ CONFIGURAR LOBBY' ou 'PARTIDA R\xC3\x81PIDA' acima para iniciar uma sess\xC3\xA3o.", area.x + 24.0f, y + 50.0f, 14.0f, kGt3Muted, false);
                        return;
                    }
                    for (int i = m_scroll; i < static_cast<int>(snap.rooms.size()) && y + 58.0f < area.y + area.height - 10.0f; ++i)
                    {
                        const auto &r = snap.rooms[static_cast<size_t>(i)];
                        const Rectangle rc{area.x + 14.0f, y, area.width - 28.0f, 54.0f};
                        DrawRectangleRounded(rc, 0.14f, 4, (i % 2 == 0) ? kGt3RowBg : kGt3RowAlt);
                        DrawRectangleRoundedLinesEx(rc, 0.14f, 4, 1.0f, r.entryFee > 0 ? Color{229, 184, 105, 70} : Color{255, 255, 255, 16});

                        drawGt3Text(m_fontHud, r.name + "   [" + r.code + "]", rc.x + 16.0f, rc.y + 8.0f, 14.5f, WHITE);
                        std::string sub = r.track + "  \xE2\x80\xA2  " + std::to_string(r.laps) + " voltas  \xE2\x80\xA2  " +
                                          std::to_string(r.count) + "/" + std::to_string(r.maxPlayers) + " pilotos  \xE2\x80\xA2  " +
                                          (r.startType == "rolling" ? "Lan\xC3\xA7" "ada" : "Grid") +
                                          (r.collisions ? "  \xE2\x80\xA2  Colis\xC3\xB5" "es" : "  \xE2\x80\xA2  Fantasma");
                        if (r.hpLimit > 0) sub += "  \xE2\x80\xA2  M\xC3\xA1x " + std::to_string(r.hpLimit) + " HP";
                        drawGt3Text(m_fontBody, sub, rc.x + 16.0f, rc.y + 30.0f, 12.5f, kGt3Muted, false);

                        if (r.entryFee > 0)
                            drawBadge(rc.x + rc.width - 336.0f, rc.y + 16.0f, "PR\xC3\x8AMIO " + formatCredits(r.prizePool), Color{34, 29, 22, 240}, kGt3Orange, 11.0f);
                        if (r.allowSpectators && uiButton({rc.x + rc.width - 190.0f, rc.y + 12.0f, 82.0f, 30.0f}, "Assistir", kGt3Blue, mouse, clicked, 12.0f))
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"join_room\",\"room_id\":\"" + jsonEscape(r.id) + "\",\"as_spectator\":true}");
                        if (uiButton({rc.x + rc.width - 100.0f, rc.y + 12.0f, 88.0f, 30.0f}, "ENTRAR", kGt3Red, mouse, clicked, 12.5f))
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"join_room\",\"room_id\":\"" + jsonEscape(r.id) + "\"}");
                        y += 62.0f;
                    }
                    return;
                }

                // DENTRO DO LOBBY DE CORRIDA
                const bool isHost = (myRoom->hostId == snap.me.id);
                const Rectangle topCard{b.x, b.y, b.width, 94.0f};
                uiCard(topCard, kGt3Surf, Color{255, 255, 255, 22}, kGt3Red, 0.03f);

                drawGt3Text(m_fontDisplay, myRoom->name + "   [" + myRoom->code + "]", topCard.x + 18.0f, topCard.y + 10.0f, 20.0f, WHITE);
                std::string info = myRoom->track + "  \xE2\x80\xA2  " + std::to_string(myRoom->laps) + " voltas  \xE2\x80\xA2  " +
                                   (myRoom->startType == "rolling" ? "Largada Lan\xC3\xA7" "ada" : "Largada no Grid") +
                                   (myRoom->collisions ? "  \xE2\x80\xA2  Colis\xC3\xB5" "es Ativas" : "  \xE2\x80\xA2  Fantasma");
                if (myRoom->entryFee > 0)
                    info += "  \xE2\x80\xA2  BOLSA: " + formatCredits(myRoom->prizePool) + " (60/25/15%)";
                drawGt3Text(m_fontBody, info, topCard.x + 18.0f, topCard.y + 34.0f, 13.0f, myRoom->entryFee > 0 ? kGt3Orange : kGt3Muted, false);

                const float actY = topCard.y + 56.0f;
                const float actW = topCard.width - 36.0f;
                if (isHost)
                {
                    const float bw = (actW - 40.0f) / 6.0f;
                    if (uiButton({topCard.x + 18.0f, actY, bw, 28.0f}, "INICIAR LARGADA", kGt3Red, mouse, clicked, 11.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"start_race\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\"}");
                    if (uiButton({topCard.x + 26.0f + bw, actY, bw, 28.0f}, "SOLO VS 5 IA", kGt3Orange, mouse, clicked, 11.5f))
                    {
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"start_bot_race\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\",\"bot_count\":5}");
                        m_lastAppliedIlinkSig.clear();
                        setToast("Modo Solo vs 5 IA ativo! Entre em Corrida Unica no GT3 e retorne (F10) ao final.");
                        closeToGame();
                    }
                    if (uiButton({topCard.x + 34.0f + bw * 2.0f, actY, bw, 28.0f}, "ENCERRAR / PAGAR", kGt3Green, mouse, clicked, 11.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"finish_race\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\"}");
                    if (uiButton({topCard.x + 42.0f + bw * 3.0f, actY, bw, 28.0f}, "NOVA BATERIA", kGt3Blue, mouse, clicked, 11.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"rematch\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\"}");
                    if (uiButton({topCard.x + 50.0f + bw * 4.0f, actY, bw, 28.0f}, "IR PARA PISTA", kGt3Blue, mouse, clicked, 11.5f))
                    {
                        m_lastAppliedIlinkSig.clear();
                        applyIlinkPeersFromSnapshot(snap);
                        closeToGame();
                    }
                    if (uiButton({topCard.x + 58.0f + bw * 5.0f, actY, bw, 28.0f}, "DEIXAR LOBBY", Color{136, 22, 34, 240}, mouse, clicked, 11.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"leave_room\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\"}");
                }
                else
                {
                    bool myReady = false;
                    for (const auto &m : snap.members) if (m.userId == snap.me.id) myReady = m.ready;
                    const float bw = (actW - 16.0f) / 3.0f;
                    std::string rLabel = myReady ? "CANCELAR CONFIRMA\xC3\x87\xC3\x83O" : (myRoom->entryFee > 0 ? "CONFIRMAR INSCRI\xC3\x87\xC3\x83O" : "PRONTO PARA CORRER");
                    if (uiButton({topCard.x + 18.0f, actY, bw, 28.0f}, rLabel, myReady ? kGt3Blue : kGt3Green, mouse, clicked, 12.0f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"toggle_ready\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\",\"ready\":" + (myReady ? "false" : "true") + "}");
                    if (uiButton({topCard.x + 26.0f + bw, actY, bw, 28.0f}, "IR PARA PISTA", kGt3Blue, mouse, clicked, 12.0f))
                    {
                        m_lastAppliedIlinkSig.clear();
                        applyIlinkPeersFromSnapshot(snap);
                        closeToGame();
                    }
                    if (uiButton({topCard.x + 34.0f + bw * 2.0f, actY, bw, 28.0f}, "DEIXAR LOBBY", Color{136, 22, 34, 240}, mouse, clicked, 12.0f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"leave_room\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\"}");
                }

                const float gap = 12.0f;
                const float botY = b.y + 106.0f;
                const float botH = b.height - 106.0f;
                const float pW = b.width * 0.44f - gap * 0.5f;
                const float cW = b.width - pW - gap;

                const Rectangle pCard{b.x, botY, pW, botH};
                uiCard(pCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "GRID DE LARGADA (" + std::to_string(snap.members.size()) + "/" + std::to_string(myRoom->maxPlayers) + ")", pCard.x + 16.0f, pCard.y + 13.0f, 11.5f, kGt3Muted, false, 0.8f);
                float py = pCard.y + 40.0f;
                for (const auto &m : snap.members)
                {
                    if (py + 38.0f >= pCard.y + pCard.height - 8.0f) break;
                    DrawRectangleRounded({pCard.x + 12.0f, py, pCard.width - 24.0f, 34.0f}, 0.16f, 4, kGt3RowBg);
                    DrawRectangleRoundedLinesEx({pCard.x + 12.0f, py, pCard.width - 24.0f, 34.0f}, 0.16f, 4, 1.0f, Color{255, 255, 255, 14});
                    drawGt3Text(m_fontHud, (m.isHost ? "HOST  \xE2\x80\xA2  " : "") + truncateText(m.driverName, 20), pCard.x + 22.0f, py + 9.0f, 13.5f, WHITE, false);
                    drawBadge(pCard.x + pCard.width - 96.0f, py + 7.0f, m.ready ? "PRONTO" : "BOX",
                              m.ready ? Color{16, 48, 36, 240} : Color{26, 32, 44, 240}, m.ready ? kGt3Green : kGt3Muted, 10.5f);
                    py += 40.0f;
                }
                if (isHost && snap.members.size() == 1 && py + 62.0f < pCard.y + pCard.height - 6.0f)
                {
                    const Rectangle botBox{pCard.x + 12.0f, py + 6.0f, pCard.width - 24.0f, 54.0f};
                    DrawRectangleRounded(botBox, 0.14f, 4, Color{22, 26, 34, 235});
                    DrawRectangleRoundedLinesEx(botBox, 0.14f, 4, 1.0f, Color{229, 184, 105, 65});
                    drawGt3Text(m_fontHud, "Treino Premiado contra IA dispon\xC3\xADvel", botBox.x + 12.0f, botBox.y + 8.0f, 12.5f, kGt3Orange, false);
                    drawGt3Text(m_fontBody, "Use SOLO VS 5 IA acima para correr agora mesmo e ganhar Cr.", botBox.x + 12.0f, botBox.y + 28.0f, 11.5f, kGt3Muted, false);
                }

                const Rectangle cCard{b.x + pW + gap, botY, cW, botH};
                uiCard(cCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "COMUNICA\xC3\x87\xC3\x83O DE PISTA", cCard.x + 16.0f, cCard.y + 13.0f, 11.5f, kGt3Muted, false, 0.8f);

                const Rectangle msgBox{cCard.x + 12.0f, cCard.y + 38.0f, cCard.width - 24.0f, cCard.height - 116.0f};
                DrawRectangleRounded(msgBox, 0.04f, 4, Color{9, 12, 17, 245});
                DrawRectangleRoundedLinesEx(msgBox, 0.04f, 4, 1.0f, Color{255, 255, 255, 14});
                float cy = msgBox.y + 8.0f;
                const size_t startIdx = snap.chat.size() > 8 ? snap.chat.size() - 8 : 0;
                for (size_t i = startIdx; i < snap.chat.size() && cy + 20.0f < msgBox.y + msgBox.height; ++i)
                {
                    const auto &c = snap.chat[i];
                    std::string cl = c.isSystem ? ("\xE2\x80\xA2  " + c.message) : (c.sender + ":  " + c.message);
                    drawGt3Text(m_fontBody, truncateText(cl, 64), msgBox.x + 12.0f, cy, 13.0f, c.isSystem ? kGt3Orange : kGt3Silver, false);
                    cy += 21.0f;
                }

                const float qy = cCard.y + cCard.height - 70.0f;
                const float qw = (cCard.width - 36.0f) / 3.0f;
                if (uiButton({cCard.x + 12.0f, qy, qw, 24.0f}, "Boa corrida!", kGt3Blue, mouse, clicked, 11.5f))
                    enqueueJob("POST", "/api/native/action", "{\"op\":\"chat\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\",\"message\":\"Boa corrida a todos!\"}");
                if (uiButton({cCard.x + 18.0f + qw, qy, qw, 24.0f}, "Pronto no grid", kGt3Blue, mouse, clicked, 11.5f))
                    enqueueJob("POST", "/api/native/action", "{\"op\":\"chat\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\",\"message\":\"Estou pronto para a largada!\"}");
                if (uiButton({cCard.x + 24.0f + qw * 2.0f, qy, qw, 24.0f}, "Vamos revanche", kGt3Blue, mouse, clicked, 11.5f))
                    enqueueJob("POST", "/api/native/action", "{\"op\":\"chat\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\",\"message\":\"Vamos revanche!\"}");

                drawInputField({cCard.x + 12.0f, cCard.y + cCard.height - 40.0f, cCard.width - 108.0f, 30.0f}, "", m_inChat, 4, false, mouse, clicked, "Enviar mensagem ao lobby...");
                const bool sendEnter = (m_focusField == 4 && IsKeyPressed(KEY_ENTER));
                if ((sendEnter || uiButton({cCard.x + cCard.width - 90.0f, cCard.y + cCard.height - 40.0f, 78.0f, 30.0f}, "Enviar", kGt3Red, mouse, clicked, 12.0f)) && !m_inChat.empty())
                {
                    enqueueJob("POST", "/api/native/action",
                               "{\"op\":\"chat\",\"room_id\":\"" + jsonEscape(myRoom->id) +
                                   "\",\"message\":\"" + jsonEscape(m_inChat) + "\"}");
                    m_inChat.clear();
                }
            }

            // ----------------------------------------------------------
            // ABA 2: CONCESSIONARIA 3D (BRAND CENTRAL SHOWROOM + FICHA PP)
            // ----------------------------------------------------------
            void drawTabShop(Rectangle b, const Snapshot &snap, Vector2 mouse, bool clicked)
            {
                static const char *kShopTabs[4] = {
                    "Cat\xC3\xA1logo Completo",
                    "Esportivos de Rua",
                    "GT & Prot\xC3\xB3tipos",
                    "Tuning & Rodas"
                };
                float fx = b.x;
                for (int i = 0; i < 4; ++i)
                {
                    const float fw = (i == 0) ? 156.0f : 144.0f;
                    if (uiButton({fx, b.y, fw, 30.0f}, kShopTabs[i], kGt3Blue, mouse, clicked, 12.0f, m_shopFilter == i))
                    {
                        m_shopFilter = i;
                        m_scroll = 0;
                        m_selIndex = 0;
                        m_carYawVel = 42.0f;
                    }
                    fx += fw + 8.0f;
                }

                const float startY = b.y + 40.0f;
                const float availH = b.height - 40.0f;

                if (m_shopFilter == 3)
                {
                    const float gap = 12.0f;
                    const float colW = (b.width - gap) * 0.5f;
                    const float cardH = 84.0f;
                    const int maxRows = std::max(1, static_cast<int>(availH / (cardH + 10.0f)));
                    const int perPage = maxRows * 2;
                    if (uiButton({b.x + b.width - 152.0f, b.y, 72.0f, 30.0f}, "\xE2\x86\x90 Ant", kGt3Blue, mouse, clicked, 12.0f))
                        m_scroll = std::max(0, m_scroll - 4);
                    if (uiButton({b.x + b.width - 74.0f, b.y, 74.0f, 30.0f}, "Pr\xC3\xB3x \xE2\x86\x92", kGt3Blue, mouse, clicked, 12.0f))
                        m_scroll += 4;

                    const int total = static_cast<int>(snap.shopItems.size());
                    m_scroll = std::min(m_scroll, std::max(0, total - perPage));
                    for (int idx = 0; idx < perPage && (m_scroll + idx) < total; ++idx)
                    {
                        const auto &it = snap.shopItems[static_cast<size_t>(m_scroll + idx)];
                        const int col = idx % 2;
                        const int row = idx / 2;
                        const Rectangle rc{b.x + col * (colW + gap), startY + row * (cardH + 10.0f), colW, cardH};
                        uiCard(rc, kGt3Surf, Color{255, 255, 255, 20}, it.owned ? kGt3Green : kGt3Orange, 0.04f);
                        drawBadge(rc.x + 14.0f, rc.y + 10.0f, it.category, Color{22, 27, 38, 240}, kGt3Orange, 10.0f);
                        drawGt3Text(m_fontHud, truncateText(it.name, 30), rc.x + 14.0f, rc.y + 33.0f, 15.0f, WHITE);
                        drawGt3Text(m_fontBody, truncateText(it.desc, 46), rc.x + 14.0f, rc.y + 54.0f, 12.0f, kGt3Muted, false);
                        const std::string pStr = formatCredits(it.price);
                        drawGt3Text(m_fontDisplay, pStr, rc.x + rc.width - measureGt3Text(m_fontDisplay, pStr, 16.5f) - 14.0f, rc.y + 12.0f, 16.5f, kGt3Orange);
                        if (it.owned)
                            drawBadge(rc.x + rc.width - 104.0f, rc.y + 45.0f, "INSTALADO", Color{16, 48, 36, 240}, kGt3Green, 10.5f);
                        else if (uiButton({rc.x + rc.width - 106.0f, rc.y + 43.0f, 92.0f, 28.0f}, "ADQUIRIR", kGt3Red, mouse, clicked, 12.0f))
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"buy_item\",\"item_id\":\"" + jsonEscape(it.itemId) + "\"}");
                    }
                    return;
                }

                std::vector<const ShopRow *> filtered;
                for (const auto &c : snap.shop)
                {
                    if (m_shopFilter == 1 && c.price > 45000) continue;
                    if (m_shopFilter == 2 && c.price < 120000) continue;
                    filtered.push_back(&c);
                }
                if (filtered.empty())
                {
                    uiCard({b.x, startY, b.width, availH}, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                    drawGt3Text(m_fontDisplay, "NENHUM VE\xC3\x8D" "CULO NESTA CATEGORIA", b.x + 24.0f, startY + 28.0f, 20.0f, kGt3Silver);
                    return;
                }

                const int total = static_cast<int>(filtered.size());
                m_selIndex = std::clamp(m_selIndex, 0, total - 1);
                const ShopRow &selCar = *filtered[static_cast<size_t>(m_selIndex)];

                const float gap = 14.0f;
                const float leftW = b.width * 0.58f - gap * 0.5f;
                const float rightW = b.width - leftW - gap;

                // ESQUERDA: Estudio Brand Central 3D + Ficha Tecnica de Precisao
                const Rectangle showCard{b.x, startY, leftW, availH};
                uiCard(showCard, kGt3Surf, Color{255, 255, 255, 22}, kGt3Red, 0.03f);

                const float stageH = std::max(168.0f, showCard.height * 0.56f);
                const Rectangle stageRec{showCard.x + 12.0f, showCard.y + 12.0f, showCard.width - 24.0f, stageH};
                drawShowroomViewport(stageRec, selCar.carId, selCar.category, snap, false, mouse, true);

                // Tag oficial PP + Tracao + Categoria estilo GT7
                drawPpBadge(stageRec.x + 12.0f, stageRec.y + 12.0f, calcCarPp(selCar.hp, selCar.drivetrain));
                drawBadge(stageRec.x + 12.0f, stageRec.y + 40.0f, selCar.category + "  \xE2\x80\xA2  " + selCar.drivetrain, Color{10, 13, 19, 215}, kGt3Silver, 10.5f);

                const float infoY = stageRec.y + stageRec.height + 12.0f;
                drawGt3Text(m_fontDisplay, truncateText(selCar.name, 34), showCard.x + 16.0f, infoY, 22.0f, WHITE);
                const std::string priceStr = formatCredits(selCar.price);
                drawGt3Text(m_fontDisplay, priceStr, showCard.x + showCard.width - measureGt3Text(m_fontDisplay, priceStr, 22.0f) - 16.0f, infoY, 22.0f, kGt3Orange);

                const float dt = std::min(0.05f, GetFrameTime());
                const float targetHp = std::min(1.0f, static_cast<float>(selCar.hp) / 980.0f);
                const float targetSpd = std::min(1.0f, (190.0f + static_cast<float>(selCar.hp) * 0.24f) / 420.0f);
                const float targetAcc = std::min(1.0f, (0.28f + static_cast<float>(selCar.hp) / 720.0f));
                const float targetGrip = (selCar.drivetrain == "4WD" || selCar.drivetrain == "MR") ? 0.88f : 0.74f;
                m_animHp += (targetHp - m_animHp) * std::min(1.0f, dt * 10.0f);
                m_animSpd += (targetSpd - m_animSpd) * std::min(1.0f, dt * 10.0f);
                m_animAcc += (targetAcc - m_animAcc) * std::min(1.0f, dt * 10.0f);
                m_animGrip += (targetGrip - m_animGrip) * std::min(1.0f, dt * 10.0f);

                const float statsY = infoY + 32.0f;
                const float halfStatW = (showCard.width - 48.0f) * 0.5f;
                drawAnimatedStatBar(showCard.x + 16.0f, statsY, halfStatW, "POT\xC3\x8ANCIA M\xC3\x81XIMA", m_animHp, std::to_string(selCar.hp) + " BHP", kGt3Silver);
                drawAnimatedStatBar(showCard.x + 32.0f + halfStatW, statsY, halfStatW, "VELOCIDADE FINAL", m_animSpd,
                                    std::to_string(static_cast<int>(190.0f + selCar.hp * 0.24f)) + " km/h", kGt3Silver);
                drawAnimatedStatBar(showCard.x + 16.0f, statsY + 30.0f, halfStatW, "RESPOSTA / ACELERA\xC3\x87\xC3\x83O", m_animAcc,
                                    std::to_string(static_cast<int>(m_animAcc * 10.0f)) + "." + std::to_string(static_cast<int>(m_animAcc * 100.0f) % 10), kGt3Orange);
                drawAnimatedStatBar(showCard.x + 32.0f + halfStatW, statsY + 30.0f, halfStatW, "ESTABILIDADE (" + selCar.drivetrain + ")", m_animGrip,
                                    std::to_string(static_cast<int>(m_animGrip * 10.0f)) + "." + std::to_string(static_cast<int>(m_animGrip * 100.0f) % 10), kGt3Orange);

                const Rectangle ctaRec{showCard.x + 16.0f, showCard.y + showCard.height - 46.0f, showCard.width - 32.0f, 34.0f};
                if (selCar.owned)
                {
                    if (uiButton(ctaRec, "J\xC3\x81 EST\xC3\x81 NA COLE\xC3\x87\xC3\x83O  \xE2\x80\x94  ABRIR GARAGEM", kGt3Green, mouse, clicked, 13.0f))
                        switchTab(3);
                }
                else
                {
                    const bool canAfford = (snap.me.credits >= selCar.price);
                    const std::string buyLbl = canAfford
                                                   ? ("ADQUIRIR VE\xC3\x8D" "CULO   \xE2\x80\xA2   " + formatCredits(selCar.price))
                                                   : ("SALDO INSUFICIENTE (" + formatCredits(selCar.price) + ")");
                    if (uiButton(ctaRec, buyLbl, canAfford ? kGt3Red : Color{28, 33, 44, 220}, mouse, clicked, 13.5f, false) && canAfford)
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"buy_car\",\"car_id\":\"" + jsonEscape(selCar.carId) + "\"}");
                }

                // DIREITA: Lista Brand Central Minimalista
                const Rectangle listCard{b.x + leftW + gap, startY, rightW, availH};
                uiCard(listCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "BRAND CENTRAL  \xE2\x80\xA2  " + std::to_string(total) + " MODELOS", listCard.x + 16.0f, listCard.y + 13.0f, 11.0f, kGt3Muted, false, 0.8f);

                const float rowH = 54.0f;
                const int visibleRows = std::max(1, static_cast<int>((listCard.height - 44.0f) / (rowH + 6.0f)));
                if (uiButton({listCard.x + listCard.width - 124.0f, listCard.y + 8.0f, 54.0f, 24.0f}, "\xE2\x86\x90", kGt3Blue, mouse, clicked, 12.0f))
                    m_scroll = std::max(0, m_scroll - visibleRows);
                if (uiButton({listCard.x + listCard.width - 64.0f, listCard.y + 8.0f, 54.0f, 24.0f}, "\xE2\x86\x92", kGt3Blue, mouse, clicked, 12.0f))
                    m_scroll = std::min(std::max(0, total - visibleRows), m_scroll + visibleRows);

                m_scroll = std::clamp(m_scroll, 0, std::max(0, total - visibleRows));
                float ry = listCard.y + 40.0f;
                for (int i = m_scroll; i < total && (i - m_scroll) < visibleRows; ++i)
                {
                    const auto &c = *filtered[static_cast<size_t>(i)];
                    const Rectangle rc{listCard.x + 10.0f, ry, listCard.width - 20.0f, rowH};
                    const bool isSel = (i == m_selIndex);
                    const bool hov = CheckCollisionPointRec(mouse, rc);
                    const Color rowBg = isSel ? Color{31, 38, 52, 248} : (hov ? Color{25, 31, 44, 238} : ((i % 2 == 0) ? kGt3RowBg : kGt3RowAlt));
                    DrawRectangleRounded(rc, 0.14f, 4, rowBg);
                    DrawRectangleRoundedLinesEx(rc, 0.14f, 4, 1.0f, isSel ? Color{255, 255, 255, 75} : Color{255, 255, 255, 14});
                    if (isSel)
                    {
                        DrawRectangleRounded({rc.x, rc.y + 6.0f, 3.0f, rc.height - 12.0f}, 0.5f, 4, kGt3Red);
                    }

                    // Chip vertical elegante da pintura de fabrica
                    const CarVisualSpec cvs = carVisualFor(c.carId, c.category);
                    DrawRectangleRounded({rc.x + 12.0f, rc.y + 12.0f, 5.0f, rowH - 24.0f}, 0.5f, 4, cvs.primary);

                    drawGt3Text(m_fontHud, truncateText(c.name, 25), rc.x + 26.0f, rc.y + 8.0f, 13.5f, WHITE, false);
                    drawGt3Text(m_fontBody, "PP " + std::to_string(calcCarPp(c.hp, c.drivetrain)) + "  \xE2\x80\xA2  " + std::to_string(c.hp) + " HP  \xE2\x80\xA2  " + c.drivetrain,
                                rc.x + 26.0f, rc.y + 29.0f, 11.5f, kGt3Muted, false);

                    if (c.owned)
                    {
                        drawBadge(rc.x + rc.width - 88.0f, rc.y + 17.0f, "GARAGEM", Color{16, 48, 36, 235}, kGt3Green, 10.0f);
                    }
                    else
                    {
                        const std::string pTxt = formatCredits(c.price);
                        const float pw = measureGt3Text(m_fontDisplay, pTxt, 15.0f);
                        drawGt3Text(m_fontDisplay, pTxt, rc.x + rc.width - pw - 12.0f, rc.y + 18.0f, 15.0f, isSel ? WHITE : kGt3Orange, false);
                    }

                    if (hov && clicked)
                    {
                        if (m_selIndex != i)
                        {
                            m_selIndex = i;
                            m_carYawVel = 48.0f;
                        }
                    }
                    ry += rowH + 6.0f;
                }
            }

            // ----------------------------------------------------------
            // ABA 3: GARAGEM 3D & INVENTARIO (ESTILO GT7 GARAGE)
            // ----------------------------------------------------------
            void drawTabGarage(Rectangle b, const Snapshot &snap, Vector2 mouse, bool clicked)
            {
                const float gap = 14.0f;
                const float leftW = b.width * 0.58f - gap * 0.5f;
                const float rightW = b.width - leftW - gap;

                if (snap.garage.empty())
                {
                    uiCard(b, kGt3Surf, Color{255, 255, 255, 20}, kGt3Orange, 0.03f);
                    drawGt3Text(m_fontDisplay, "SUA GARAGEM EST\xC3\x81 VAZIA", b.x + 24.0f, b.y + 28.0f, 22.0f, kGt3Silver);
                    return;
                }

                const int gCount = static_cast<int>(snap.garage.size());
                m_selIndex = std::clamp(m_selIndex, 0, gCount - 1);
                const GarageRow &sel = snap.garage[static_cast<size_t>(m_selIndex)];

                // ESQUERDA: Baia 3D da Garagem
                const Rectangle bayCard{b.x, b.y, leftW, b.height};
                uiCard(bayCard, kGt3Surf, Color{255, 255, 255, 22}, sel.equipped ? kGt3Green : kGt3Orange, 0.03f);

                const float stageH = std::max(175.0f, bayCard.height * 0.58f);
                const Rectangle stageRec{bayCard.x + 12.0f, bayCard.y + 12.0f, bayCard.width - 24.0f, stageH};
                drawShowroomViewport(stageRec, sel.carId, sel.category, snap, true, mouse, true);

                drawPpBadge(stageRec.x + 12.0f, stageRec.y + 12.0f, calcCarPp(sel.hp, "FR"));
                drawBadge(stageRec.x + 12.0f, stageRec.y + 40.0f, sel.equipped ? "VE\xC3\x8D" "CULO ATIVO" : "EM EXPOSI\xC3\x87\xC3\x83O",
                          sel.equipped ? Color{16, 48, 36, 230} : Color{16, 20, 28, 225},
                          sel.equipped ? kGt3Green : kGt3Muted, 10.5f);

                const float infoY = stageRec.y + stageRec.height + 12.0f;
                drawGt3Text(m_fontDisplay, truncateText(sel.name, 34), bayCard.x + 16.0f, infoY, 22.0f, WHITE);
                drawGt3Text(m_fontBody, sel.category + "  \xE2\x80\xA2  Homologado i.LINK", bayCard.x + 16.0f, infoY + 26.0f, 13.0f, kGt3Muted, false);

                const float dt = std::min(0.05f, GetFrameTime());
                const float targetHp = std::min(1.0f, static_cast<float>(sel.hp) / 980.0f);
                const float targetSpd = std::min(1.0f, (190.0f + static_cast<float>(sel.hp) * 0.24f) / 420.0f);
                m_animHp += (targetHp - m_animHp) * std::min(1.0f, dt * 10.0f);
                m_animSpd += (targetSpd - m_animSpd) * std::min(1.0f, dt * 10.0f);

                const float statsY = infoY + 50.0f;
                const float halfStatW = (bayCard.width - 48.0f) * 0.5f;
                drawAnimatedStatBar(bayCard.x + 16.0f, statsY, halfStatW, "POT\xC3\x8ANCIA", m_animHp, std::to_string(sel.hp) + " BHP", kGt3Silver);
                drawAnimatedStatBar(bayCard.x + 32.0f + halfStatW, statsY, halfStatW, "VELOCIDADE EST.", m_animSpd,
                                    std::to_string(static_cast<int>(190.0f + sel.hp * 0.24f)) + " km/h", kGt3Orange);

                const Rectangle eqRec{bayCard.x + 16.0f, bayCard.y + bayCard.height - 46.0f, bayCard.width - 32.0f, 34.0f};
                if (sel.equipped)
                {
                    if (uiButton(eqRec, "CARRO EQUIPADO  \xE2\x80\x94  IR PARA LOBBIES", kGt3Green, mouse, clicked, 13.0f))
                        switchTab(1);
                }
                else
                {
                    if (uiButton(eqRec, "SELECIONAR ESTE CARRO", kGt3Red, mouse, clicked, 13.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"equip_car\",\"car_id\":\"" + jsonEscape(sel.carId) + "\"}");
                }

                // DIREITA TOPO: Colecao de Carros (65%) + DIREITA FUNDO: Pecas Instaladas (35%)
                const float topH = b.height * 0.65f - 6.0f;
                const Rectangle listCard{b.x + leftW + gap, b.y, rightW, topH};
                uiCard(listCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "COLE\xC3\x87\xC3\x83O DA GARAGEM (" + std::to_string(gCount) + ")", listCard.x + 16.0f, listCard.y + 13.0f, 11.0f, kGt3Muted, false, 0.8f);

                float ry = listCard.y + 38.0f;
                for (int i = 0; i < gCount && ry + 52.0f < listCard.y + listCard.height - 6.0f; ++i)
                {
                    const auto &c = snap.garage[static_cast<size_t>(i)];
                    const Rectangle rc{listCard.x + 10.0f, ry, listCard.width - 20.0f, 50.0f};
                    const bool isSel = (i == m_selIndex);
                    const bool hov = CheckCollisionPointRec(mouse, rc);
                    DrawRectangleRounded(rc, 0.14f, 4, isSel ? Color{31, 38, 52, 248} : (hov ? Color{25, 31, 44, 238} : ((i % 2 == 0) ? kGt3RowBg : kGt3RowAlt)));
                    DrawRectangleRoundedLinesEx(rc, 0.14f, 4, 1.0f, c.equipped ? Color{45, 196, 138, 120} : (isSel ? Color{255, 255, 255, 75} : Color{255, 255, 255, 14}));
                    if (isSel)
                    {
                        DrawRectangleRounded({rc.x, rc.y + 6.0f, 3.0f, rc.height - 12.0f}, 0.5f, 4, c.equipped ? kGt3Green : kGt3Red);
                    }

                    const CarVisualSpec cvs = carVisualFor(c.carId, c.category);
                    DrawRectangleRounded({rc.x + 12.0f, rc.y + 11.0f, 5.0f, 28.0f}, 0.5f, 4, cvs.primary);

                    drawGt3Text(m_fontHud, truncateText(c.name, 25), rc.x + 26.0f, rc.y + 7.0f, 13.5f, WHITE, false);
                    drawGt3Text(m_fontBody, c.category + "  \xE2\x80\xA2  " + std::to_string(c.hp) + " BHP", rc.x + 26.0f, rc.y + 27.0f, 11.5f, kGt3Muted, false);
                    if (c.equipped)
                        drawBadge(rc.x + rc.width - 88.0f, rc.y + 15.0f, "EQUIPADO", Color{16, 48, 36, 235}, kGt3Green, 10.0f);

                    if (hov && clicked)
                    {
                        if (m_selIndex != i)
                        {
                            m_selIndex = i;
                            m_carYawVel = 48.0f;
                        }
                    }
                    ry += 56.0f;
                }

                const Rectangle invCard{b.x + leftW + gap, b.y + topH + 12.0f, rightW, b.height - topH - 12.0f};
                uiCard(invCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "PE\xC3\x87" "AS & TUNING (" + std::to_string(snap.inventory.size()) + ")", invCard.x + 16.0f, invCard.y + 12.0f, 11.0f, kGt3Muted, false, 0.8f);
                float iy = invCard.y + 34.0f;
                if (snap.inventory.empty())
                {
                    drawGt3Text(m_fontBody, "Visite a aba Tuning & Rodas na Concession\xC3\xA1ria", invCard.x + 16.0f, iy + 2.0f, 12.5f, kGt3Muted, false);
                    drawGt3Text(m_fontBody, "para adquirir rodas esportivas e pacotes visuais.", invCard.x + 16.0f, iy + 20.0f, 12.5f, Color{108, 120, 140, 220}, false);
                }
                else
                {
                    for (size_t i = 0; i < snap.inventory.size() && iy + 22.0f < invCard.y + invCard.height - 6.0f; ++i)
                    {
                        const auto &it = snap.inventory[i];
                        drawGt3Text(m_fontBody, "\xE2\x80\xA2  [" + it.category + "]  " + truncateText(it.name, 30), invCard.x + 16.0f, iy, 12.5f, kGt3Silver, false);
                        iy += 22.0f;
                    }
                }
            }

            // ----------------------------------------------------------
            // ABA 4: EVENTOS & CAMPEONATOS OFICIAIS
            // ----------------------------------------------------------
            void drawTabTournaments(Rectangle b, const Snapshot &snap, Vector2 mouse, bool clicked)
            {
                drawGt3Text(m_fontDisplay, "EVENTOS & CAMPEONATOS SAZONAIS", b.x, b.y + 4.0f, 21.0f, WHITE);
                if (uiButton({b.x + b.width - 204.0f, b.y, 204.0f, 30.0f}, "+ NOVO CAMPEONATO", kGt3Red, mouse, clicked, 12.0f))
                    enqueueJob("POST", "/api/native/action", "{\"op\":\"create_tournament\",\"entry_fee\":2000}");

                float y = b.y + 42.0f;
                for (size_t i = 0; i < snap.tournaments.size() && y + 84.0f < b.y + b.height; ++i)
                {
                    const auto &t = snap.tournaments[i];
                    const Rectangle rc{b.x, y, b.width, 78.0f};
                    uiCard(rc, kGt3Surf, Color{255, 255, 255, 20}, t.joined ? kGt3Green : kGt3Orange, 0.03f);
                    drawGt3Text(m_fontDisplay, t.name, rc.x + 18.0f, rc.y + 10.0f, 19.0f, WHITE);
                    drawGt3Text(m_fontBody, "Calend\xC3\xA1rio:  " + t.tracksCsv, rc.x + 18.0f, rc.y + 34.0f, 12.5f, kGt3Muted, false);
                    drawGt3Text(m_fontBody, "Bolsa Total: " + formatCredits(t.prizePool) + "   \xE2\x80\xA2   Inscri\xC3\xA7\xC3\xA3o: " + formatCredits(t.entryFee) +
                                               "   \xE2\x80\xA2   Grid: " + std::to_string(t.count) + "/" + std::to_string(t.maxPlayers),
                                rc.x + 18.0f, rc.y + 54.0f, 12.5f, kGt3Orange, false);
                    if (t.joined)
                        drawBadge(rc.x + rc.width - 110.0f, rc.y + 27.0f, "INSCRITO", Color{16, 48, 36, 240}, kGt3Green, 11.0f);
                    else if (uiButton({rc.x + rc.width - 126.0f, rc.y + 23.0f, 110.0f, 32.0f}, "INSCREVER", kGt3Red, mouse, clicked, 12.5f))
                        enqueueJob("POST", "/api/native/action", "{\"op\":\"join_tournament\",\"tournament_id\":\"" + jsonEscape(t.id) + "\"}");
                    y += 88.0f;
                }
            }

            // ----------------------------------------------------------
            // ABA 5: COMUNIDADE (AMIGOS & MENSAGENS | DIRETÓRIO DE PILOTOS)
            // ----------------------------------------------------------
            void drawTabSocial(Rectangle b, const Snapshot &snap, const RoomRow *myRoom, Vector2 mouse, bool clicked)
            {
                if (uiButton({b.x, b.y, 198.0f, 30.0f}, "AMIGOS & MENSAGENS", kGt3Blue, mouse, clicked, 12.0f, m_socialSubTab == 0))
                {
                    m_socialSubTab = 0;
                    m_scroll = 0;
                }
                if (uiButton({b.x + 206.0f, b.y, 198.0f, 30.0f}, "DIRET\xC3\x93RIO DE PILOTOS", kGt3Blue, mouse, clicked, 12.0f, m_socialSubTab == 1))
                {
                    m_socialSubTab = 1;
                    m_scroll = 0;
                }

                const Rectangle area{b.x, b.y + 40.0f, b.width, b.height - 40.0f};
                if (m_socialSubTab == 1)
                {
                    uiCard(area, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                    drawInputField({area.x + 14.0f, area.y + 12.0f, std::min(340.0f, area.width - 28.0f), 32.0f}, "", m_inSearchPlayer, 6, false, mouse, clicked, "Filtrar piloto pelo nome...");

                    std::string qLower = m_inSearchPlayer;
                    std::transform(qLower.begin(), qLower.end(), qLower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    float y = area.y + 54.0f;
                    for (int i = m_scroll; i < static_cast<int>(snap.players.size()) && y + 48.0f < area.y + area.height - 8.0f; ++i)
                    {
                        const auto &p = snap.players[static_cast<size_t>(i)];
                        if (!qLower.empty())
                        {
                            std::string nl = p.driverName;
                            std::transform(nl.begin(), nl.end(), nl.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                            if (nl.find(qLower) == std::string::npos) continue;
                        }
                        const bool isMe = (p.id == snap.me.id);
                        const Rectangle rc{area.x + 14.0f, y, area.width - 28.0f, 44.0f};
                        DrawRectangleRounded(rc, 0.14f, 4, (i % 2 == 0) ? kGt3RowBg : kGt3RowAlt);
                        DrawCircle(static_cast<int>(rc.x + 16.0f), static_cast<int>(rc.y + 22.0f), 4.0f, p.online ? kGt3Green : Color{92, 102, 118, 255});
                        drawGt3Text(m_fontHud, truncateText(p.driverName, 22) + (isMe ? " (Voc\xC3\xAA)" : "") + "   \xE2\x80\xA2   Nv." + std::to_string(p.level) + "   \xE2\x80\xA2   " + std::to_string(p.wins) + " vit\xC3\xB3rias",
                                    rc.x + 30.0f, rc.y + 6.0f, 13.5f, WHITE, false);
                        drawGt3Text(m_fontBody, "Ve\xC3\xAD" "culo: " + truncateText(p.carName, 34), rc.x + 30.0f, rc.y + 24.0f, 12.0f, kGt3Muted, false);
                        if (!isMe)
                        {
                            float bx = rc.x + rc.width - 10.0f;
                            if (uiButton({bx - 74.0f, rc.y + 8.0f, 74.0f, 28.0f}, "Reportar", Color{140, 24, 38, 235}, mouse, clicked, 11.5f))
                                enqueueJob("POST", "/api/native/action", "{\"op\":\"report_user\",\"target_id\":\"" + jsonEscape(p.id) + "\",\"reason\":\"Conduta antidesportiva\"}");
                            bx -= 80.0f;
                            if (uiButton({bx - 74.0f, rc.y + 8.0f, 74.0f, 28.0f}, "Bloquear", kGt3Blue, mouse, clicked, 11.5f))
                                enqueueJob("POST", "/api/native/action", "{\"op\":\"block_user\",\"target_id\":\"" + jsonEscape(p.id) + "\"}");
                            bx -= 80.0f;
                            if (myRoom)
                            {
                                if (uiButton({bx - 78.0f, rc.y + 8.0f, 78.0f, 28.0f}, "Convidar", kGt3Green, mouse, clicked, 11.5f))
                                    enqueueJob("POST", "/api/native/action", "{\"op\":\"invite\",\"room_id\":\"" + jsonEscape(myRoom->id) + "\",\"target_id\":\"" + jsonEscape(p.id) + "\"}");
                                bx -= 84.0f;
                            }
                            if (uiButton({bx - 82.0f, rc.y + 8.0f, 82.0f, 28.0f}, "+ Adicionar", kGt3Blue, mouse, clicked, 11.5f))
                                enqueueJob("POST", "/api/native/action", "{\"op\":\"friend_request\",\"target_id\":\"" + jsonEscape(p.id) + "\"}");
                        }
                        y += 50.0f;
                    }
                    return;
                }

                const float gap = 12.0f;
                const float fW = area.width * 0.52f - gap * 0.5f;
                const float dmW = area.width - fW - gap;
                const Rectangle fCard{area.x, area.y, fW, area.height};
                const Rectangle dmCard{area.x + fW + gap, area.y, dmW, area.height};

                uiCard(fCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "LISTA DE AMIGOS (" + std::to_string(snap.friends.size()) + ")", fCard.x + 16.0f, fCard.y + 13.0f, 11.5f, kGt3Muted, false, 0.8f);
                float fy = fCard.y + 42.0f;
                if (snap.friends.empty())
                    drawGt3Text(m_fontBody, "Sua lista est\xC3\xA1 vazia. Use 'DIRET\xC3\x93RIO DE PILOTOS' acima.", fCard.x + 16.0f, fy + 8.0f, 13.0f, kGt3Muted, false);
                for (int i = m_scroll; i < static_cast<int>(snap.friends.size()) && fy + 48.0f < fCard.y + fCard.height - 8.0f; ++i)
                {
                    const auto &f = snap.friends[static_cast<size_t>(i)];
                    const bool sel = (f.id == m_pmTargetId);
                    const Rectangle rc{fCard.x + 12.0f, fy, fCard.width - 24.0f, 44.0f};
                    DrawRectangleRounded(rc, 0.14f, 4, sel ? kGt3SelectBar : ((i % 2 == 0) ? kGt3RowBg : kGt3RowAlt));
                    DrawCircle(static_cast<int>(rc.x + 14.0f), static_cast<int>(rc.y + 22.0f), 4.0f, f.online ? kGt3Green : Color{92, 102, 118, 255});
                    std::string tag = (f.status == "incoming") ? "[SOLICITA\xC3\x87\xC3\x83O] " : (f.status == "outgoing" ? "[PENDENTE] " : "");
                    drawGt3Text(m_fontHud, tag + truncateText(f.driverName, 18), rc.x + 26.0f, rc.y + 6.0f, 13.5f, WHITE, false);
                    drawGt3Text(m_fontBody, truncateText(f.carName, 26), rc.x + 26.0f, rc.y + 24.0f, 11.5f, kGt3Muted, false);
                    if (f.status == "incoming")
                    {
                        if (uiButton({rc.x + rc.width - 148.0f, rc.y + 8.0f, 70.0f, 28.0f}, "Aceitar", kGt3Green, mouse, clicked, 11.5f))
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"friend_respond\",\"target_id\":\"" + jsonEscape(f.id) + "\",\"accept\":true}");
                        if (uiButton({rc.x + rc.width - 74.0f, rc.y + 8.0f, 68.0f, 28.0f}, "Recusar", Color{140, 24, 38, 235}, mouse, clicked, 11.5f))
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"friend_respond\",\"target_id\":\"" + jsonEscape(f.id) + "\",\"accept\":false}");
                    }
                    else if (f.status == "accepted")
                    {
                        if (uiButton({rc.x + rc.width - 126.0f, rc.y + 8.0f, 56.0f, 28.0f}, "Chat", kGt3Blue, mouse, clicked, 11.5f, sel))
                        {
                            m_pmTargetId = f.id;
                            m_pmTargetName = f.driverName;
                        }
                        if (uiButton({rc.x + rc.width - 66.0f, rc.y + 8.0f, 60.0f, 28.0f}, "Rem.", kGt3Blue, mouse, clicked, 11.5f))
                            enqueueJob("POST", "/api/native/action", "{\"op\":\"friend_remove\",\"target_id\":\"" + jsonEscape(f.id) + "\"}");
                    }
                    fy += 50.0f;
                }

                uiCard(dmCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, m_pmTargetName.empty() ? "MENSAGENS DIRETAS (SELECIONE UM AMIGO)" : ("CONVERSA COM " + m_pmTargetName),
                            dmCard.x + 16.0f, dmCard.y + 13.0f, 11.5f, kGt3Muted, false, 0.7f);
                const Rectangle msgBox{dmCard.x + 12.0f, dmCard.y + 40.0f, dmCard.width - 24.0f, dmCard.height - 90.0f};
                DrawRectangleRounded(msgBox, 0.04f, 4, Color{9, 12, 17, 245});
                DrawRectangleRoundedLinesEx(msgBox, 0.04f, 4, 1.0f, Color{255, 255, 255, 14});
                float my = msgBox.y + 10.0f;
                for (const auto &pm : snap.privateMsgs)
                {
                    if (my + 20.0f >= msgBox.y + msgBox.height) break;
                    drawGt3Text(m_fontBody, truncateText(pm.fromName + ":  " + pm.message, 50), msgBox.x + 12.0f, my, 13.0f, kGt3Silver, false);
                    my += 21.0f;
                }
                drawInputField({dmCard.x + 12.0f, dmCard.y + dmCard.height - 40.0f, dmCard.width - 104.0f, 30.0f}, "", m_inPmText, 7, false, mouse, clicked, "Escrever mensagem direta...");
                const bool sendEnter = (m_focusField == 7 && IsKeyPressed(KEY_ENTER));
                if ((sendEnter || uiButton({dmCard.x + dmCard.width - 86.0f, dmCard.y + dmCard.height - 40.0f, 74.0f, 30.0f}, "Enviar", kGt3Red, mouse, clicked, 12.0f)) &&
                    !m_inPmText.empty() && !m_pmTargetId.empty())
                {
                    enqueueJob("POST", "/api/native/action",
                               "{\"op\":\"send_pm\",\"target_id\":\"" + jsonEscape(m_pmTargetId) +
                                   "\",\"message\":\"" + jsonEscape(m_inPmText) + "\"}");
                    m_inPmText.clear();
                }
            }

            // ----------------------------------------------------------
            // ABA 6: CLASSIFICACAO MUNDIAL & DIVISOES DR
            // ----------------------------------------------------------
            void drawTabRankings(Rectangle b, const Snapshot &snap, Vector2 mouse, bool clicked)
            {
                drawGt3Text(m_fontDisplay, "CLASSIFICA\xC3\x87\xC3\x83O MUNDIAL FIA / GT", b.x, b.y + 4.0f, 21.0f, WHITE);
                if (uiButton({b.x + b.width - 288.0f, b.y, 138.0f, 30.0f}, "Vit\xC3\xB3rias Gerais", kGt3Blue, mouse, clicked, 12.0f, !m_rankBySkill))
                    m_rankBySkill = false;
                if (uiButton({b.x + b.width - 144.0f, b.y, 144.0f, 30.0f}, "Driver Rating (ELO)", kGt3Blue, mouse, clicked, 12.0f, m_rankBySkill))
                    m_rankBySkill = true;

                const float gap = 12.0f;
                const float podW = (b.width - gap * 2.0f) / 3.0f;
                const float podH = 92.0f;
                const float podY = b.y + 40.0f;
                static const Color kMedalColors[3] = {Color{229, 184, 105, 255}, Color{212, 220, 232, 255}, Color{196, 132, 82, 255}};

                const int count = m_rankBySkill ? static_cast<int>(snap.skillRankings.size()) : static_cast<int>(snap.rankings.size());
                for (int i = 0; i < 3 && i < count; ++i)
                {
                    const Rectangle pc{b.x + i * (podW + gap), podY, podW, podH};
                    uiCard(pc, kGt3Surf, kMedalColors[i], kMedalColors[i], 0.04f);
                    drawGt3Text(m_fontDisplay, "0" + std::to_string(i + 1), pc.x + 16.0f, pc.y + 14.0f, 28.0f, kMedalColors[i]);
                    if (m_rankBySkill)
                    {
                        const auto &r = snap.skillRankings[static_cast<size_t>(i)];
                        drawGt3Text(m_fontHud, truncateText(r.driverName, 18), pc.x + 62.0f, pc.y + 14.0f, 15.5f, WHITE, false);
                        drawBadge(pc.x + 62.0f, pc.y + 38.0f, r.division + "  \xE2\x80\xA2  DR " + std::to_string(r.skillRating), Color{22, 27, 38, 240}, divisionColorFor(r.division), 10.5f);
                        drawGt3Text(m_fontBody, std::to_string(r.seasonPoints) + " pts   \xE2\x80\xA2   " + std::to_string(r.wins) + " vit\xC3\xB3rias", pc.x + 16.0f, pc.y + 68.0f, 12.0f, kGt3Muted, false);
                    }
                    else
                    {
                        const auto &r = snap.rankings[static_cast<size_t>(i)];
                        drawGt3Text(m_fontHud, truncateText(r.driverName, 18), pc.x + 62.0f, pc.y + 14.0f, 15.5f, WHITE, false);
                        drawGt3Text(m_fontDisplay, std::to_string(r.wins) + " VIT\xC3\x93RIAS", pc.x + 62.0f, pc.y + 37.0f, 15.0f, kGt3Orange, false);
                        drawGt3Text(m_fontBody, "Nv." + std::to_string(r.level) + "   \xE2\x80\xA2   " + formatCredits(r.credits), pc.x + 16.0f, pc.y + 68.0f, 12.0f, kGt3Muted, false);
                    }
                }

                const Rectangle listCard{b.x, podY + podH + 12.0f, b.width, b.height - (podH + 52.0f)};
                uiCard(listCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                float y = listCard.y + 12.0f;
                for (int i = 3 + m_scroll; i < count && y + 36.0f < listCard.y + listCard.height - 8.0f; ++i)
                {
                    DrawRectangleRounded({listCard.x + 12.0f, y, listCard.width - 24.0f, 32.0f}, 0.14f, 4, (i % 2 == 0) ? kGt3RowBg : kGt3RowAlt);
                    if (m_rankBySkill)
                    {
                        const auto &r = snap.skillRankings[static_cast<size_t>(i)];
                        drawGt3Text(m_fontBody, "#" + std::to_string(r.rank) + "    " + r.driverName + "    \xE2\x80\xA2    " + r.division + " (DR " + std::to_string(r.skillRating) + ")    \xE2\x80\xA2    " + std::to_string(r.seasonPoints) + " pts",
                                    listCard.x + 22.0f, y + 8.0f, 13.5f, kGt3Silver, false);
                    }
                    else
                    {
                        const auto &r = snap.rankings[static_cast<size_t>(i)];
                        drawGt3Text(m_fontBody, "#" + std::to_string(r.rank) + "    " + r.driverName + "    \xE2\x80\xA2    Nv." + std::to_string(r.level) + "    \xE2\x80\xA2    " + std::to_string(r.wins) + " vit\xC3\xB3rias    \xE2\x80\xA2    " + formatCredits(r.credits),
                                    listCard.x + 22.0f, y + 8.0f, 13.5f, kGt3Silver, false);
                    }
                    y += 38.0f;
                }
            }

            // ----------------------------------------------------------
            // ABA 7: SUPER LICENCA DO PILOTO, CONQUISTAS & TELEMETRIA
            // ----------------------------------------------------------
            void drawTabProfile(Rectangle b, const Snapshot &snap, Vector2 mouse, bool clicked)
            {
                const float gap = 12.0f;
                const float kpiW = (b.width - gap * 3.0f) / 4.0f;
                const float kpiH = 70.0f;
                auto drawKpi = [&](int idx, const std::string &title, const std::string &val, Color accent)
                {
                    const Rectangle r{b.x + idx * (kpiW + gap), b.y, kpiW, kpiH};
                    uiCard(r, kGt3Surf, Color{255, 255, 255, 20}, accent, 0.04f);
                    drawGt3Text(m_fontHud, title, r.x + 16.0f, r.y + 12.0f, 10.5f, kGt3Muted, false, 0.7f);
                    drawGt3Text(m_fontDisplay, val, r.x + 16.0f, r.y + 33.0f, 20.0f, WHITE, false);
                };
                drawKpi(0, "SALDO DISPON\xC3\x8DVEL", formatCredits(snap.me.credits), kGt3Orange);
                drawKpi(1, "DRIVER RATING (DR)", snap.me.division + "  \xE2\x80\xA2  " + std::to_string(snap.me.skillRating), divisionColorFor(snap.me.division));
                drawKpi(2, "VIT\xC3\x93RIAS / APROVEITAMENTO", std::to_string(snap.me.wins) + "  (" + snap.me.winRate + "%)", kGt3Green);
                drawKpi(3, "SPORTSMANSHIP (SR)", std::to_string(snap.me.reputation) + "%  \xE2\x80\xA2  " + std::to_string(snap.me.seasonPoints) + " pts", kGt3Silver);

                const float avY = b.y + kpiH + 12.0f;
                const Rectangle avCard{b.x, avY, b.width, 52.0f};
                uiCard(avCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.04f);
                drawGt3Text(m_fontHud, "PINTURA DO CAPACETE", avCard.x + 16.0f, avCard.y + 19.0f, 11.0f, kGt3Muted, false, 0.7f);
                static const char *kAvIds[6] = {"helmet_red", "helmet_blue", "helmet_gold", "helmet_green", "helmet_purple", "helmet_cyan"};
                static const char *kAvLabels[6] = {"Carmesim", "Azul GP", "Champanhe", "Esmeralda", "Violeta", "Tit\xC3\xA2nio"};
                const float startAvX = avCard.x + 188.0f;
                const float avBtnW = std::min(112.0f, (avCard.width - 204.0f) / 6.0f - 6.0f);
                for (int i = 0; i < 6; ++i)
                {
                    const bool cur = (snap.me.avatar == kAvIds[i]);
                    if (uiButton({startAvX + i * (avBtnW + 6.0f), avCard.y + 11.0f, avBtnW, 30.0f}, kAvLabels[i], kGt3Blue, mouse, clicked, 12.0f, cur))
                        enqueueJob("POST", "/api/native/action", std::string("{\"op\":\"set_avatar\",\"avatar\":\"") + kAvIds[i] + "\"}");
                }

                const float midY = avY + 64.0f;
                const float midH = b.height - (kpiH + 126.0f);
                const float halfW = (b.width - gap) * 0.5f;

                const Rectangle achCard{b.x, midY, halfW, midH};
                uiCard(achCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "TROF\xC3\x89US & MARCOS (" + std::to_string(snap.achievements.size()) + ")", achCard.x + 16.0f, achCard.y + 13.0f, 11.5f, kGt3Muted, false, 0.8f);
                float ay = achCard.y + 40.0f;
                if (snap.achievements.empty())
                    drawGt3Text(m_fontBody, "Dispute corridas oficiais para registrar trof\xC3\xA9us na sua licen\xC3\xA7" "a.", achCard.x + 16.0f, ay, 13.0f, kGt3Muted, false);
                for (const auto &a : snap.achievements)
                {
                    if (ay + 26.0f >= achCard.y + achCard.height - 6.0f) break;
                    DrawRectangleRounded({achCard.x + 12.0f, ay, achCard.width - 24.0f, 24.0f}, 0.16f, 4, kGt3RowBg);
                    drawGt3Text(m_fontBody, "\xE2\x98\x85  " + a.title, achCard.x + 20.0f, ay + 5.0f, 12.5f, kGt3Orange, false);
                    ay += 28.0f;
                }

                const Rectangle histCard{b.x + halfW + gap, midY, halfW, midH};
                uiCard(histCard, kGt3Surf, Color{255, 255, 255, 20}, Color{0, 0, 0, 0}, 0.03f);
                drawGt3Text(m_fontHud, "REGISTRO DE BATERIAS (" + std::to_string(snap.history.size()) + ")", histCard.x + 16.0f, histCard.y + 13.0f, 11.5f, kGt3Muted, false, 0.8f);
                float hy = histCard.y + 40.0f;
                if (snap.history.empty())
                    drawGt3Text(m_fontBody, "Nenhuma bateria conclu\xC3\xAD" "da registrada ainda.", histCard.x + 16.0f, hy, 13.0f, kGt3Muted, false);
                for (const auto &h : snap.history)
                {
                    if (hy + 26.0f >= histCard.y + histCard.height - 6.0f) break;
                    DrawRectangleRounded({histCard.x + 12.0f, hy, histCard.width - 24.0f, 24.0f}, 0.16f, 4, kGt3RowBg);
                    drawGt3Text(m_fontBody, "P" + std::to_string(h.position) + "   " + h.trackName + "   \xE2\x80\xA2   +" + formatCredits(h.creditsAwarded),
                                histCard.x + 20.0f, hy + 5.0f, 12.5f, kGt3Silver, false);
                    hy += 28.0f;
                }

                const float botY = b.y + b.height - 38.0f;
                drawGt3Text(m_fontBody, "Endpoint: " + m_serverHost + ":" + std::to_string(m_serverPort) + "   \xE2\x80\xA2   Protocolo i.LINK Lockstep + FEC Ativo",
                            b.x + 4.0f, botY + 10.0f, 12.5f, kGt3Muted, false);
                if (uiButton({b.x + b.width - 322.0f, botY + 2.0f, 164.0f, 32.0f}, "SINCRONIZAR REDE", kGt3Blue, mouse, clicked, 12.0f))
                {
                    m_lastAppliedIlinkSig.clear();
                    applyIlinkPeersFromSnapshot(snap);
                    setToast("Sincroniza\xC3\xA7\xC3\xA3o de rede solicitada.");
                    m_cv.notify_all();
                }
                if (uiButton({b.x + b.width - 150.0f, botY + 2.0f, 150.0f, 32.0f}, "ENCERRAR SESS\xC3\x83O", Color{136, 22, 34, 240}, mouse, clicked, 12.0f))
                {
                    std::lock_guard<std::mutex> lk(m_mutex);
                    m_token.clear();
                    m_snapshot.loggedIn = false;
                    m_snapshotVersion.fetch_add(1u, std::memory_order_release);
                }
            }

            bool m_checkedEnv = false;
            bool m_active = false;
            bool m_open = false;
            bool m_inBattleFlow = false;
            bool m_fontsLoaded = false;
            double m_lastGameSignalTime = -100.0;
            double m_reopenCooldownUntil = 0.0;
            bool m_registerMode = false;
            int m_tab = 0;
            int m_roomSubTab = 0;
            int m_shopFilter = 0;
            int m_socialSubTab = 0;
            int m_selIndex = 0;
            int m_scroll = 0;
            int m_focusField = 0;

            Font m_fontItalic{};
            Font m_fontHud{};
            Font m_fontBody{};
            Font m_fontDisplay{};
            RenderTexture2D m_carShowroomRt{};
            bool m_carShowroomReady = false;
            std::unordered_map<std::string, LoadedGt3CarModel> m_gt3CarModels;
            std::filesystem::path m_carros3dDir;
            bool m_carros3dDirResolved = false;
            Shader m_carLitShader{};
            Texture2D m_carWhiteTex{};
            bool m_carLitShaderAttempted = false;
            bool m_carLitShaderReady = false;
            int m_carLitViewPosLoc = -1;
            int m_carLitReflPassLoc = -1;
            int m_carLitBatchParamsLoc = -1;
            float m_carYawDeg = 32.0f;
            float m_carYawVel = 0.0f;
            bool m_draggingCar = false;
            float m_lastDragMouseX = 0.0f;
            float m_lastDragMouseY = 0.0f;
            float m_carCamDist = 3.72f;
            float m_carCamTargetDist = 3.72f;
            float m_carCamHeight = 1.32f;
            float m_carCamTargetHeight = 1.32f;
            float m_tabAnim = 1.0f;
            float m_tabSliderX = 0.0f;
            bool m_tabSliderInit = false;
            float m_dispCredits = 0.0f;
            bool m_creditsAnimInit = false;
            float m_animHp = 0.25f;
            float m_animSpd = 0.55f;
            float m_animAcc = 0.45f;
            float m_animGrip = 0.75f;

            std::string m_serverHost = "127.0.0.1";
            uint16_t m_serverPort = 8765u;
            std::string m_inUser;
            std::string m_inPass;
            std::string m_inDriver;
            std::string m_inChat;
            std::string m_inRoomCode;
            std::string m_inSearchPlayer;
            std::string m_inPmText;
            std::string m_pmTargetId;
            std::string m_pmTargetName;
            bool m_shopItemsMode = false;
            bool m_rankBySkill = false;
            int m_cfgTrackIdx = 0;
            int m_cfgLapIdx = 1;
            int m_cfgBetIdx = 0;
            int m_cfgHpIdx = 0;
            bool m_cfgRollingStart = false;
            bool m_cfgCollisions = true;

            std::string m_lastRacingRoomId;
            std::string m_lastAppliedIlinkSig;
            double m_countdownEndTime = 0.0;
            std::string m_countdownTrack;

            std::atomic<bool> m_running{false};
            std::atomic<bool> m_inRaceAtomic{false};
            std::atomic<uint64_t> m_snapshotVersion{1u};
            uint64_t m_cachedSnapshotVersion = 0u;
            Snapshot m_cachedSnap;
            std::string m_cachedToast;
            std::chrono::steady_clock::time_point m_cachedToastTime{};
            std::thread m_worker;
            std::mutex m_mutex;
            std::condition_variable m_cv;
            std::deque<PendingJob> m_jobs;
            std::string m_token;
            Snapshot m_snapshot;
            std::string m_toast;
            std::chrono::steady_clock::time_point m_toastTime{};
        };

        inline NativeOnlineHub &hub()
        {
            static NativeOnlineHub instance;
            return instance;
        }
    } // namespace detail

    inline void drawOverlay()
    {
        detail::hub().draw();
    }

    inline void shutdownOverlay()
    {
        detail::hub().shutdown();
    }
} // namespace ps2_online_overlay

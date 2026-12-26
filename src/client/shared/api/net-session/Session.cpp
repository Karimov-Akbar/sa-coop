#include "shared/api/net-session/Session.h"

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "common/lib/firewall/Firewall.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop {

using namespace proto;

Session& Net() {
    static Session s;
    return s;
}

void Session::Connect(const std::string& host, uint16_t port, const std::string& nick, const std::string& password,
                      const std::string& hostToken) {
    Disconnect();
    m_nick = nick;
    m_password = password;
    m_hostToken = hostToken;
    m_failReason.clear();
    m_dropped = false;
    m_peers.clear();
    m_inviteCode.clear();
    m_worldRetries = 0;
    m_myId = m_hostId = 255;
    m_state = State::Connecting;
    if (!m_net.Start(host, port)) {
        m_state = State::Failed;
        m_failReason = TR("Не удалось запустить сетевую часть мода.", "Could not start the network part of the mod.");
    }
}

void Session::Disconnect(const std::string& reason) {
    ++m_connection;
    bool wasOnline = m_state == State::Online;
    m_net.Stop();
    m_net.TakeConnectEvent();
    m_net.TakeDisconnectEvent();
    if (m_state == State::Online || m_state == State::Connecting) m_state = State::Offline;
    m_peers.clear();
    m_world.clear();
    m_worldExpected = m_worldRecv = 0;
    if (wasOnline && onOffline) onOffline(reason);
}

void Session::Close() {
    m_net.Stop();
    m_state = State::Offline;
}

const PeerInfo* Session::Peer(uint8_t id) const {
    auto it = m_peers.find(id);
    return it == m_peers.end() ? nullptr : &it->second;
}

std::string Session::PeerName(uint8_t id) const {
    if (id == m_myId) return m_nick;
    auto* p = Peer(id);
    return p ? p->name : Format(TR("игрок %d", "player %d"), id);
}

void Session::SendChat(const std::string& text) {
    Writer w(C_CHAT);
    w.Str(text, kMaxChatLen * 4);
    Send(CH_RELIABLE, w);
}

void Session::Update() {
    if (m_net.TakeConnectEvent()) {
        Hello h;
        h.protocol = kProtocolVersion;
        h.version = COOP_VERSION_STR;
        h.name = m_nick;
        h.password = m_password;
        h.hostToken = m_hostToken;
        h.exeSize = kSupportedExeSize;
        Writer w(C_HELLO);
        h.Write(w);
        m_net.Send(CH_RELIABLE, w);
    }

    // The end of the connection is taken before its last packets: taken after them, it could come between the two, and
    // the packets left behind went with the connection (m_net.Stop), the reason of a kick among them (seen on 127.0.0.1)
    bool gone = m_net.TakeDisconnectEvent();
    uint32_t connection = m_connection;  // a handler that leaves or connects anew: that end is not the new one's
    m_inbox.clear();
    m_net.Poll(m_inbox);
    for (auto& pkt : m_inbox) {
        // a handler left the session (the world could not be loaded): the rest of that connection's packets made
        // players of a session that is no more
        if (m_state != State::Online && m_state != State::Connecting) break;
        if (pkt.data.empty()) continue;
        uint8_t id = pkt.data[0];
        if (IsRelayed(id)) {
            if (pkt.data.size() < 2 || m_state != State::Online) continue;
            uint8_t from = pkt.data[1];
            // a player who left: its late state made its character again (with its old time, so the next player under
            // that number had its states dropped as old ones)
            if (!m_peers.count(from)) continue;
            Reader r(pkt.data.data() + 2, pkt.data.size() - 2);
            if (m_handlers[id]) m_handlers[id](from, r);
        } else {
            Reader r(pkt.data.data() + 1, pkt.data.size() - 1);
            HandleService(id, r);
        }
    }

    if (gone && connection == m_connection) {
        bool wasOnline = m_state == State::Online;
        if (m_state == State::Connecting) {
            m_state = State::Failed;
            if (m_failReason.empty() && m_net.SignalFailed())
                // the code's channels are how the host opens its NAT to us: none reachable (blocked in some networks), only
                // Steam or an open port gets us in
                m_failReason = TR("Не удалось подключиться: недоступен ни один сервер ntfy, а через них код "
                                  "приглашения находит путь к хосту. Возможно, они заблокированы в вашей сети. "
                                  "Попробуйте через Steam: запустите его оба, и пусть хост нажмёт «Пригласить через "
                                  "Steam» в окне F9. Или пусть хост откроет порт на роутере (UPnP или проброс порта).",
                                  "Could not connect: none of the ntfy servers that the invite code uses to find the "
                                  "host can be reached. They may be blocked on your network. Try Steam: both of you "
                                  "start it, then the host presses \"Invite through Steam\" in the F9 window. Or the "
                                  "host can open the port on the router (UPnP or port forwarding).");
            if (m_failReason.empty() && m_net.ViaSteam())
                m_failReason = TR("Хост не ответил через Steam. Его игра должна быть открыта, а сам он должен быть в "
                                  "сети Steam. Попросите приглашение ещё раз или войдите по коду из окна F9 хоста.",
                                  "The host did not answer through Steam. Their game must be open and they must be "
                                  "online in Steam. Ask for the invite again or join with the code from the host's "
                                  "F9 window.");
            if (m_failReason.empty() && m_net.ViaCode()) {
                // the code was read and the host told: the way it opens through the routers did not (a provider's NAT,
                // mobile internet), which no firewall setting fixes (#13: Radmin VPN on, the firewall off). With a VPN of
                // the same network on both, the code finds the host through it by itself (the host's list, JoinWay.h).
                LOGW("Код приглашения: хост оповещён, но ни прямой путь, ни ретранслятор не ответили");
                // The host got our probes and nothing of its came here, UDP or TCP: the network between us keeps the
                // host's packets out (a provider, a router's VPN), which no port of the host opens (07.12.2026, zapret off).
                // The way through ZeroTier's servers failed as well: its own program would go no further. Steam's relays are
                // another network: the next way to try, before ports and VPNs (15.12).
                bool zt = m_net.ZtTried();
                if (zt)
                    m_failReason = m_net.HeardByHost()
                                       ? TR("Сервер не отвечает. Ваши пакеты доходят до хоста, а его пакеты до вас "
                                            "не доходят ни по UDP, ни по TCP, ни через ZeroTier. Их не пропускает "
                                            "сеть между вами: провайдер или VPN на роутере. Проброс порта здесь не "
                                            "поможет. Попробуйте через Steam: запустите его оба, и пусть хост нажмёт "
                                            "«Пригласить через Steam» в окне F9.",
                                            "The server does not answer. Your packets reach the host, but the host's "
                                            "packets do not reach you over UDP, TCP or ZeroTier. The network between "
                                            "you blocks them: a provider or a VPN on a router. Port forwarding will "
                                            "not help here. Try Steam: both of you start it, then the host presses "
                                            "\"Invite through Steam\" in the F9 window.")
                                       : TR("Сервер не отвечает. Код сработал, но путь к хосту не открылся ни "
                                            "напрямую, ни через ZeroTier. Попробуйте через Steam: запустите его оба, "
                                            "и пусть хост нажмёт «Пригласить через Steam» в окне F9. Ещё может "
                                            "помочь проброс порта на роутере хоста (UDP и TCP, по умолчанию 7788). "
                                            "Пусть хост также проверит брандмауэр, антивирус и zapret.",
                                            "The server does not answer. The code worked, but no way to the host "
                                            "opened, neither directly nor through ZeroTier. Try Steam: both of you "
                                            "start it, then the host presses \"Invite through Steam\" in the F9 "
                                            "window. Forwarding a port on the host's router can help too (UDP and "
                                            "TCP, 7788 by default). The host should also check the firewall, the "
                                            "antivirus and zapret.");
                else m_failReason = m_net.HeardByHost()
                                   ? TR("Сервер не отвечает. Ваши пакеты доходят до хоста, а его пакеты до вас не "
                                        "доходят ни по UDP, ни по TCP. Их не пропускает сеть между вами: провайдер "
                                        "или VPN на роутере. Проброс порта здесь не поможет. Попробуйте через Steam: "
                                        "запустите его оба, и пусть хост нажмёт «Пригласить через Steam» в окне F9. "
                                        "Ещё может помочь Radmin VPN или ZeroTier у обоих.",
                                        "The server does not answer. Your packets reach the host, but the host's "
                                        "packets do not reach you over UDP or TCP. The network between you blocks "
                                        "them: a provider or a VPN on a router. Port forwarding will not help here. "
                                        "Try Steam: both of you start it, then the host presses \"Invite through "
                                        "Steam\" in the F9 window. Radmin VPN or ZeroTier on both PCs can help too.")
                                   : TR("Сервер не отвечает. Код сработал, но путь к хосту не открылся. Попробуйте "
                                        "через Steam: запустите его оба, и пусть хост нажмёт «Пригласить через "
                                        "Steam» в окне F9. Ещё может помочь Radmin VPN или ZeroTier у обоих или "
                                        "проброс порта на роутере хоста (UDP и TCP, по умолчанию 7788). Пусть хост "
                                        "также проверит брандмауэр, антивирус и zapret.",
                                        "The server does not answer. The code worked, but no way to the host opened. "
                                        "Try Steam: both of you start it, then the host presses \"Invite through "
                                        "Steam\" in the F9 window. Radmin VPN or ZeroTier on both PCs, or a port "
                                        "forwarded on the host's router (UDP and TCP, 7788 by default), can help "
                                        "too. The host should also check the firewall, the antivirus and zapret.");
                // zapret sends the packets of the ports it is set to its own way, on our side too
                if (!firewall::PacketChangers().empty())
                    m_failReason += TR(" У вас тоже запущен zapret. Выключите его на время игры и попробуйте снова.",
                                       " zapret is running on your PC too. Turn it off while you play and try again.");
            }
            if (m_failReason.empty())
                // the host's own game is in through 127.0.0.1: what keeps a friend out is mostly its firewall or antivirus
                m_failReason = TR("Сервер не отвечает. Чаще всего подключиться не даёт брандмауэр или антивирус "
                                  "хоста. Пусть хост создаст игру заново и подтвердит запрос Windows. Проверьте "
                                  "также адрес и порт.",
                                  "The server does not answer. Usually the host's firewall or antivirus is blocking "
                                  "you. Ask the host to create the game again and confirm the Windows prompt. Also "
                                  "check the address and port.");
        } else if (m_state == State::Online) {
            m_state = State::Failed;
            // a kick set its reason before; a server that stops says so in its disconnect; the rest is the network's
            if (m_failReason.empty() && m_net.ByeData() == kByeServerStops) {
                m_failReason = TR("Хост закрыл игру.", "The host closed the game.");
            } else if (m_failReason.empty()) {
                m_failReason = TR("Соединение с сервером потеряно.", "Lost connection to the server.");
                m_dropped = true;
            }
        }
        m_net.Stop();
        m_peers.clear();
        if (wasOnline && onOffline) onOffline(m_failReason);
    }
}

void Session::HandleService(uint8_t id, Reader& r) {
    auto& chat = ui::TheChat();
    switch (id) {
        case S_WELCOME: {
            Welcome w;
            if (!w.Read(r)) break;
            m_myId = w.yourId;
            m_hostId = w.hostId;
            m_serverName = w.serverName;
            m_friendlyFire = w.friendlyFire;
            m_partnerTeleport = w.partnerTeleport;
            m_sharedLife = w.sharedLife;
            m_partnerCheats = w.partnerCheats;
            m_phoneHost = w.phoneHost;
            m_peers.clear();
            for (auto& p : w.players) m_peers[p.id] = PeerInfo{p.id, p.name, p.isHost, 0};
            m_state = State::Online;
            LOGI("Вошли на сервер \"%s\" как игрок %d, хост: %d", m_serverName.c_str(), m_myId, m_hostId);
            chat.AddSystem(IsHost() ? TR("Сервер запущен. Вы хост.", "The server is running. You are the host.")
                                    : Format(TR("Вы подключились к серверу «%s».", "You have joined the server \"%s\"."),
                                             m_serverName.c_str()));
            if (!w.motd.empty()) chat.Add(i18n::FromServer(w.motd, w.motdEn), 0xFFA0C8FF);
            if (m_friendlyFire)
                chat.AddSystem(TR("Урон по напарнику включён. Вы можете ранить и убить друг друга.",
                                  "Friendly fire is on. You can hurt and kill each other."));
            if (!m_partnerTeleport && !IsHost())
                chat.AddSystem(TR("Хост запретил напарникам команды /tp и /tphere.",
                                  "The host has turned off /tp and /tphere for partners."));
            if (m_sharedLife)
                chat.AddSystem(TR("Общая жизнь включена. Если напарник погибнет, миссия хоста провалится.",
                                  "Shared life is on. If a partner dies, the host's mission fails."));
            if (!m_partnerCheats)
                chat.AddSystem(IsHost() ? TR("Чит-коды отключены у всех, и у вас тоже.",
                                             "Cheat codes are off for everyone, including you.")
                                        : TR("Хост отключил чит-коды.", "The host has turned off cheat codes."));
            if (m_phoneHost) LOGI("The host plays on a phone");
            if (onOnline) onOnline();
            break;
        }
        case S_REJECT:
        case S_KICKED: {
            std::string reason = r.Str(), en = r.Str();
            reason = i18n::FromServer(reason, en);
            if (id == S_REJECT) m_failReason = Format(TR("Не удалось войти: %s.", "Could not join: %s."), reason.c_str());
            else if (reason.empty()) m_failReason = TR("Вас выгнали с сервера.", "You were kicked from the server.");
            else m_failReason = Format(TR("Вас выгнали с сервера: %s.", "You were kicked from the server: %s."), reason.c_str());
            LOGW("%s", m_failReason.c_str());
            // shown once: a failed connect by the flow, a kick by onOffline when the connection closes
            break;
        }
        case S_PLAYER_JOIN: {
            PeerInfo p;
            p.id = r.U8();
            p.name = r.Str(64);
            p.isHost = r.Bool();
            if (!r.Ok()) break;
            m_peers[p.id] = p;
            if (p.isHost) m_hostId = p.id;
            if (onPeerJoin) onPeerJoin(p.id);
            break;
        }
        case S_PLAYER_LEAVE: {
            uint8_t pid = r.U8();
            if (onPeerLeave) onPeerLeave(pid);
            m_peers.erase(pid);
            break;
        }
        case S_HOST_CHANGED: {
            m_hostId = r.U8();
            m_phoneHost = false;  // the phone's server ends with its game: a new host is another game's player
            for (auto& [pid, p] : m_peers) p.isHost = pid == m_hostId;
            if (onHostChanged) onHostChanged(m_hostId);
            break;
        }
        case S_CHAT: {
            uint8_t from = r.U8();
            uint32_t rgba = r.U32();
            std::string text = r.Str(), en = r.Str();
            if (!r.Ok()) break;
            if (from == kServerId) {
                chat.Add(i18n::FromServer(text, en), ui::RgbaToArgb(rgba));
            } else {
                uint32_t nameColor = nameColour ? nameColour(from) : from == m_hostId ? 0xFF64B4FF : 0xFF78DC78;
                char hex[16];
                snprintf(hex, sizeof(hex), "{%06X}", nameColor & 0xFFFFFF);
                chat.Add(std::string(hex) + PeerName(from) + "{FFFFFF}: " + text, 0xFFFFFFFF);
            }
            break;
        }
        case S_PINGS: {
            uint8_t n = r.U8();
            for (uint8_t i = 0; i < n && r.Ok(); ++i) {
                uint8_t pid = r.U8();
                uint16_t ping = r.U16();
                auto it = m_peers.find(pid);
                if (it != m_peers.end()) it->second.ping = ping;
            }
            break;
        }
        case S_PROFILE: {
            auto blob = r.Bytes(64 * 1024);
            uint32_t game = r.U32();
            if (r.Ok() && onProfile) onProfile(blob, game);
            break;
        }
        case S_WORLD_BEGIN: {
            m_worldExpected = r.U32();
            m_worldCrc = r.U32();
            m_worldLabel = r.Str(128);
            m_worldRecv = 0;
            if (m_worldExpected > 8 * 1024 * 1024) m_worldExpected = 0;
            m_world.assign(m_worldExpected, 0);
            break;
        }
        case S_WORLD_CHUNK: {
            uint32_t off = r.U32();
            auto bytes = r.Bytes(kWorldChunk);
            // off + size wraps in 32 bits: the bound is checked without the sum
            if (!r.Ok() || off > m_world.size() || bytes.size() > m_world.size() - off) break;
            memcpy(m_world.data() + off, bytes.data(), bytes.size());
            m_worldRecv += (uint32_t)bytes.size();
            break;
        }
        case S_WORLD_END: {
            uint32_t crc = Crc32(m_world.data(), m_world.size());
            if (crc != m_worldCrc) {
                LOGE("Сохранение мира повреждено при передаче (crc %08X != %08X)", crc, m_worldCrc);
                // asked again three times at most: a world too big to take (over 8 MB) came "damaged" for ever
                if (++m_worldRetries <= 3) {
                    chat.AddError(TR("Мир пришёл с ошибкой. Запрашиваем его ещё раз...",
                                     "The world arrived damaged. Requesting it again..."));
                    Writer w(C_WORLD_REQUEST);
                    Send(CH_BULK, w);
                } else {
                    chat.AddError(TR("Мир снова пришёл с ошибкой. Попробуйте подключиться ещё раз.",
                                     "The world arrived damaged again. Try to connect once more."));
                }
            } else {
                m_worldRetries = 0;
                if (onWorld) onWorld(m_world, m_worldLabel);
            }
            m_world.clear();
            m_worldExpected = m_worldRecv = 0;
            break;
        }
        case S_WORLD_NONE:
            if (onWorldNone) onWorldNone();
            break;
        case S_WORLD_NEWGAME:
            if (onWorldNewGame) onWorldNewGame();
            break;
        case S_WORLD_WAIT:
            if (onWorldWait) onWorldWait();
            break;
        case S_INVITE: {
            std::string code = r.Str(32);
            if (r.Ok() && code != m_inviteCode) {
                m_inviteCode = code;
                if (onInvite) onInvite(code);
            }
            break;
        }
        case S_WORLD_WANTED:
            if (onWorldWanted) onWorldWanted();
            break;
        default:
            LOGW("Unknown service message %u", id);
            break;
    }
}

}  // namespace coop

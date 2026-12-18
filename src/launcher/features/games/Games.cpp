#include "features/games/Games.h"

#include <windows.h>

#include <memory>
#include <mutex>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/lib/task/Task.h"

namespace coop::launcher::games {

namespace {

State g_state = State::Idle;
std::vector<Game> g_list;

Answer g_answer = Answer::None;
std::string g_code, g_password, g_host;
crypto::KexPair g_pair;
lobby::Ask g_ask;
Game g_asked;
ULONGLONG g_askedAt = 0;
std::unique_ptr<nat::SignalHub> g_hub;
std::shared_ptr<nat::SignalReplies> g_sent;  // the request on the signalling servers
int g_askSerial = 0;  // answers of a request the player has left behind are dropped

constexpr ULONGLONG kWaitMs = 75000;  // the host answers in its game (Y or N); its mod drops a request after a minute

std::string RandomHex(size_t bytes) {
    std::string out;
    uint8_t b[32];
    crypto::Random(b, bytes);
    for (size_t i = 0; i < bytes; ++i) out += Format("%02x", b[i]);
    return out;
}

}  // namespace

void Refresh() {
    if (g_state == State::Loading) return;
    g_state = State::Loading;
    task::Async([] {
        auto replies = nat::SignalPollAsync(lobby::kTopic, std::to_string(lobby::kKeptSec) + "s");
        for (int i = 0; i < 80 && !replies->Finished(); ++i) Sleep(100);
        bool ok = replies->ok > 0;
        std::vector<Game> list = lobby::Collect(replies->ByTime());
        task::Post([list = std::move(list), ok] {
            g_list = list;
            g_state = ok ? State::Ready : State::Failed;
        });
    });
}

State Status() { return g_state; }
std::vector<Game> List() { return g_list; }

void Ask(const Game& game, const std::string& nickname) {
    Forget();
    g_pair = crypto::NewKexPair();
    g_ask = lobby::Ask{};
    g_ask.nickname = nickname.empty() ? "Player" : nickname;
    g_ask.reply = RandomHex(12);
    memcpy(g_ask.pub, g_pair.pub, crypto::kPubLen);
    g_asked = game;
    g_host = game.host;
    g_answer = Answer::Waiting;
    g_askedAt = GetTickCount64();
    int serial = ++g_askSerial;
    // listening before the request goes: a quick host must not answer into nothing
    g_hub = std::make_unique<nat::SignalHub>();
    g_hub->Start(lobby::ReplyTopic(g_ask.reply), [serial](const std::string& text) {
        task::Post([serial, text] {
            // a late answer counts too: a slow line may keep the servers' word that they took the request, not the request
            if (serial != g_askSerial || g_answer == Answer::Yes || g_answer == Answer::No) return;
            std::string code, password;
            int r = lobby::OpenAnswer(g_pair, g_ask, g_asked.pub, g_asked.id, text, code, password);
            if (r < 0) return;  // somebody else's message on the topic, or one with no invite code
            g_answer = r ? Answer::Yes : Answer::No;
            g_code = code, g_password = password;
            LOGI("Games: the host %s", r ? "let us in" : "said no");
        });
    });
    g_sent = nat::SignalPublishAsync(lobby::AskTopic(game.id), lobby::FormatAsk(g_ask));
    LOGI("Games: asked to join %s", game.host.empty() ? "by an invite link" : ("a game of " + game.modVersion).c_str());
}

Answer Asked() {
    // no server took the request (blocked in this network): the host never gets it, so no minute of waiting (15.12)
    bool lost = g_sent && g_sent->Finished() && !g_sent->ok;
    if (g_answer == Answer::Waiting && (lost || GetTickCount64() - g_askedAt > kWaitMs)) {
        LOGW("Games: %s", lost ? "no signalling server took the request" : "the host did not answer");
        g_answer = Answer::Silent;
    }
    return g_answer;
}

std::string Code() { return g_code; }
std::string Password() { return g_password; }
std::string AskedHost() { return g_host; }

void Forget() {
    ++g_askSerial;
    if (g_hub) {
        // Stop waits for the subscriptions' threads (up to seconds): off the window's thread
        std::shared_ptr<nat::SignalHub> hub(g_hub.release());
        task::Async([hub] { hub->Stop(); });
    }
    g_answer = Answer::None;
    g_code.clear(), g_password.clear();
}

}  // namespace coop::launcher::games

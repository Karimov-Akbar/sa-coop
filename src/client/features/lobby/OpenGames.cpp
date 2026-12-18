#include "features/lobby/OpenGames.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/lib/core/Core.h"

namespace coop::opengames {

namespace {

constexpr uint64_t kPollMs = 8000;   // the servers' answers to the list (the launcher waits as long)
constexpr uint64_t kWaitMs = 75000;  // the host answers in its game (Y or N); its mod drops a request after a minute

State g_state = State::Idle;
std::vector<Game> g_list;
std::shared_ptr<nat::SignalReplies> g_poll;
uint64_t g_pollSince = 0;

std::mutex g_mutex;  // the request: a signalling thread opens its answer, the game's thread reads it
Answer g_answer = Answer::None;
std::string g_code, g_password, g_host;
crypto::KexPair g_pair;
lobby::Ask g_ask;
Game g_asked;
uint64_t g_askedAt = 0;
int g_askSerial = 0;  // answers of a request left behind are dropped
std::unique_ptr<nat::SignalHub> g_hub;
std::shared_ptr<nat::SignalReplies> g_sent;  // the request on the signalling servers

std::string RandomHex(size_t bytes) {
    std::string out;
    uint8_t b[32];
    crypto::Random(b, bytes);
    for (size_t i = 0; i < bytes; ++i) out += Format("%02x", b[i]);
    return out;
}

void StopHub() {
    if (!g_hub) return;
    // Stop waits for the subscriptions' threads (up to seconds): off the game's
    std::thread([hub = std::shared_ptr<nat::SignalHub>(g_hub.release())] { hub->Stop(); }).detach();
}

class Module : public coop::Module {
public:
    const char* Name() const override { return "OpenGames"; }
    void OnGameExit() override { Forget(); }
};
Module g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;

}  // namespace

void Refresh() {
    if (g_state == State::Loading) return;
    g_state = State::Loading;
    g_poll = nat::SignalPollAsync(lobby::kTopic, std::to_string(lobby::kKeptSec) + "s");
    g_pollSince = NowMs();
}

State Status() {
    if (g_state == State::Loading && g_poll && (g_poll->Finished() || NowMs() - g_pollSince > kPollMs)) {
        g_list = lobby::Collect(g_poll->ByTime());
        g_state = g_poll->ok > 0 ? State::Ready : State::Failed;
        g_poll.reset();
    }
    return g_state;
}

std::vector<Game> List() { return g_list; }

void Fill(const std::vector<std::string>& messages) {
    g_poll.reset();
    g_list = lobby::Collect(messages);
    g_state = State::Ready;
}

void Ask(const Game& game, const std::string& nickname) {
    Forget();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pair = crypto::NewKexPair();
    g_ask = lobby::Ask{};
    g_ask.nickname = nickname.empty() ? "Player" : nickname;
    g_ask.reply = RandomHex(12);
    memcpy(g_ask.pub, g_pair.pub, crypto::kPubLen);
    g_asked = game;
    g_host = game.host;
    g_answer = Answer::Waiting;
    g_askedAt = NowMs();
    int serial = ++g_askSerial;
    // listening before the request goes: a quick host must not answer into nothing
    g_hub = std::make_unique<nat::SignalHub>();
    g_hub->Start(lobby::ReplyTopic(g_ask.reply), [serial](const std::string& text) {
        std::lock_guard<std::mutex> lock(g_mutex);
        // a late answer counts too: a slow line may keep the servers' word that they took the request, not the request
        if (serial != g_askSerial || g_answer == Answer::Yes || g_answer == Answer::No) return;
        std::string code, password;
        int r = lobby::OpenAnswer(g_pair, g_ask, g_asked.pub, g_asked.id, text, code, password);
        if (r < 0) return;  // somebody else's message on the topic, or one with no invite code
        g_answer = r ? Answer::Yes : Answer::No;
        g_code = code, g_password = password;
        LOGI("Open games: the host %s", r ? "let us in" : "said no");
    });
    g_sent = nat::SignalPublishAsync(lobby::AskTopic(game.id), lobby::FormatAsk(g_ask));
    LOGI("Open games: asked to join %s", game.host.empty() ? "by an invite link" : ("a game of " + game.modVersion).c_str());
}

Answer Asked() {
    std::lock_guard<std::mutex> lock(g_mutex);
    // no server took the request (blocked in this network): the host never gets it, so no minute of waiting (15.12)
    bool lost = g_sent && g_sent->Finished() && !g_sent->ok;
    if (g_answer == Answer::Waiting && (lost || NowMs() - g_askedAt > kWaitMs)) {
        LOGW("Open games: %s", lost ? "no signalling server took the request" : "the host did not answer");
        g_answer = Answer::Silent;
    }
    return g_answer;
}

std::string Code() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_code;
}

std::string Password() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_password;
}

std::string AskedHost() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_host;
}

void Forget() {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_askSerial;
    StopHub();
    g_answer = Answer::None;
    g_code.clear(), g_password.clear();
}

}  // namespace coop::opengames

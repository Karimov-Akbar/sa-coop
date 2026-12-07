#pragma once

#include <regex>
#include <string>
#include <string_view>

namespace coop::i18n {

// Translate known protocol-67 server messages without changing
// the wire format or requiring an updated server.
inline std::string PortugueseServerText(const std::string& text) {
    struct Entry {
        std::string_view en;
        std::string_view pt;
    };

    static constexpr Entry entries[] = {
        {"Welcome! Type /help to see the commands.",
         "Bem-vindo! Digite /help para ver os comandos."},

        {"wrong password", "senha incorreta"},
        {"the server is full", "o servidor está cheio"},
        {"too many wrong passwords. Wait a minute",
         "muitas tentativas com senha incorreta. Aguarde um minuto"},
        {"the client sent no greeting",
         "o cliente não enviou a mensagem inicial"},
        {"the client sent damaged data",
         "o cliente enviou dados corrompidos"},
        {"a nickname needs 2 to 20 characters (letters, digits, _-.[])",
         "o apelido deve ter de 2 a 20 caracteres (letras, números, _-.[])"},
        {"this nickname is reserved by Windows, pick another one",
         "este apelido é reservado pelo Windows. Escolha outro"},
        {"a player with this nickname is already here",
         "já existe um jogador com este apelido"},
        {"too much data", "excesso de dados"},

        {"Commands: /players, /pm <id> <text>, /me <action>",
         "Comandos: /players, /pm <id> <texto>, /me <ação>"},
        {"For the host: /kick <nickname or number> [reason], /say <text>",
         "Para o anfitrião: /kick <apelido ou número> [motivo], /say <texto>"},
        {"In the game: /tp <number> (go to a player), /tphere <number> (bring a player to you). The F2 window shows the numbers. The player answers Y or N",
         "No jogo: /tp <número> (ir até um jogador), /tphere <número> (trazer um jogador). O menu F2 mostra os números. O jogador responde com Y ou N"},
        {"In the game: /tp (go to your partner), /tphere (bring your partner to you). Your partner answers Y or N",
         "No jogo: /tp (ir até seu parceiro), /tphere (trazer seu parceiro). Seu parceiro responde com Y ou N"},
        {"F2: the players, their money, giving money",
         "F2: jogadores, dinheiro e transferências"},
        {"U: animations. F4: skins",
         "U: animações. F4: skins"},
        {"There is no such player.", "Jogador não encontrado."},
        {"Only the host can kick players.",
         "Somente o anfitrião pode expulsar jogadores."},
        {"Name the player: /kick <nickname or number> [reason].",
         "Informe o jogador: /kick <apelido ou número> [motivo]."},
        {"You cannot kick yourself.", "Você não pode expulsar a si mesmo."},
        {"There is no such command. Type /help to see the commands.",
         "Comando desconhecido. Digite /help para ver os comandos."},
        {"The host is saving the world. Please wait...",
         "O anfitrião está salvando o mundo. Aguarde..."},
        {"The host has not loaded a game yet. Waiting...",
         "O anfitrião ainda não carregou um jogo. Aguardando..."},

        {"in the menu", "no menu"},
        {"loading", "carregando"},
        {"in the game", "no jogo"},
        {"paused", "pausado"}
    };

    for (const auto& entry : entries)
        if (text == entry.en)
            return std::string(entry.pt);

    struct Rule {
        std::regex pattern;
        const char* replacement;
    };

    static const Rule rules[] = {
        {std::regex(R"(^(\S+) joined the game \(host\)\.$)"),
         "$1 entrou na partida (anfitrião)."},
        {std::regex(R"(^(\S+) joined the game\.$)"),
         "$1 entrou na partida."},
        {std::regex(R"(^(\S+) left the game\.$)"),
         "$1 saiu da partida."},
        {std::regex(R"(^(\S+) lost connection to the server\.$)"),
         "$1 perdeu a conexão com o servidor."},
        {std::regex(R"(^(\S+) was kicked from the server: (.*)\.$)"),
         "$1 foi expulso do servidor: $2."},
        {std::regex(R"(^(\S+) was kicked from the server\.$)"),
         "$1 foi expulso do servidor."},
        {std::regex(R"(^(\S+) is the host now\.$)"),
         "$1 agora é o anfitrião."},
        {std::regex(R"(^\[PM from (\S+)\] ([\s\S]*)$)"),
         "[MP de $1] $2"},
        {std::regex(R"(^\[PM to (\S+)\] ([\s\S]*)$)"),
         "[MP para $1] $2"},
        {std::regex(R"(^\[Server\] ([\s\S]*)$)"),
         "[Servidor] $1"},
        {std::regex(R"(^your version of the mod differs \(the server has ([0-9]+), you have ([0-9]+)\)\. Both players need the same version$)"),
         "versão incompatível do mod (servidor: $1, cliente: $2). Ambos precisam da mesma versão"}
    };

    for (const auto& rule : rules)
        if (std::regex_match(text, rule.pattern))
            return std::regex_replace(text, rule.pattern, rule.replacement);

    // Preserve player names, ping and server-side status.
    static const std::regex player(
        R"(^\[([0-9]+)\] (\S+)( \(host\))?, ping ([0-9]+) ms, (in the menu|loading|in the game|paused)$)"
    );

    std::smatch match;

    if (std::regex_match(text, match, player)) {
        return "[" + match[1].str() + "] " + match[2].str()
            + (match[3].matched ? " (anfitrião)" : "")
            + ", ping " + match[4].str() + " ms, "
            + PortugueseServerText(match[5].str());
    }

    // Unknown messages remain unchanged.
    return text;
}

}  // namespace coop::i18n

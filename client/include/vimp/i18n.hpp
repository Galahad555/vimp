// Language of everything the player reads in game (menu, status line, chat
// notices). English by default; Spanish can be picked in the menu or with
// language=es in vimp.ini. The log file stays in English.
#pragma once

#include <atomic>
#include <string>

namespace vimp {

enum class Lang { En = 0, Es = 1 };

inline std::atomic<int>& lang_slot()
{
    static std::atomic<int> v{static_cast<int>(Lang::En)};
    return v;
}
inline Lang ui_lang() { return static_cast<Lang>(lang_slot().load(std::memory_order_relaxed)); }
inline void set_ui_lang(Lang l) { lang_slot().store(static_cast<int>(l), std::memory_order_relaxed); }

// The English text, or the Spanish one when Spanish is picked.
inline const char* tr(const char* en, const char* es) { return ui_lang() == Lang::Es ? es : en; }
inline std::string trs(const char* en, const char* es) { return tr(en, es); }

// Texts that come from the network library or the server (always in English):
// connection reasons, server notices in the chat, IP labels. Spanish when
// Spanish is picked.
inline std::string localize(std::string s)
{
    if (ui_lang() != Lang::Es)
        return s;
    static const std::pair<const char*, const char*> kExact[] = {
        {"disconnected", "desconectado"},
        {"could not connect", "no se pudo conectar"},
        {"connection to the server lost", "conexion perdida con el servidor"},
        {"network error", "error de red"},
        {"server not responding (timed out)", "no responde el servidor (tiempo agotado)"},
        {"could not start the connection", "no se pudo iniciar la conexion"},
    };
    for (const auto& [en, es] : kExact)
        if (s == en)
            return es;
    static const std::pair<const char*, const char*> kParts[] = {
        {"rejected: ", "rechazado: "},
        {"server full", "servidor lleno"},
        {" joined the game", " se unio a la partida"},
        {" left the game", " salio de la partida"},
        {"Online: ", "Conectados: "},
        {"invalid address: ", "direccion invalida: "},
        {"different protocol version", "version de protocolo distinta"},
        {"(server v", "(servidor v"},
        {", client v", ", cliente v"},
        {"Update both to the same vimp version.", "Actualicen los dos a la misma version de vimp."},
        {"could not open UDP port", "no se pudo abrir el puerto UDP"},
        {"(is another server already running?)", "(ya hay otro servidor abierto?)"},
        {" (your network", " (tu red"},
        {", won't work)", ", no sirve)"},
    };
    for (const auto& [en, es] : kParts)
        for (std::size_t at = s.find(en); at != std::string::npos; at = s.find(en, at + std::string(es).size()))
            s.replace(at, std::string(en).size(), es);
    return s;
}

inline const char* lang_code(Lang l) { return l == Lang::Es ? "es" : "en"; }
inline Lang parse_lang(const std::string& s) { return s == "es" || s == "ES" || s == "spanish" ? Lang::Es : Lang::En; }
inline const char* lang_name(Lang l) { return l == Lang::Es ? "Espanol" : "English"; }

} // namespace vimp

// vimp-server: dedicated server process. Players can also host from inside the game
// (the plugin embeds the same server), so this is optional.
#include "vimp/discovery.hpp"
#include "vimp/server.hpp"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <string>

namespace {
std::atomic<bool> g_quit{false};
void on_signal(int) { g_quit = true; }

void print_usage()
{
    std::puts(
        "vimp-server [opciones]\n"
        "  --port N       puerto UDP del juego (por defecto 7777)\n"
        "  --name TEXTO   nombre del servidor\n"
        "  --max N        jugadores maximos (1-32, por defecto 8)\n"
        "  --no-lan       no responder a la busqueda LAN\n"
        "  --help         esta ayuda");
}

void log_line(const std::string& s)
{
    const std::time_t t = std::time(nullptr);
    char ts[16] = {};
    std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&t));
    std::printf("[%s] %s\n", ts, s.c_str());
    std::fflush(stdout);
}
} // namespace

int main(int argc, char** argv)
{
    vimp::ServerConfig cfg;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--port")
            cfg.port = static_cast<uint16_t>(std::atoi(next().c_str()));
        else if (a == "--name")
            cfg.name = next();
        else if (a == "--max")
            cfg.max_players = static_cast<std::size_t>(std::atoi(next().c_str()));
        else if (a == "--no-lan")
            cfg.lan_discovery = false;
        else if (a == "--help" || a == "-h") {
            print_usage();
            return 0;
        } else {
            std::printf("opcion desconocida: %s\n", a.c_str());
            print_usage();
            return 2;
        }
    }
    if (cfg.port == 0)
        cfg.port = vimp::kDefaultPort;

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    vimp::Server server(cfg, log_line);
    if (!server.start()) {
        log_line("error: " + server.error());
        return 1;
    }
    for (const auto& ip : vimp::local_ipv4_addresses())
        log_line("tus amigos pueden entrar con la IP " + ip + ":" + std::to_string(cfg.port));
    log_line("Ctrl+C para cerrar");
    while (!g_quit)
        server.step(10);
    server.stop();
    return 0;
}

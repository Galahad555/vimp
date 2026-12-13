#include "vimp/net.hpp"

#include <enet/enet.h>

#include <cstring>

namespace vimp {

namespace {
std::mutex g_lib_mu;
int g_lib_refs = 0;

const auto g_epoch = std::chrono::steady_clock::now();
} // namespace

uint32_t now_ms()
{
    return static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_epoch)
            .count());
}

double now_ms_f()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_epoch).count();
}

NetLibrary::NetLibrary()
{
    std::lock_guard<std::mutex> lk(g_lib_mu);
    if (g_lib_refs == 0) {
        if (enet_initialize() != 0)
            return;
    }
    ++g_lib_refs;
    ok_ = true;
}

NetLibrary::~NetLibrary()
{
    if (!ok_)
        return;
    std::lock_guard<std::mutex> lk(g_lib_mu);
    if (--g_lib_refs == 0)
        enet_deinitialize();
}

NetClient::NetClient() = default;

NetClient::~NetClient() { stop_thread(); }

void NetClient::stop_thread()
{
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
    stop_ = false;
}

void NetClient::connect(const std::string& host, uint16_t port, Hello hello)
{
    stop_thread();
    {
        std::lock_guard<std::mutex> lk(mu_);
        outbox_.clear();
    }
    status_ = ClientStatus::Connecting;
    thread_ = std::thread([this, host, port, hello = std::move(hello)]() mutable {
        run(host, port, std::move(hello));
    });
}

void NetClient::disconnect()
{
    stop_thread();
    status_ = ClientStatus::Idle;
}

void NetClient::send(const Message& msg)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (outbox_.size() > 1024)
        outbox_.erase(outbox_.begin(), outbox_.begin() + 512); // never grow without bound
    outbox_.push_back(msg);
}

std::vector<ClientEvent> NetClient::poll()
{
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<ClientEvent> out;
    out.swap(inbox_);
    return out;
}

void NetClient::run(std::string host, uint16_t port, Hello hello)
{
    auto push_event = [this](ClientEvent ev) {
        std::lock_guard<std::mutex> lk(mu_);
        inbox_.push_back(std::move(ev));
    };
    auto fail = [&](const std::string& why) {
        status_ = ClientStatus::Failed;
        push_event({ClientEvent::Kind::Disconnected, why, {}});
    };

    lib_ = std::make_unique<NetLibrary>();
    if (!lib_->ok()) {
        fail("no se pudo iniciar la red (enet_initialize)");
        return;
    }

    ENetHost* client = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    if (!client) {
        fail("no se pudo crear el socket UDP");
        return;
    }
    ENetAddress addr{};
    if (enet_address_set_host(&addr, host.c_str()) != 0) {
        enet_host_destroy(client);
        fail("direccion invalida: " + host);
        return;
    }
    addr.port = port;
    ENetPeer* peer = enet_host_connect(client, &addr, kChannelCount, kProtocolVersion);
    if (!peer) {
        enet_host_destroy(client);
        fail("no se pudo iniciar la conexion");
        return;
    }
    enet_peer_timeout(peer, 0, 4000, 10000);

    const uint32_t started = now_ms();
    bool transport_up = false;
    bool ended = false;
    std::string end_reason = "desconectado";

    auto send_now = [&](const Message& m) {
        const auto bytes = encode(m);
        const bool state = is_state_message(m);
        ENetPacket* pkt = enet_packet_create(bytes.data(), bytes.size(),
                                             state ? 0u : static_cast<enet_uint32>(ENET_PACKET_FLAG_RELIABLE));
        if (enet_peer_send(peer, state ? kChannelState : kChannelReliable, pkt) != 0)
            enet_packet_destroy(pkt);
        bytes_out_ += bytes.size();
    };

    while (!stop_ && !ended) {
        if (!transport_up && now_ms() - started > 8000u) {
            end_reason = "no responde el servidor (tiempo agotado)";
            break;
        }
        if (transport_up) {
            std::vector<Message> out;
            {
                std::lock_guard<std::mutex> lk(mu_);
                out.swap(outbox_);
            }
            for (const auto& m : out)
                send_now(m);
            rtt_ms_ = peer->roundTripTime;
        }

        ENetEvent ev;
        int rc = enet_host_service(client, &ev, 5);
        while (rc > 0) {
            switch (ev.type) {
            case ENET_EVENT_TYPE_CONNECT:
                transport_up = true;
                status_ = ClientStatus::Handshake;
                send_now(Message{hello});
                break;
            case ENET_EVENT_TYPE_RECEIVE: {
                bytes_in_ += ev.packet->dataLength;
                auto msg = decode(ev.packet->data, ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
                if (msg) {
                    if (std::holds_alternative<Welcome>(*msg)) {
                        status_ = ClientStatus::Connected;
                        push_event({ClientEvent::Kind::Connected, {}, *msg});
                    } else if (auto* rej = std::get_if<Reject>(&*msg)) {
                        end_reason = "rechazado: " + rej->reason;
                        push_event({ClientEvent::Kind::Message, {}, *msg});
                    } else {
                        push_event({ClientEvent::Kind::Message, {}, std::move(*msg)});
                    }
                }
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT:
                ended = true;
                if (!transport_up)
                    end_reason = "no se pudo conectar";
                else if (end_reason == "desconectado")
                    end_reason = "conexion perdida con el servidor";
                break;
            default:
                break;
            }
            if (ended)
                break;
            rc = enet_host_check_events(client, &ev);
        }
        if (rc < 0) {
            end_reason = "error de red";
            break;
        }
    }

    if (!ended) {
        // Polite disconnect: flush and wait briefly for the ack.
        enet_peer_disconnect(peer, 0);
        ENetEvent ev;
        const uint32_t t0 = now_ms();
        bool done = false;
        while (!done && now_ms() - t0 < 300u && enet_host_service(client, &ev, 20) >= 0) {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE)
                enet_packet_destroy(ev.packet);
            else if (ev.type == ENET_EVENT_TYPE_DISCONNECT)
                done = true;
        }
        if (!done)
            enet_peer_reset(peer);
    }
    enet_host_destroy(client);
    lib_.reset();
    if (stop_) {
        status_ = ClientStatus::Idle;
        return;
    }
    fail(end_reason);
}

} // namespace vimp

// Thin, thread-safe wrappers over ENet used by the plugin, the server and the bot.
#pragma once

#include "vimp/proto.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vimp {

// Monotonic milliseconds since the first call in this process.
uint32_t now_ms();
double now_ms_f();

// ENet must be initialised once per process; this is reference counted.
class NetLibrary {
public:
    NetLibrary();
    ~NetLibrary();
    NetLibrary(const NetLibrary&) = delete;
    NetLibrary& operator=(const NetLibrary&) = delete;
    bool ok() const { return ok_; }

private:
    bool ok_ = false;
};

enum class ClientStatus { Idle, Connecting, Handshake, Connected, Failed };

struct ClientEvent {
    enum class Kind { Connected, Disconnected, Message } kind = Kind::Message;
    std::string reason;        // Disconnected
    Message msg{};             // Message
};

// Runs ENet on its own thread. All public methods are safe to call from any thread.
class NetClient {
public:
    NetClient();
    ~NetClient();
    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    // Starts connecting. hello is sent as soon as the transport is up.
    void connect(const std::string& host, uint16_t port, Hello hello);
    void disconnect();

    // Queued and sent by the network thread. States go unreliable on channel 1.
    void send(const Message& msg);

    // Moves out everything received since the last call.
    std::vector<ClientEvent> poll();

    ClientStatus status() const { return status_.load(); }
    uint32_t rtt_ms() const { return rtt_ms_.load(); }
    uint64_t bytes_in() const { return bytes_in_.load(); }
    uint64_t bytes_out() const { return bytes_out_.load(); }

private:
    void run(std::string host, uint16_t port, Hello hello);
    void stop_thread();

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<ClientStatus> status_{ClientStatus::Idle};
    std::atomic<uint32_t> rtt_ms_{0};
    std::atomic<uint64_t> bytes_in_{0};
    std::atomic<uint64_t> bytes_out_{0};

    std::mutex mu_;
    std::vector<Message> outbox_;
    std::vector<ClientEvent> inbox_;
    std::unique_ptr<NetLibrary> lib_;
};

} // namespace vimp

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::rpg {

// Неблокирующий однопоточный TCP-сервер отладки строго на 127.0.0.1.
// Опрашивается из игрового RunFrame — никаких фоновых потоков и гонок данных.
class DebugSocketServer {
public:
    using CommandHandler = std::function<std::string(std::string_view command_line)>;

    DebugSocketServer() = default;
    ~DebugSocketServer();

    DebugSocketServer(const DebugSocketServer&) = delete;
    DebugSocketServer& operator=(const DebugSocketServer&) = delete;

    bool Start(std::uint16_t port, std::string* out_error = nullptr);
    void Stop() noexcept;

    void Poll(const CommandHandler& handler);

    bool IsRunning() const noexcept { return running_; }
    std::uint16_t Port() const noexcept { return port_; }
    std::size_t ClientCount() const noexcept { return clients_.size(); }

private:
    static constexpr std::uintptr_t kInvalidHandle = static_cast<std::uintptr_t>(-1);
    static constexpr std::size_t kMaxClients = 4U;
    static constexpr std::size_t kMaxLineBytes = 4096U;

    struct ClientSlot {
        std::uintptr_t handle = kInvalidHandle;
        std::string recv_buf;
    };

    static void CloseHandle(std::uintptr_t handle) noexcept;
    static bool SetNonBlocking(std::uintptr_t handle) noexcept;
    static void SendAllNonBlocking(std::uintptr_t handle, std::string_view payload) noexcept;

    bool running_ = false;
    bool wsa_initialized_ = false;
    std::uint16_t port_ = 0;
    std::uintptr_t listen_handle_ = kInvalidHandle;
    std::vector<ClientSlot> clients_;
};

} // namespace dequake::rpg

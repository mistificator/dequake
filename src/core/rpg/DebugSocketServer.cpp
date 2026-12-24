#include "rpg/DebugSocketServer.hpp"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace dequake::rpg {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kNativeInvalid = INVALID_SOCKET;

bool LastErrorWouldBlock() noexcept {
    const int err = ::WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINTR;
}
#else
using NativeSocket = int;
constexpr NativeSocket kNativeInvalid = -1;

bool LastErrorWouldBlock() noexcept {
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR;
}
#endif

NativeSocket ToNative(std::uintptr_t h) noexcept {
    return (h == static_cast<std::uintptr_t>(-1)) ? kNativeInvalid : static_cast<NativeSocket>(h);
}

std::uintptr_t FromNative(NativeSocket s) noexcept {
    return (s == kNativeInvalid) ? static_cast<std::uintptr_t>(-1) : static_cast<std::uintptr_t>(s);
}

} // namespace

DebugSocketServer::~DebugSocketServer() {
    Stop();
}

void DebugSocketServer::CloseHandle(std::uintptr_t handle) noexcept {
    const NativeSocket s = ToNative(handle);
    if (s == kNativeInvalid) {
        return;
    }
#ifdef _WIN32
    ::closesocket(s);
#else
    ::close(s);
#endif
}

bool DebugSocketServer::SetNonBlocking(std::uintptr_t handle) noexcept {
    const NativeSocket s = ToNative(handle);
    if (s == kNativeInvalid) {
        return false;
    }
#ifdef _WIN32
    u_long mode = 1;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    const int flags = ::fcntl(s, F_GETFL, 0);
    return (flags >= 0) && (::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0);
#endif
}

void DebugSocketServer::SendAllNonBlocking(std::uintptr_t handle, std::string_view payload) noexcept {
    const NativeSocket s = ToNative(handle);
    if (s == kNativeInvalid || payload.empty()) {
        return;
    }
#ifdef MSG_NOSIGNAL
    constexpr int kFlags = MSG_NOSIGNAL;
#else
    constexpr int kFlags = 0;
#endif
    const char* ptr = payload.data();
    std::size_t remaining = payload.size();
    for (int attempts = 0; remaining > 0 && attempts < 8; ++attempts) {
        const int chunk = static_cast<int>(std::min<std::size_t>(remaining, 4096U));
        const int sent = static_cast<int>(::send(s, ptr, chunk, kFlags));
        if (sent <= 0) {
            break;
        }
        ptr += sent;
        remaining -= static_cast<std::size_t>(sent);
    }
}

bool DebugSocketServer::Start(std::uint16_t port, std::string* out_error) {
    Stop();
    if (port == 0) {
        return false;
    }

#ifdef _WIN32
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        if (out_error) *out_error = "WSAStartup failed";
        return false;
    }
    wsa_initialized_ = true;
#endif

    const NativeSocket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNativeInvalid) {
        if (out_error) *out_error = "Failed to create TCP socket";
        Stop();
        return false;
    }

    const int reuse = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // Только localhost (127.0.0.1)
    addr.sin_port = htons(port);

    if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (out_error) *out_error = "Failed to bind 127.0.0.1:" + std::to_string(port);
        CloseHandle(FromNative(s));
        Stop();
        return false;
    }

    if (::listen(s, 4) != 0) {
        if (out_error) *out_error = "listen() failed on debug socket";
        CloseHandle(FromNative(s));
        Stop();
        return false;
    }

    listen_handle_ = FromNative(s);
    if (!SetNonBlocking(listen_handle_)) {
        if (out_error) *out_error = "Failed to set non-blocking mode on debug socket";
        Stop();
        return false;
    }

    port_ = port;
    running_ = true;
    return true;
}

void DebugSocketServer::Stop() noexcept {
    for (auto& cl : clients_) {
        CloseHandle(cl.handle);
    }
    clients_.clear();

    if (listen_handle_ != kInvalidHandle) {
        CloseHandle(listen_handle_);
        listen_handle_ = kInvalidHandle;
    }

    running_ = false;
    port_ = 0;

#ifdef _WIN32
    if (wsa_initialized_) {
        ::WSACleanup();
        wsa_initialized_ = false;
    }
#endif
}

void DebugSocketServer::Poll(const CommandHandler& handler) {
    if (!running_ || listen_handle_ == kInvalidHandle) {
        return;
    }

    // 1. Принимаем входящие подключения от Dequake Studio (неблокирующе)
    const NativeSocket listener = ToNative(listen_handle_);
    for (int i = 0; i < 4; ++i) {
        sockaddr_in peer{};
#ifdef _WIN32
        int peer_len = sizeof(peer);
#else
        socklen_t peer_len = sizeof(peer);
#endif
        const NativeSocket client = ::accept(listener, reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (client == kNativeInvalid) {
            break;
        }
        const std::uintptr_t h = FromNative(client);
        if (clients_.size() >= kMaxClients || !SetNonBlocking(h)) {
            CloseHandle(h);
            continue;
        }
        clients_.push_back(ClientSlot{ h, {} });
    }

    // 2. Читаем доступные строки и сразу отправляем ответы
    char tmp[1024];
    for (std::size_t i = 0; i < clients_.size(); ) {
        ClientSlot& cl = clients_[i];
        const NativeSocket s = ToNative(cl.handle);
        bool drop = false;

        for (int reads = 0; reads < 8; ++reads) {
            const int n = static_cast<int>(::recv(s, tmp, static_cast<int>(sizeof(tmp)), 0));
            if (n > 0) {
                if (cl.recv_buf.size() + static_cast<std::size_t>(n) > kMaxLineBytes * 4U) {
                    drop = true;
                    break;
                }
                cl.recv_buf.append(tmp, static_cast<std::size_t>(n));
            } else if (n == 0) {
                drop = true;
                break;
            } else {
                if (!LastErrorWouldBlock()) {
                    drop = true;
                }
                break;
            }
        }

        if (!drop) {
            std::size_t nl = std::string::npos;
            while ((nl = cl.recv_buf.find('\n')) != std::string::npos) {
                std::string line = cl.recv_buf.substr(0, nl);
                cl.recv_buf.erase(0, nl + 1U);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (line.empty()) {
                    continue;
                }

                std::string reply = handler ? handler(line) : std::string("ERR no_handler");
                if (reply.empty() || reply.back() != '\n') {
                    reply.push_back('\n');
                }
                SendAllNonBlocking(cl.handle, reply);
            }
        }

        if (drop) {
            CloseHandle(cl.handle);
            clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

} // namespace dequake::rpg

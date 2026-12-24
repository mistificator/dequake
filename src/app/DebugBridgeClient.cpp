#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "DebugBridgeClient.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cstring>

namespace dequake::app {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kNativeInvalid = INVALID_SOCKET;

bool WouldBlockOrInProgress() noexcept {
    const int err = ::WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEINTR;
}

void CloseNative(NativeSocket s) noexcept {
    if (s != kNativeInvalid) {
        ::closesocket(s);
    }
}

bool SetNonBlockingNative(NativeSocket s) noexcept {
    u_long mode = 1;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
}
#else
using NativeSocket = int;
constexpr NativeSocket kNativeInvalid = -1;

bool WouldBlockOrInProgress() noexcept {
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS || errno == EINTR;
}

void CloseNative(NativeSocket s) noexcept {
    if (s != kNativeInvalid) {
        ::close(s);
    }
}

bool SetNonBlockingNative(NativeSocket s) noexcept {
    const int flags = ::fcntl(s, F_GETFL, 0);
    return (flags >= 0) && (::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0);
}
#endif

NativeSocket ToNative(std::uintptr_t h) noexcept {
    return (h == static_cast<std::uintptr_t>(-1)) ? kNativeInvalid : static_cast<NativeSocket>(h);
}

std::uintptr_t FromNative(NativeSocket s) noexcept {
    return (s == kNativeInvalid) ? static_cast<std::uintptr_t>(-1) : static_cast<std::uintptr_t>(s);
}

} // namespace

DebugBridgeClient::DebugBridgeClient(QObject* parent)
    : QObject(parent) {
#ifdef _WIN32
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        wsa_initialized_ = true;
    }
#endif
    poll_timer_.setInterval(40);
    connect(&poll_timer_, &QTimer::timeout, this, &DebugBridgeClient::PollSocket);
}

DebugBridgeClient::~DebugBridgeClient() {
    CloseSocketOnly();
#ifdef _WIN32
    if (wsa_initialized_) {
        ::WSACleanup();
        wsa_initialized_ = false;
    }
#endif
}

void DebugBridgeClient::CloseSocketOnly() noexcept {
    poll_timer_.stop();
    if (sock_handle_ != kInvalidHandle) {
        CloseNative(ToNative(sock_handle_));
        sock_handle_ = kInvalidHandle;
    }
    connecting_ = false;
    connected_ = false;
    send_buf_.clear();
    recv_buf_.clear();
}

void DebugBridgeClient::ConnectTo(const std::string& host, std::uint16_t port) {
    Disconnect();

    std::string target_host = std::string(util::TrimAscii(host));
    if (target_host.empty() || util::EqualsIgnoreCase(target_host, "localhost")) {
        target_host = "127.0.0.1";
    }
    host_ = target_host;
    port_ = port;

    if (port == 0) {
        emit errorOccurred("Invalid debug port (0).");
        return;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, target_host.c_str(), &addr.sin_addr) != 1) {
        emit errorOccurred(
            QString("Invalid IPv4 host '%1' (use 127.0.0.1 or localhost).")
                .arg(QString::fromStdString(target_host)));
        return;
    }

    const NativeSocket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNativeInvalid) {
        emit errorOccurred("Failed to create TCP client socket.");
        return;
    }

    if (!SetNonBlockingNative(s)) {
        CloseNative(s);
        emit errorOccurred("Failed to enable non-blocking socket mode.");
        return;
    }

    const int rc = ::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    sock_handle_ = FromNative(s);

    if (rc == 0) {
        connecting_ = false;
        connected_ = true;
        poll_timer_.start();
        emit connected();
        return;
    }

    if (!WouldBlockOrInProgress()) {
        CloseSocketOnly();
        emit errorOccurred(
            QString("Connection refused on %1:%2 (is Quake II running with Dequake DLL?)")
                .arg(QString::fromStdString(host_))
                .arg(port_));
        return;
    }

    connecting_ = true;
    connected_ = false;
    connect_timer_.restart();
    poll_timer_.start();
}

void DebugBridgeClient::Disconnect(const QString& reason) {
    const bool was_active = (sock_handle_ != kInvalidHandle || connected_ || connecting_);
    CloseSocketOnly();
    if (was_active) {
        emit disconnected(reason);
    }
}

bool DebugBridgeClient::SendCommand(const QString& line) {
    if (!connected_ || sock_handle_ == kInvalidHandle) {
        return false;
    }
    QString clean = line;
    clean.replace('\r', ' ');
    clean.replace('\n', ' ');
    clean = clean.trimmed();
    if (clean.isEmpty()) {
        return false;
    }

    const QByteArray utf8 = clean.toUtf8();
    send_buf_.append(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    send_buf_.push_back('\n');
    FlushSendBuffer();
    return connected_;
}

void DebugBridgeClient::FlushSendBuffer() {
    if (!connected_ || sock_handle_ == kInvalidHandle || send_buf_.empty()) {
        return;
    }

    const NativeSocket s = ToNative(sock_handle_);
#ifdef MSG_NOSIGNAL
    constexpr int kFlags = MSG_NOSIGNAL;
#else
    constexpr int kFlags = 0;
#endif

    while (!send_buf_.empty()) {
        const int chunk = static_cast<int>(std::min<std::size_t>(send_buf_.size(), 4096U));
        const int sent = static_cast<int>(::send(s, send_buf_.data(), chunk, kFlags));
        if (sent > 0) {
            send_buf_.erase(0, static_cast<std::size_t>(sent));
        } else if (sent < 0 && WouldBlockOrInProgress()) {
            break;
        } else {
            Disconnect("Connection lost while sending command.");
            return;
        }
    }
}

void DebugBridgeClient::PollSocket() {
    if (sock_handle_ == kInvalidHandle) {
        poll_timer_.stop();
        return;
    }

    const NativeSocket s = ToNative(sock_handle_);

    if (connecting_) {
        fd_set write_fds;
        fd_set except_fds;
        FD_ZERO(&write_fds);
        FD_ZERO(&except_fds);
        FD_SET(s, &write_fds);
        FD_SET(s, &except_fds);

        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 0;

#ifdef _WIN32
        const int ready = ::select(0, nullptr, &write_fds, &except_fds, &tv);
#else
        const int ready = ::select(s + 1, nullptr, &write_fds, &except_fds, &tv);
#endif
        if (ready > 0) {
            int so_err = 0;
#ifdef _WIN32
            int opt_len = static_cast<int>(sizeof(so_err));
#else
            socklen_t opt_len = static_cast<socklen_t>(sizeof(so_err));
#endif
            ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &opt_len);
            if (FD_ISSET(s, &except_fds) || so_err != 0) {
                CloseSocketOnly();
                emit errorOccurred(
                    QString("Could not connect to %1:%2 (game not running or port busy)")
                        .arg(QString::fromStdString(host_))
                        .arg(port_));
                emit disconnected("Connect failed");
                return;
            }
            if (FD_ISSET(s, &write_fds)) {
                connecting_ = false;
                connected_ = true;
                emit connected();
                FlushSendBuffer();
                return;
            }
        }

        if (connect_timer_.elapsed() >= kConnectTimeoutMs) {
            CloseSocketOnly();
            emit errorOccurred(
                QString("Connection timeout (%1:%2)")
                    .arg(QString::fromStdString(host_))
                    .arg(port_));
            emit disconnected("Timeout");
        }
        return;
    }

    if (!connected_) {
        return;
    }

    FlushSendBuffer();
    if (!connected_) {
        return;
    }

    char tmp[1024];
    for (int i = 0; i < 8; ++i) {
        const int n = static_cast<int>(::recv(s, tmp, static_cast<int>(sizeof(tmp)), 0));
        if (n > 0) {
            recv_buf_.append(tmp, static_cast<std::size_t>(n));
        } else if (n == 0) {
            Disconnect("Game closed debug connection.");
            return;
        } else {
            if (!WouldBlockOrInProgress()) {
                Disconnect("Socket read error.");
            }
            break;
        }
    }

    std::size_t nl = std::string::npos;
    while ((nl = recv_buf_.find('\n')) != std::string::npos) {
        std::string line = recv_buf_.substr(0, nl);
        recv_buf_.erase(0, nl + 1U);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        emit lineReceived(QString::fromUtf8(line.data(), static_cast<qsizetype>(line.size())));
    }
}

} // namespace dequake::app
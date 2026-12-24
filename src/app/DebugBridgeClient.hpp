#pragma once

#include <cstdint>
#include <string>

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

namespace dequake::app {

class DebugBridgeClient final : public QObject {
    Q_OBJECT

public:
    explicit DebugBridgeClient(QObject* parent = nullptr);
    ~DebugBridgeClient() override;

    DebugBridgeClient(const DebugBridgeClient&) = delete;
    DebugBridgeClient& operator=(const DebugBridgeClient&) = delete;

    void ConnectTo(const std::string& host, std::uint16_t port);
    void Disconnect(const QString& reason = {});

    bool SendCommand(const QString& line);

    bool IsConnected() const noexcept { return connected_; }
    bool IsConnecting() const noexcept { return connecting_; }
    const std::string& Host() const noexcept { return host_; }
    std::uint16_t Port() const noexcept { return port_; }

signals:
    void connected();
    void disconnected(const QString& reason);
    void lineReceived(const QString& line);
    void errorOccurred(const QString& message);

private:
    static constexpr std::uintptr_t kInvalidHandle = static_cast<std::uintptr_t>(-1);
    static constexpr qint64 kConnectTimeoutMs = 2500;

    void PollSocket();
    void FlushSendBuffer();
    void CloseSocketOnly() noexcept;

    std::uintptr_t sock_handle_ = kInvalidHandle;
    bool wsa_initialized_ = false;
    bool connecting_ = false;
    bool connected_ = false;
    std::string host_ = "127.0.0.1";
    std::uint16_t port_ = 27980;

    std::string send_buf_;
    std::string recv_buf_;
    QTimer poll_timer_;
    QElapsedTimer connect_timer_;
};

} // namespace dequake::app
#pragma once

#include "DebugBridgeClient.hpp"

#include <deque>
#include <string>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>

namespace dequake::app {

class DebugBridgeDock final : public QDockWidget {
    Q_OBJECT

public:
    explicit DebugBridgeDock(QWidget* parent = nullptr);
    ~DebugBridgeDock() override;

    void Configure(const std::string& host, int port, bool auto_hot_reload);
    void SetAvailableDialogues(const std::vector<std::string>& dialogue_ids);

    std::string Host() const;
    int Port() const noexcept;
    bool AutoHotReloadEnabled() const noexcept;
    bool IsConnected() const noexcept { return client_.IsConnected(); }

    // Вызывается из MainWindow при сохранении патча/диалога/remap_rules
    void TriggerHotReload(const QString& reason);

    // Телепортирует игрока в Quake II по координатам камеры Студии
    void TeleportPlayerTo(float x, float y, float z, float yaw_deg, float pitch_deg);

signals:
    void teleportPlayerToCameraRequested();
    void moveCameraToPlayerRequested(float x, float y, float z, float yaw_deg, float pitch_deg);
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);

private:
    enum class RequestTag {
        ConsoleLog,
        SilentStatusPoll,
        GetPosForCamera
    };

    void BuildUi();
    void UpdateUiState();
    void AppendLog(const QString& text);
    void SendTracked(const QString& raw_cmd, RequestTag tag, bool echo_in_log = true);
    void HandleStatusJsonReply(const QString& json_text);

    void OnToggleConnect();
    void OnSendConsoleInput();
    void OnApplyHudProfile();
    void OnOpenDialogueInGame();
    void OnSocketConnected();
    void OnSocketDisconnected(const QString& reason);
    void OnSocketLine(const QString& line);

    DebugBridgeClient client_;
    QTimer status_timer_;
    std::deque<RequestTag> pending_tags_;

    QLineEdit* host_edit_ = nullptr;
    QSpinBox* port_spin_ = nullptr;
    QPushButton* connect_btn_ = nullptr;
    QLabel* conn_status_label_ = nullptr;
    QLabel* live_info_label_ = nullptr;

    QCheckBox* auto_reload_check_ = nullptr;
    QCheckBox* in_place_check_ = nullptr;
    QPushButton* reload_btn_ = nullptr;
    QPushButton* reload_in_place_btn_ = nullptr;
    QPushButton* tp_to_cam_btn_ = nullptr;
    QPushButton* cam_to_player_btn_ = nullptr;

    QComboBox* hud_combo_ = nullptr;
    QPushButton* apply_hud_btn_ = nullptr;
    QComboBox* talk_combo_ = nullptr;
    QPushButton* talk_btn_ = nullptr;
    QPushButton* add_stroyent_btn_ = nullptr;
    QPushButton* rpg_status_btn_ = nullptr;

    QPlainTextEdit* console_log_ = nullptr;
    QLineEdit* cmd_edit_ = nullptr;
    QPushButton* send_btn_ = nullptr;
};

} // namespace dequake::app
#include "DebugBridgeDock.hpp"

#include <array>
#include <locale>
#include <sstream>

#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTime>
#include <QVBoxLayout>
#include <QWidget>

#include <nlohmann/json.hpp>

namespace dequake::app {

namespace {

bool IsRawProtocolCommand(const QString& trimmed) {
    const int sep = trimmed.indexOf(' ');
    const QString verb = (sep > 0 ? trimmed.left(sep) : trimmed).toUpper();

    static constexpr std::array<const char*, 12> kProtocolVerbs = {
        "PING", "STATUS", "GET_POS", "TP", "RELOAD", "RELOAD_IN_PLACE",
        "HUD", "HUD_GET", "TALK", "RPG", "RPG_STATE", "CMD"
    };
    for (const char* p : kProtocolVerbs) {
        if (verb == QLatin1String(p)) {
            return true;
        }
    }
    return false;
}

} // namespace

DebugBridgeDock::DebugBridgeDock(QWidget* parent)
    : QDockWidget("Live Game Bridge (Socket)", parent)
    , client_(this) {
    setObjectName("DebugBridgeDock");
    setAllowedAreas(Qt::BottomDockWidgetArea | Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    BuildUi();

    status_timer_.setInterval(1000);
    connect(&status_timer_, &QTimer::timeout, this, [this]() {
        if (client_.IsConnected() && pending_tags_.size() < 4U) {
            SendTracked("STATUS", RequestTag::SilentStatusPoll, false);
        }
    });

    connect(&client_, &DebugBridgeClient::connected, this, &DebugBridgeDock::OnSocketConnected);
    connect(&client_, &DebugBridgeClient::disconnected, this, &DebugBridgeDock::OnSocketDisconnected);
    connect(&client_, &DebugBridgeClient::lineReceived, this, &DebugBridgeDock::OnSocketLine);
    connect(&client_, &DebugBridgeClient::errorOccurred, this, [this](const QString& err) {
        AppendLog("[ERR] " + err);
        emit statusMessageRequested("Debug Bridge: " + err, 4500);
        UpdateUiState();
    });

    UpdateUiState();
}

DebugBridgeDock::~DebugBridgeDock() {
    status_timer_.stop();
    client_.Disconnect();
}

void DebugBridgeDock::BuildUi() {
    auto* body = new QWidget(this);
    auto* root = new QVBoxLayout(body);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(5);

    // 1. Строка подключения
    auto* conn_row = new QHBoxLayout();
    conn_row->setSpacing(6);

    conn_row->addWidget(new QLabel("Host:", body));
    host_edit_ = new QLineEdit("127.0.0.1", body);
    host_edit_->setMinimumWidth(110);
    host_edit_->setMaximumWidth(160);
    conn_row->addWidget(host_edit_);

    conn_row->addWidget(new QLabel("Port:", body));
    port_spin_ = new QSpinBox(body);
    port_spin_->setRange(1, 65535);
    port_spin_->setValue(27980);
    port_spin_->setMinimumWidth(112);
    port_spin_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    port_spin_->setAccelerated(true);
    conn_row->addWidget(port_spin_);

    connect_btn_ = new QPushButton("Connect", body);
    connect_btn_->setMinimumWidth(92);
    connect_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    conn_row->addWidget(connect_btn_);

    conn_status_label_ = new QLabel("Disconnected", body);
    conn_status_label_->setStyleSheet("color: #94a3b8; font-weight: bold;");
    conn_row->addWidget(conn_status_label_);

    live_info_label_ = new QLabel("", body);
    live_info_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    live_info_label_->setStyleSheet("color: #cbd5e1; font-family: Consolas, monospace; font-size: 11px;");
    conn_row->addWidget(live_info_label_, 1);
    root->addLayout(conn_row);

    // 2. Панель действий (Hot-Reload, Телепорт, HUD, Быстрый RPG)
    auto* controls_row = new QHBoxLayout();
    controls_row->setSpacing(8);

    // Блок Hot-Reload & Телепорт
    auto* reload_box = new QGroupBox("Hot-Reload & Sync", body);
    auto* reload_lay = new QVBoxLayout(reload_box);
    reload_lay->setContentsMargins(6, 4, 6, 4);
    reload_lay->setSpacing(4);

    auto* chk_row = new QHBoxLayout();
    auto_reload_check_ = new QCheckBox("Auto-reload on Ctrl+S", reload_box);
    auto_reload_check_->setChecked(true);
    in_place_check_ = new QCheckBox("Keep player pos", reload_box);
    in_place_check_->setChecked(true);
    chk_row->addWidget(auto_reload_check_);
    chk_row->addWidget(in_place_check_);
    chk_row->addStretch(1);
    reload_lay->addLayout(chk_row);

    auto* rbtn_grid = new QGridLayout();
    rbtn_grid->setHorizontalSpacing(4);
    rbtn_grid->setVerticalSpacing(4);

    reload_btn_ = new QPushButton("Reload Map", reload_box);
    reload_in_place_btn_ = new QPushButton("Reload In-Place", reload_box);
    tp_to_cam_btn_ = new QPushButton("TP Player -> Cam", reload_box);
    tp_to_cam_btn_->setToolTip("Teleport Quake II player to current Map Viewer camera pose");
    cam_to_player_btn_ = new QPushButton("Cam -> Player", reload_box);
    cam_to_player_btn_->setToolTip("Move Map Viewer camera to current Quake II player pose");

    rbtn_grid->addWidget(reload_btn_, 0, 0);
    rbtn_grid->addWidget(reload_in_place_btn_, 0, 1);
    rbtn_grid->addWidget(tp_to_cam_btn_, 1, 0);
    rbtn_grid->addWidget(cam_to_player_btn_, 1, 1);
    reload_lay->addLayout(rbtn_grid);
    controls_row->addWidget(reload_box, 1);

    // Блок HUD & RPG
    auto* hud_box = new QGroupBox("HUD Profile & Live RPG", body);
    auto* hud_grid = new QGridLayout(hud_box);
    hud_grid->setContentsMargins(6, 4, 6, 4);
    hud_grid->setHorizontalSpacing(4);
    hud_grid->setVerticalSpacing(4);

    hud_combo_ = new QComboBox(hud_box);
    hud_combo_->setEditable(true);
    hud_combo_->setInsertPolicy(QComboBox::NoInsert);
    hud_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    hud_combo_->setMinimumContentsLength(8);
    hud_combo_->addItems({ "default", "strogg", "minimal", "hidden" });
    hud_combo_->setToolTip("Built-in HUD profiles or custom <mod>/hud/<name>.hud.json");

    apply_hud_btn_ = new QPushButton("Apply", hud_box);
    add_stroyent_btn_ = new QPushButton("+25 Stroyent", hud_box);
    add_stroyent_btn_->setToolTip("Adds 25 to var:stroyent (visible on Strogg HUD)");

    hud_grid->addWidget(new QLabel("HUD:", hud_box), 0, 0);
    hud_grid->addWidget(hud_combo_, 0, 1);
    hud_grid->addWidget(apply_hud_btn_, 0, 2);
    hud_grid->addWidget(add_stroyent_btn_, 0, 3);

    talk_combo_ = new QComboBox(hud_box);
    talk_combo_->setEditable(true);
    talk_combo_->setInsertPolicy(QComboBox::NoInsert);
    talk_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    talk_combo_->setMinimumContentsLength(8);

    talk_btn_ = new QPushButton("Open", hud_box);
    rpg_status_btn_ = new QPushButton("RPG Status", hud_box);

    hud_grid->addWidget(new QLabel("Talk:", hud_box), 1, 0);
    hud_grid->addWidget(talk_combo_, 1, 1);
    hud_grid->addWidget(talk_btn_, 1, 2);
    hud_grid->addWidget(rpg_status_btn_, 1, 3);
    hud_grid->setColumnStretch(1, 1);

    controls_row->addWidget(hud_box, 1);
    root->addLayout(controls_row);

    // 3. Живая консоль и лог ответов
    console_log_ = new QPlainTextEdit(body);
    console_log_->setReadOnly(true);
    console_log_->setMaximumBlockCount(300);
    console_log_->setMinimumHeight(72);
    console_log_->setStyleSheet("font-family: Consolas, monospace; font-size: 11px;");
    root->addWidget(console_log_, 1);

    auto* cmd_row = new QHBoxLayout();
    cmd_edit_ = new QLineEdit(body);
    cmd_edit_->setPlaceholderText(
        "Console or protocol cmd (e.g. noclip | god | HUD strogg | RPG setflag power 1 | STATUS)...");
    cmd_row->addWidget(cmd_edit_, 1);

    send_btn_ = new QPushButton("Send", body);
    auto* clear_btn = new QPushButton("Clear", body);
    cmd_row->addWidget(send_btn_);
    cmd_row->addWidget(clear_btn);
    root->addLayout(cmd_row);

    setWidget(body);

    // Сигналы
    connect(connect_btn_, &QPushButton::clicked, this, &DebugBridgeDock::OnToggleConnect);
    connect(host_edit_, &QLineEdit::returnPressed, this, &DebugBridgeDock::OnToggleConnect);
    connect(reload_btn_, &QPushButton::clicked, this, [this]() {
        SendTracked("RELOAD", RequestTag::ConsoleLog);
    });
    connect(reload_in_place_btn_, &QPushButton::clicked, this, [this]() {
        SendTracked("RELOAD_IN_PLACE", RequestTag::ConsoleLog);
    });
    connect(tp_to_cam_btn_, &QPushButton::clicked,
            this, &DebugBridgeDock::teleportPlayerToCameraRequested);
    connect(cam_to_player_btn_, &QPushButton::clicked, this, [this]() {
        SendTracked("GET_POS", RequestTag::GetPosForCamera, false);
    });
    connect(apply_hud_btn_, &QPushButton::clicked, this, &DebugBridgeDock::OnApplyHudProfile);
    if (auto* le = hud_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, &DebugBridgeDock::OnApplyHudProfile);
    }
    connect(talk_btn_, &QPushButton::clicked, this, &DebugBridgeDock::OnOpenDialogueInGame);
    if (auto* le = talk_combo_->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, &DebugBridgeDock::OnOpenDialogueInGame);
    }
    connect(add_stroyent_btn_, &QPushButton::clicked, this, [this]() {
        SendTracked("RPG addvar stroyent 25", RequestTag::ConsoleLog);
    });
    connect(rpg_status_btn_, &QPushButton::clicked, this, [this]() {
        SendTracked("RPG status", RequestTag::ConsoleLog);
    });
    connect(send_btn_, &QPushButton::clicked, this, &DebugBridgeDock::OnSendConsoleInput);
    connect(cmd_edit_, &QLineEdit::returnPressed, this, &DebugBridgeDock::OnSendConsoleInput);
    connect(clear_btn, &QPushButton::clicked, console_log_, &QPlainTextEdit::clear);
}

void DebugBridgeDock::Configure(const std::string& host, int port, bool auto_hot_reload) {
    if (!host.empty()) {
        host_edit_->setText(QString::fromStdString(host));
    }
    if (port >= 1 && port <= 65535) {
        port_spin_->setValue(port);
    }
    auto_reload_check_->setChecked(auto_hot_reload);
}

void DebugBridgeDock::SetAvailableDialogues(const std::vector<std::string>& dialogue_ids) {
    const QString prev = talk_combo_->currentText();
    QSignalBlocker b(talk_combo_);
    talk_combo_->clear();
    for (const auto& id : dialogue_ids) {
        talk_combo_->addItem(QString::fromStdString(id));
    }
    if (!prev.isEmpty()) {
        talk_combo_->setCurrentText(prev);
    }
}

std::string DebugBridgeDock::Host() const {
    return host_edit_->text().trimmed().toStdString();
}

int DebugBridgeDock::Port() const noexcept {
    return port_spin_->value();
}

bool DebugBridgeDock::AutoHotReloadEnabled() const noexcept {
    return auto_reload_check_->isChecked();
}

void DebugBridgeDock::TriggerHotReload(const QString& reason) {
    if (!client_.IsConnected() || !auto_reload_check_->isChecked()) {
        return;
    }
    const QString cmd = in_place_check_->isChecked() ? QString("RELOAD_IN_PLACE") : QString("RELOAD");
    AppendLog(QString("[Auto-Reload] %1 -> %2").arg(reason, cmd));
    SendTracked(cmd, RequestTag::ConsoleLog, false);
}

void DebugBridgeDock::TeleportPlayerTo(float x, float y, float z, float yaw_deg, float pitch_deg) {
    if (!client_.IsConnected()) {
        return;
    }
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss.setf(std::ios::fixed);
    oss.precision(1);
    oss << "TP " << x << ' ' << y << ' ' << z << ' ' << yaw_deg << ' ' << pitch_deg;
    SendTracked(QString::fromStdString(oss.str()), RequestTag::ConsoleLog);
}

void DebugBridgeDock::AppendLog(const QString& text) {
    console_log_->appendPlainText(
        QString("[%1] %2").arg(QTime::currentTime().toString("HH:mm:ss"), text));
}

void DebugBridgeDock::SendTracked(const QString& raw_cmd, RequestTag tag, bool echo_in_log) {
    if (!client_.IsConnected()) {
        return;
    }
    if (echo_in_log) {
        AppendLog("> " + raw_cmd);
    }
    if (client_.SendCommand(raw_cmd)) {
        pending_tags_.push_back(tag);
    }
}

void DebugBridgeDock::UpdateUiState() {
    const bool conn = client_.IsConnected();
    const bool trying = client_.IsConnecting();

    host_edit_->setEnabled(!conn && !trying);
    port_spin_->setEnabled(!conn && !trying);

    if (conn) {
        connect_btn_->setText("Disconnect");
        conn_status_label_->setText("Connected");
        conn_status_label_->setStyleSheet("color: #4ade80; font-weight: bold;");
    } else if (trying) {
        connect_btn_->setText("Cancel");
        conn_status_label_->setText("Connecting...");
        conn_status_label_->setStyleSheet("color: #fbbf24; font-weight: bold;");
    } else {
        connect_btn_->setText("Connect");
        conn_status_label_->setText("Disconnected");
        conn_status_label_->setStyleSheet("color: #94a3b8; font-weight: bold;");
        live_info_label_->clear();
    }

    reload_btn_->setEnabled(conn);
    reload_in_place_btn_->setEnabled(conn);
    tp_to_cam_btn_->setEnabled(conn);
    cam_to_player_btn_->setEnabled(conn);
    apply_hud_btn_->setEnabled(conn);
    talk_btn_->setEnabled(conn);
    add_stroyent_btn_->setEnabled(conn);
    rpg_status_btn_->setEnabled(conn);
    cmd_edit_->setEnabled(conn);
    send_btn_->setEnabled(conn);
}

void DebugBridgeDock::OnToggleConnect() {
    if (client_.IsConnected() || client_.IsConnecting()) {
        status_timer_.stop();
        pending_tags_.clear();
        client_.Disconnect("Disconnected by user.");
        UpdateUiState();
        return;
    }

    pending_tags_.clear();
    client_.ConnectTo(Host(), static_cast<std::uint16_t>(Port()));
    UpdateUiState();
}

void DebugBridgeDock::OnSendConsoleInput() {
    const QString text = cmd_edit_->text().trimmed();
    if (text.isEmpty() || !client_.IsConnected()) {
        return;
    }
    cmd_edit_->clear();
    const QString wire = IsRawProtocolCommand(text) ? text : ("CMD " + text);
    SendTracked(wire, RequestTag::ConsoleLog);
}

void DebugBridgeDock::OnApplyHudProfile() {
    const QString profile = hud_combo_->currentText().trimmed();
    if (profile.isEmpty() || !client_.IsConnected()) {
        return;
    }
    SendTracked("HUD " + profile, RequestTag::ConsoleLog);
}

void DebugBridgeDock::OnOpenDialogueInGame() {
    const QString dlg_id = talk_combo_->currentText().trimmed();
    if (dlg_id.isEmpty() || !client_.IsConnected()) {
        return;
    }
    SendTracked("TALK " + dlg_id, RequestTag::ConsoleLog);
}

void DebugBridgeDock::OnSocketConnected() {
    AppendLog(QString("Connected to Quake II at %1:%2")
                  .arg(QString::fromStdString(client_.Host()))
                  .arg(client_.Port()));
    emit statusMessageRequested("Connected to Quake II debug socket.", 3500);
    UpdateUiState();
    SendTracked("STATUS", RequestTag::SilentStatusPoll, false);
    status_timer_.start();
}

void DebugBridgeDock::OnSocketDisconnected(const QString& reason) {
    status_timer_.stop();
    pending_tags_.clear();
    if (!reason.isEmpty()) {
        AppendLog("Disconnected: " + reason);
    }
    UpdateUiState();
}

void DebugBridgeDock::HandleStatusJsonReply(const QString& json_text) {
    const auto j = nlohmann::json::parse(json_text.toStdString(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return;
    }

    const std::string map = j.value("map", std::string{});
    const std::string hud = j.value("hud", std::string("default"));
    const int edicts = j.value("edicts", 0);
    const int npcs = j.value("npcs", 0);

    QString summary = QString("Map: %1 | HUD: %2 | Edicts: %3 | NPCs: %4")
                          .arg(QString::fromStdString(map.empty() ? "-" : map))
                          .arg(QString::fromStdString(hud))
                          .arg(edicts)
                          .arg(npcs);

    if (j.contains("player") && j["player"].is_object()) {
        const auto& pl = j["player"];
        summary += QString(" | HP: %1 | Pos: (%2, %3, %4)")
                       .arg(pl.value("hp", 0))
                       .arg(pl.value("x", 0.0), 0, 'f', 0)
                       .arg(pl.value("y", 0.0), 0, 'f', 0)
                       .arg(pl.value("z", 0.0), 0, 'f', 0);
    }
    live_info_label_->setText(summary);

    if (!hud.empty() && !hud_combo_->hasFocus()) {
        QSignalBlocker b(hud_combo_);
        hud_combo_->setCurrentText(QString::fromStdString(hud));
    }
}

void DebugBridgeDock::OnSocketLine(const QString& line) {
    RequestTag tag = RequestTag::ConsoleLog;
    if (!pending_tags_.empty()) {
        tag = pending_tags_.front();
        pending_tags_.pop_front();
    }

    if (tag == RequestTag::SilentStatusPoll) {
        if (line.startsWith("OK {")) {
            HandleStatusJsonReply(line.mid(3));
        }
        return;
    }

    if (tag == RequestTag::GetPosForCamera) {
        if (line.startsWith("OK ")) {
            std::istringstream iss(line.mid(3).toStdString());
            iss.imbue(std::locale::classic());
            float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f;
            if (iss >> x >> y >> z >> yaw >> pitch) {
                emit moveCameraToPlayerRequested(x, y, z, yaw, pitch);
                AppendLog(QString("Synced camera to player (%1, %2, %3)")
                              .arg(x, 0, 'f', 0).arg(y, 0, 'f', 0).arg(z, 0, 'f', 0));
                return;
            }
        }
        AppendLog("< " + line);
        return;
    }

    AppendLog("< " + line);
}

} // namespace dequake::app

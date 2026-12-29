#include "SoundBrowserDock.hpp"
#include "panels/ResourceStatusStyle.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <unordered_set>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
}

std::filesystem::path Utf8ToPath(std::string_view utf8) {
    if (utf8.empty()) return {};
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

} // namespace

SoundBrowserDock::SoundBrowserDock(QWidget* parent)
    : QDockWidget("Sound Browser (VFS)", parent) {
    setObjectName("SoundBrowserDock");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    BuildUi();
}

SoundBrowserDock::~SoundBrowserDock() {
    player_.Stop();
}

void SoundBrowserDock::BuildUi() {
    auto* body = new QWidget(this);
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    auto* filter_row = new QHBoxLayout();
    filter_row->setSpacing(4);
    source_combo_ = new QComboBox(body);
    source_combo_->addItem("All Sources", QString{});
    filter_row->addWidget(source_combo_, 2);

    ext_combo_ = new QComboBox(body);
    ext_combo_->addItem("WAV + OGG", QString{});
    ext_combo_->addItem(".wav", QString(".wav"));
    ext_combo_->addItem(".ogg", QString(".ogg"));
    filter_row->addWidget(ext_combo_, 1);
    lay->addLayout(filter_row);

    sound_browser_ = new ResourceBrowserWidget(body);
    ResourceBrowserCapabilities caps;
    caps.allow_reveal_in_explorer = true;
    caps.show_source_badge = true;
    caps.file_noun = "Sound";
    caps.count_prefix = "Sounds";
    sound_browser_->SetCapabilities(caps);
    sound_browser_->SetFilterPlaceholder("Filter sounds (e.g. talk, voice, door, alarm)...");
    lay->addWidget(sound_browser_, 1);

    details_label_ = new QLabel("Select a sound to inspect / preview", body);
    details_label_->setWordWrap(true);
    details_label_->setStyleSheet("color: #cbd5e1; font-size: 11px;");
    lay->addWidget(details_label_);

    auto* play_row = new QHBoxLayout();
    play_btn_ = new QPushButton("Play", body);
    stop_btn_ = new QPushButton("Stop", body);
    copy_path_btn_ = new QPushButton("Copy Path", body);
    copy_mod_btn_ = new QPushButton("Copy to Mod", body);
    copy_mod_btn_->setToolTip("Extract selected sound from VFS archive into <workspace_output_dir>/sound/...");
    play_row->addWidget(play_btn_);
    play_row->addWidget(stop_btn_);
    play_row->addWidget(copy_path_btn_);
    play_row->addWidget(copy_mod_btn_);
    lay->addLayout(play_row);

    auto* assign_row = new QHBoxLayout();
    assign_dlg_btn_ = new QPushButton("-> Dialogue Node", body);
    assign_dlg_btn_->setToolTip("Set selected sound on current Dialogue Editor node (auto-copies external archive sounds)");
    assign_ent_btn_ = new QPushButton("-> Map Entity (noise)", body);
    assign_ent_btn_->setToolTip("Set 'noise' property on selected Map Viewer entity (e.g. target_speaker)");
    assign_row->addWidget(assign_dlg_btn_, 1);
    assign_row->addWidget(assign_ent_btn_, 1);
    lay->addLayout(assign_row);

    setWidget(body);

    connect(source_combo_, &QComboBox::currentIndexChanged, this, &SoundBrowserDock::PopulateList);
    connect(ext_combo_, &QComboBox::currentIndexChanged, this, &SoundBrowserDock::PopulateList);

    connect(sound_browser_, &ResourceBrowserWidget::selectionChanged,
            this, [this](const QString&, bool) { UpdateSelectionInfo(); });
    connect(sound_browser_, &ResourceBrowserWidget::itemActivated,
            this, [this](const QString& vpath) { PlayPath(vpath.toStdString()); });
    connect(sound_browser_, &ResourceBrowserWidget::diskResourceDeleted,
            this, [this](const QString& id, const QString& disk_path, bool is_folder) {
                StopPlayback();
                emit workspaceResourceDeleted(id, disk_path, is_folder);
            });
    connect(sound_browser_, &ResourceBrowserWidget::customContextMenuRequested,
            this, [this](QMenu* menu, const QString& id, bool is_folder, bool is_empty) {
                if (is_empty || is_folder || id.isEmpty()) return;
                const std::string vpath = id.toStdString();
                menu->addSeparator();

                QAction* play_act = menu->addAction("Play Preview");
                connect(play_act, &QAction::triggered, this, [this, vpath]() { PlayPath(vpath); });

                QAction* copy_key_act = menu->addAction("Copy Q2 Sound Key");
                connect(copy_key_act, &QAction::triggered, this, [this, vpath]() { CopyPathKey(vpath); });

                QAction* copy_mod_act = menu->addAction("Copy to Mod (sound/)");
                connect(copy_mod_act, &QAction::triggered, this, [this, vpath]() { CopyPathToMod(vpath); });

                menu->addSeparator();
                QAction* dlg_act = menu->addAction("Assign to Dialogue Node");
                connect(dlg_act, &QAction::triggered, this, [this, vpath]() { EmitAssignDialogueFor(vpath); });

                QAction* ent_act = menu->addAction("Assign to Map Entity (noise)");
                connect(ent_act, &QAction::triggered, this, [this, vpath]() { EmitAssignEntityFor(vpath); });
            });

    connect(play_btn_, &QPushButton::clicked, this, &SoundBrowserDock::PlaySelected);
    connect(stop_btn_, &QPushButton::clicked, this, &SoundBrowserDock::StopPlayback);
    connect(copy_path_btn_, &QPushButton::clicked, this, &SoundBrowserDock::CopySelectedPath);
    connect(copy_mod_btn_, &QPushButton::clicked, this, &SoundBrowserDock::CopySelectedToMod);
    connect(assign_dlg_btn_, &QPushButton::clicked, this, &SoundBrowserDock::EmitAssignDialogue);
    connect(assign_ent_btn_, &QPushButton::clicked, this, &SoundBrowserDock::EmitAssignEntity);

    UpdateSelectionInfo();
}

void SoundBrowserDock::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    player_.Stop();
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    if (sound_browser_) {
        sound_browser_->SetActiveId({});
    }
    RefreshCatalog();
}

void SoundBrowserDock::RefreshCatalog() {
    all_sounds_.clear();

    std::set<std::string> sources;
    if (vfs_) {
        std::unordered_set<std::string> seen;
        for (const auto ext : { std::string_view(".wav"), std::string_view(".ogg") }) {
            for (auto& e : vfs_->FindByExtension(ext)) {
                if (seen.insert(e.virtual_path).second) {
                    sources.insert(e.source_id);
                    all_sounds_.push_back(std::move(e));
                }
            }
        }
        std::sort(all_sounds_.begin(), all_sounds_.end(),
                  [](const vfs::FileEntry& a, const vfs::FileEntry& b) {
                      return a.virtual_path < b.virtual_path;
                  });
    }

    {
        QSignalBlocker b(source_combo_);
        const QString prev = source_combo_->currentData().toString();
        source_combo_->clear();
        source_combo_->addItem("All Sources", QString{});
        for (const auto& s : sources) {
            const QString q = QString::fromStdString(s);
            source_combo_->addItem(q, q);
        }
        const int idx = source_combo_->findData(prev);
        source_combo_->setCurrentIndex(idx >= 0 ? idx : 0);
    }

    PopulateList();
}

void SoundBrowserDock::StopPlayback() {
    player_.Stop();
    if (sound_browser_) {
        sound_browser_->SetActiveId({});
    }
}

std::string SoundBrowserDock::ToQuake2SoundKey(
    const vfs::VirtualFileSystem* vfs,
    std::string_view vpath) {
    std::string norm = util::NormalizeVirtualPath(vpath);
    std::string_view rel = norm;
    if (vfs) {
        const std::string pref = vfs->FindMountPrefix(norm);
        if (!pref.empty() && rel.starts_with(pref)) {
            rel.remove_prefix(pref.size());
        }
    }
    if (rel.starts_with("sound/")) {
        rel.remove_prefix(6U);
    }
    return std::string(rel);
}

void SoundBrowserDock::PopulateList() {
    if (!sound_browser_) return;

    const std::string src_filter = source_combo_->currentData().toString().toStdString();
    const std::string ext_filter = ext_combo_->currentData().toString().toStdString();
    const std::filesystem::path ws_root = workspace_output_dir_.empty()
                                              ? (std::filesystem::current_path() / "overrides")
                                              : workspace_output_dir_;

    std::vector<ResourceBrowserItem> items;
    items.reserve(all_sounds_.size());

    for (const auto& e : all_sounds_) {
        if (!src_filter.empty() && e.source_id != src_filter) {
            continue;
        }
        if (!ext_filter.empty() && !util::ToLowerAscii(e.virtual_path).ends_with(ext_filter)) {
            continue;
        }

        ResourceBrowserItem item;
        item.id = e.virtual_path;
        item.tree_path = e.virtual_path;
        item.source_badge = e.source_id;
        item.editable = false;

        const std::string q2_key = ToQuake2SoundKey(vfs_, e.virtual_path);
        item.tooltip = "Q2 Key: " + q2_key + "\nVFS: " + e.virtual_path + "\nSource: " + e.source_id;

        const auto local_exact = ws_root / Utf8ToPath(e.virtual_path);
        if (util::IsExistingRegularFile(local_exact)) {
            item.disk_path = local_exact;
        } else {
            const auto local_mod = ws_root / "sound" / Utf8ToPath(q2_key);
            if (util::IsExistingRegularFile(local_mod)) {
                item.disk_path = local_mod;
            }
        }

        ResourceModState st = ResourceStatusStyle::DetectVfsState(vfs_, e.virtual_path, e.source_id, false);
        if (st == ResourceModState::Original && !item.disk_path.empty()) {
            st = ResourceModState::ModOverride;
        }
        item.mod_state = st;

        items.push_back(std::move(item));
    }

    sound_browser_->SetResources(std::move(items));
    UpdateSelectionInfo();
}

std::string SoundBrowserDock::SelectedVirtualPath() const {
    return sound_browser_ ? sound_browser_->SelectedItemId() : std::string{};
}

void SoundBrowserDock::UpdateSelectionInfo() {
    const std::string vpath = SelectedVirtualPath();
    const bool has_sel = !vpath.empty() && vfs_ != nullptr;

    play_btn_->setEnabled(has_sel);
    copy_path_btn_->setEnabled(has_sel);
    copy_mod_btn_->setEnabled(has_sel);
    assign_dlg_btn_->setEnabled(has_sel);
    assign_ent_btn_->setEnabled(has_sel);

    if (!has_sel) {
        details_label_->setText("Select a sound to inspect / preview");
        return;
    }

    const std::string q2_key = ToQuake2SoundKey(vfs_, vpath);
    const std::filesystem::path ws_root = workspace_output_dir_.empty()
                                              ? (std::filesystem::current_path() / "overrides")
                                              : workspace_output_dir_;

    ResourceModState mod_state = ResourceStatusStyle::DetectVfsState(vfs_, vpath, {}, false);
    if (mod_state == ResourceModState::Original &&
        (util::IsExistingRegularFile(ws_root / Utf8ToPath(vpath)) ||
         util::IsExistingRegularFile(ws_root / "sound" / Utf8ToPath(q2_key)))) {
        mod_state = ResourceModState::ModOverride;
    }

    QString info = QString("Q2 Key: <b>%1</b>").arg(QString::fromStdString(q2_key).toHtmlEscaped());
    if (mod_state != ResourceModState::Original) {
        info += "  " + ResourceStatusStyle::HtmlBadge(mod_state);
    }

    if (util::ToLowerAscii(vpath).ends_with(".wav")) {
        if (const auto bytes = vfs_->ReadBytes(vpath)) {
            if (const auto wav = SoundPreviewPlayer::InspectWav(*bytes)) {
                info += QString("  |  %1 Hz, %2 ch, %3-bit, %4 s")
                .arg(wav->sample_rate)
                    .arg(wav->channels)
                    .arg(wav->bits_per_sample)
                    .arg(wav->duration_sec, 0, 'f', 2);
            }
        }
    } else {
        info += "  |  OGG (Quake II requires .wav)";
    }

    details_label_->setText(info);
}

void SoundBrowserDock::PlayPath(const std::string& vpath) {
    if (!vfs_ || vpath.empty()) return;

    std::string err;
    if (!player_.PlayFromVfs(*vfs_, vpath, &err)) {
        emit statusMessageRequested(QString::fromStdString(err), 4000);
    } else {
        sound_browser_->SetActiveId(vpath);
        emit statusMessageRequested("Playing: " + QString::fromStdString(vpath), 2500);
    }
}

void SoundBrowserDock::PlaySelected() {
    PlayPath(SelectedVirtualPath());
}

void SoundBrowserDock::CopyPathKey(const std::string& vpath) {
    if (vpath.empty()) return;
    const QString key = QString::fromStdString(ToQuake2SoundKey(vfs_, vpath));
    if (auto* cb = QApplication::clipboard()) {
        cb->setText(key);
    }
    emit statusMessageRequested("Copied sound path: " + key, 3000);
}

void SoundBrowserDock::CopySelectedPath() {
    CopyPathKey(SelectedVirtualPath());
}

void SoundBrowserDock::CopyPathToMod(const std::string& vpath) {
    if (!vfs_ || vpath.empty()) return;

    const auto bytes = vfs_->ReadBytes(vpath);
    if (!bytes || bytes->empty()) {
        QMessageBox::warning(this, "Copy Sound Failed", "Could not read sound bytes from VFS.");
        return;
    }

    const std::string q2_key = ToQuake2SoundKey(vfs_, vpath);
    const std::filesystem::path out_root = workspace_output_dir_.empty()
                                               ? (std::filesystem::current_path() / "overrides")
                                               : workspace_output_dir_;
    const std::filesystem::path dst = out_root / "sound" / Utf8ToPath(q2_key);

    std::error_code ec;
    std::filesystem::create_directories(dst.parent_path(), ec);
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        QMessageBox::warning(this, "Copy Sound Failed", "Cannot write: " + PathToQString(dst));
        return;
    }
    out.write(reinterpret_cast<const char*>(bytes->data()),
              static_cast<std::streamsize>(bytes->size()));
    out.close();

    PopulateList();
    emit statusMessageRequested("Copied sound to mod: " + PathToQString(dst), 4500);
}

void SoundBrowserDock::CopySelectedToMod() {
    CopyPathToMod(SelectedVirtualPath());
}

void SoundBrowserDock::EmitAssignDialogueFor(const std::string& vpath) {
    if (vpath.empty()) return;

    // Если звук из внешнего архива (q3/, rtcw/, q4/), автоматически копируем его в sound/ мода,
    // чтобы Quake II гарантированно нашёл этот .wav при воспроизведении
    if (vfs_ && !vfs_->FindMountPrefix(vpath).empty()) {
        CopyPathToMod(vpath);
    }
    emit assignToDialogueNodeRequested(QString::fromStdString(ToQuake2SoundKey(vfs_, vpath)));
}

void SoundBrowserDock::EmitAssignDialogue() {
    EmitAssignDialogueFor(SelectedVirtualPath());
}

void SoundBrowserDock::EmitAssignEntityFor(const std::string& vpath) {
    if (vpath.empty()) return;

    if (vfs_ && !vfs_->FindMountPrefix(vpath).empty()) {
        CopyPathToMod(vpath);
    }
    emit assignToSelectedEntityRequested(QString::fromStdString(ToQuake2SoundKey(vfs_, vpath)));
}

void SoundBrowserDock::EmitAssignEntity() {
    EmitAssignEntityFor(SelectedVirtualPath());
}

} // namespace dequake::app

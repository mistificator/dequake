#include "SoundBrowserDock.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <unordered_set>

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>

namespace dequake::app {

namespace {

QString PathToQString(const std::filesystem::path& p) {
    return QString::fromStdU16String(p.u16string());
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
    source_combo_ = new QComboBox(body);
    source_combo_->addItem("All Sources", QString{});
    filter_row->addWidget(source_combo_, 2);

    ext_combo_ = new QComboBox(body);
    ext_combo_->addItem("WAV + OGG", QString{});
    ext_combo_->addItem(".wav", QString(".wav"));
    ext_combo_->addItem(".ogg", QString(".ogg"));
    filter_row->addWidget(ext_combo_, 1);
    lay->addLayout(filter_row);

    filter_edit_ = new QLineEdit(body);
    filter_edit_->setPlaceholderText("Filter sounds (e.g. talk, voice, door, alarm)...");
    filter_edit_->setClearButtonEnabled(true);
    lay->addWidget(filter_edit_);

    count_label_ = new QLabel("Sounds: 0", body);
    count_label_->setStyleSheet("color: #9aa4b2; font-size: 11px;");
    lay->addWidget(count_label_);

    sound_list_ = new QListWidget(body);
    sound_list_->setToolTip("Double-click to preview .wav sound directly from VFS");
    lay->addWidget(sound_list_, 1);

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
    connect(filter_edit_, &QLineEdit::textChanged, this, &SoundBrowserDock::PopulateList);
    connect(sound_list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem*, QListWidgetItem*) {
        UpdateSelectionInfo();
    });
    connect(sound_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        PlaySelected();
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
    QSignalBlocker b(sound_list_);
    sound_list_->clear();

    const QString src_filter = source_combo_->currentData().toString();
    const QString ext_filter = ext_combo_->currentData().toString();
    const QString needle = filter_edit_->text().trimmed();

    constexpr int kMaxShown = 1500;
    int matched = 0;
    int shown = 0;

    for (const auto& e : all_sounds_) {
        if (!src_filter.isEmpty() && e.source_id != src_filter.toStdString()) {
            continue;
        }
        if (!ext_filter.isEmpty() &&
            !util::ToLowerAscii(e.virtual_path).ends_with(ext_filter.toStdString())) {
            continue;
        }
        const QString qpath = QString::fromStdString(e.virtual_path);
        if (!needle.isEmpty() && !qpath.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        ++matched;
        if (shown < kMaxShown) {
            auto* item = new QListWidgetItem(
                QString("%1  [%2]").arg(qpath, QString::fromStdString(e.source_id)),
                sound_list_);
            item->setData(Qt::UserRole, qpath);
            ++shown;
        }
    }

    if (matched > kMaxShown) {
        count_label_->setText(
            QString("Sounds: %1 shown of %2 matched (%3 total — refine filter)")
                .arg(shown).arg(matched).arg(all_sounds_.size()));
    } else {
        count_label_->setText(QString("Sounds: %1 / %2").arg(matched).arg(all_sounds_.size()));
    }
    UpdateSelectionInfo();
}

std::string SoundBrowserDock::SelectedVirtualPath() const {
    if (const QListWidgetItem* item = sound_list_->currentItem()) {
        return item->data(Qt::UserRole).toString().toStdString();
    }
    return {};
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
    QString info = QString("Q2 Key: %1").arg(QString::fromStdString(q2_key));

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

void SoundBrowserDock::PlaySelected() {
    if (!vfs_) return;
    const std::string vpath = SelectedVirtualPath();
    if (vpath.empty()) return;

    std::string err;
    if (!player_.PlayFromVfs(*vfs_, vpath, &err)) {
        emit statusMessageRequested(QString::fromStdString(err), 4000);
    } else {
        emit statusMessageRequested("Playing: " + QString::fromStdString(vpath), 2500);
    }
}

void SoundBrowserDock::CopySelectedPath() {
    const std::string vpath = SelectedVirtualPath();
    if (vpath.empty()) return;
    const QString key = QString::fromStdString(ToQuake2SoundKey(vfs_, vpath));
    if (auto* cb = QApplication::clipboard()) {
        cb->setText(key);
    }
    emit statusMessageRequested("Copied sound path: " + key, 3000);
}

void SoundBrowserDock::CopySelectedToMod() {
    if (!vfs_) return;
    const std::string vpath = SelectedVirtualPath();
    if (vpath.empty()) return;

    const auto bytes = vfs_->ReadBytes(vpath);
    if (!bytes || bytes->empty()) {
        QMessageBox::warning(this, "Copy Sound Failed", "Could not read sound bytes from VFS.");
        return;
    }

    const std::string q2_key = ToQuake2SoundKey(vfs_, vpath);
    const std::filesystem::path out_root = workspace_output_dir_.empty()
        ? (std::filesystem::current_path() / "overrides")
        : workspace_output_dir_;
    const std::filesystem::path dst = out_root / "sound" / std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(q2_key.data()), q2_key.size()));

    std::error_code ec;
    std::filesystem::create_directories(dst.parent_path(), ec);
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        QMessageBox::warning(this, "Copy Sound Failed", "Cannot write: " + PathToQString(dst));
        return;
    }
    out.write(reinterpret_cast<const char*>(bytes->data()),
              static_cast<std::streamsize>(bytes->size()));
    emit statusMessageRequested("Copied sound to mod: " + PathToQString(dst), 4500);
}

void SoundBrowserDock::EmitAssignDialogue() {
    const std::string vpath = SelectedVirtualPath();
    if (vpath.empty()) return;

    // Если звук из внешнего архива (q3/, rtcw/, q4/), автоматически копируем его в sound/ мода,
    // чтобы Quake II гарантированно нашёл этот .wav при воспроизведении
    if (vfs_ && !vfs_->FindMountPrefix(vpath).empty()) {
        CopySelectedToMod();
    }
    emit assignToDialogueNodeRequested(QString::fromStdString(ToQuake2SoundKey(vfs_, vpath)));
}

void SoundBrowserDock::EmitAssignEntity() {
    const std::string vpath = SelectedVirtualPath();
    if (vpath.empty()) return;

    if (vfs_ && !vfs_->FindMountPrefix(vpath).empty()) {
        CopySelectedToMod();
    }
    emit assignToSelectedEntityRequested(QString::fromStdString(ToQuake2SoundKey(vfs_, vpath)));
}

} // namespace dequake::app
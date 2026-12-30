#include "TextureStudioWidget.hpp"
#include "panels/ResourceStatusStyle.hpp"
#include "textures/DdsLoader.hpp"
#include "textures/LiveTextureOverlay.hpp"
#include "textures/PcxLoader.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "textures/WalLoader.hpp"
#include "textures/WalWriter.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <set>

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTextEdit>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>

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

QString ToQString(std::string_view sv) {
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

QString SanitizeFilename(const QString& raw) {
    QString out;
    out.reserve(raw.size());
    for (QChar ch : raw) {
        if (ch.isLetterOrNumber() || ch == '_' || ch == '-') {
            out.append(ch);
        } else if (ch == '/' || ch == '\\' || ch == ' ') {
            out.append('_');
        }
    }
    return out.isEmpty() ? QString("texture") : out;
}

std::string StripImageExt(std::string s) {
    static constexpr std::array<std::string_view, 7> kExts = {
        ".png", ".tga", ".dds", ".jpg", ".jpeg", ".pcx", ".wal"
    };
    for (const auto ext : kExts) {
        if (s.size() > ext.size() && s.ends_with(ext)) {
            s.resize(s.size() - ext.size());
            break;
        }
    }
    return s;
}

std::string CategorizeVfsPath(std::string_view vpath) {
    const std::string low = util::ToLowerAscii(vpath);
    if (low.starts_with("textures/") || low.find("/textures/") != std::string::npos) {
        return "world";
    }
    if (low.starts_with("players/") || low.find("/players/") != std::string::npos ||
        low.starts_with("models/") || low.find("/models/") != std::string::npos) {
        return "model";
    }
    if (low.starts_with("pics/") || low.find("/pics/") != std::string::npos ||
        low.starts_with("env/") || low.find("/env/") != std::string::npos ||
        low.starts_with("gfx/") || low.find("/gfx/") != std::string::npos) {
        return "ui";
    }
    return "other";
}

QString ToolFriendlyName(TextureCanvasTool tool) {
    switch (tool) {
    case TextureCanvasTool::Pan:        return QStringLiteral("Pan (V)");
    case TextureCanvasTool::SelectRect: return QStringLiteral("Select (M)");
    case TextureCanvasTool::Pencil:     return QStringLiteral("Pencil (P)");
    case TextureCanvasTool::Brush:      return QStringLiteral("Brush (B)");
    case TextureCanvasTool::Eraser:     return QStringLiteral("Eraser (E)");
    case TextureCanvasTool::Eyedropper: return QStringLiteral("Picker (I)");
    case TextureCanvasTool::FillBucket: return QStringLiteral("Fill (G)");
    case TextureCanvasTool::CloneStamp: return QStringLiteral("Clone (S)");
    case TextureCanvasTool::Blur:       return QStringLiteral("Blur (R)");
    case TextureCanvasTool::Unsharp:    return QStringLiteral("Unsharp (U)");
    default:                            return QStringLiteral("Tool");
    }
}

} // namespace

TextureStudioWidget::TextureStudioWidget(QWidget* parent)
    : QWidget(parent) {
    live_debounce_timer_ = new QTimer(this);
    live_debounce_timer_->setSingleShot(true);
    live_debounce_timer_->setInterval(60);
    connect(live_debounce_timer_, &QTimer::timeout, this, &TextureStudioWidget::PushLiveOverlayNow);

    ext_watcher_ = new QFileSystemWatcher(this);
    ext_reload_timer_ = new QTimer(this);
    ext_reload_timer_->setSingleShot(true);
    ext_reload_timer_->setInterval(250);
    connect(ext_watcher_, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
        ext_reload_timer_->start();
    });
    connect(ext_reload_timer_, &QTimer::timeout, this, &TextureStudioWidget::OnExternalFileChanged);

    BuildUi();
    SetActiveTool(TextureCanvasTool::Pencil);
    UpdateHeaderInfo();
    UpdateHistoryButtons();
    UpdateUvControlsUi();
}

TextureStudioWidget::~TextureStudioWidget() {
    StopExternalWatch();
    if (ai_process_) {
        ai_process_->kill();
        ai_process_->waitForFinished(1000);
    }
}

void TextureStudioWidget::BuildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // === Верхний тулбар ===
    auto* toolbar = new QToolBar("Texture Studio", this);
    toolbar->setMovable(false);
    root->addWidget(toolbar);

    auto* import_act = toolbar->addAction("Import...");
    import_act->setToolTip("Import image file (.png/.tga/.jpg/.dds/.wal/.pcx) into base layer");
    connect(import_act, &QAction::triggered, this, &TextureStudioWidget::OnImportFromFile);

    auto* export_act = toolbar->addAction("Export...");
    export_act->setToolTip("Export processed texture to disk (.png/.jpg/.wal/.pcx)");
    connect(export_act, &QAction::triggered, this, &TextureStudioWidget::OnExportToFile);

    auto* save_mod_act = toolbar->addAction("Save to Mod");
    save_mod_act->setToolTip("Save override directly into mod workspace (Ctrl+S)");
    connect(save_mod_act, &QAction::triggered, this, &TextureStudioWidget::OnSaveToModOverride);

    toolbar->addSeparator();

    auto* copy_act = toolbar->addAction("Copy");
    copy_act->setToolTip("Copy selection or full texture to clipboard (Ctrl+C)");
    connect(copy_act, &QAction::triggered, this, &TextureStudioWidget::OnCopyToClipboard);

    auto* cut_act = toolbar->addAction("Cut");
    cut_act->setToolTip("Cut selection to clipboard (Ctrl+X)");
    connect(cut_act, &QAction::triggered, this, &TextureStudioWidget::OnCutToClipboard);

    auto* paste_act = toolbar->addAction("Paste");
    paste_act->setToolTip("Paste clipboard image as floating layer (Ctrl+V; Ctrl+Shift+V replaces whole base)");
    connect(paste_act, &QAction::triggered, this, [this]() { OnPasteFromClipboard(false); });

    auto* drag_out_act = toolbar->addAction("Drag Out");
    drag_out_act->setToolTip("Drag current texture or selection into Photoshop / Krita / GIMP / Explorer");
    connect(drag_out_act, &QAction::triggered, this, [this]() {
        if (has_document_) {
            canvas_->StartDragOut(QString::fromStdString(std::string(util::FileStem(mod_rel_stem_))));
        }
    });

    auto* ext_edit_act = toolbar->addAction("Edit Externally");
    ext_edit_act->setToolTip(
        "Open temporary PNG in default external editor and auto-reload on Ctrl+S (also exports _uv.png if UV attached)");
    connect(ext_edit_act, &QAction::triggered, this, &TextureStudioWidget::OnEditExternally);

    toolbar->addSeparator();

    undo_btn_ = new QPushButton("Undo", toolbar);
    undo_btn_->setToolTip("Undo (Ctrl+Z)");
    toolbar->addWidget(undo_btn_);
    connect(undo_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnUndo);

    redo_btn_ = new QPushButton("Redo", toolbar);
    redo_btn_->setToolTip("Redo (Ctrl+Y / Ctrl+Shift+Z)");
    toolbar->addWidget(redo_btn_);
    connect(redo_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnRedo);

    toolbar->addSeparator();

    auto* tile_act = toolbar->addAction("3x3 Tile");
    tile_act->setCheckable(true);
    tile_act->setToolTip("Preview 3x3 tiling to inspect seams");
    connect(tile_act, &QAction::toggled, this, [this](bool c) { canvas_->SetTilingPreview(c); });

    auto* split_act = toolbar->addAction("Before / After");
    split_act->setCheckable(true);
    split_act->setToolTip("Interactive split-wipe comparison between original and processed texture");
    connect(split_act, &QAction::toggled, this, [this](bool c) { canvas_->SetSplitCompare(c); });

    auto* nearest_act = toolbar->addAction("Pixelated");
    nearest_act->setCheckable(true);
    nearest_act->setChecked(true);
    nearest_act->setToolTip("Nearest-neighbor display on canvas (disable for smooth view)");
    connect(nearest_act, &QAction::toggled, this, [this](bool c) { canvas_->SetNearestDisplay(c); });

    toolbar->addWidget(new QLabel(" Ch: ", toolbar));
    channel_combo_ = new QComboBox(toolbar);
    channel_combo_->addItem("RGBA", static_cast<int>(TextureChannelView::Rgba));
    channel_combo_->addItem("RGB", static_cast<int>(TextureChannelView::RgbOpaque));
    channel_combo_->addItem("R", static_cast<int>(TextureChannelView::Red));
    channel_combo_->addItem("G", static_cast<int>(TextureChannelView::Green));
    channel_combo_->addItem("B", static_cast<int>(TextureChannelView::Blue));
    channel_combo_->addItem("Alpha", static_cast<int>(TextureChannelView::Alpha));
    channel_combo_->setMinimumWidth(84);
    toolbar->addWidget(channel_combo_);
    connect(channel_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        canvas_->SetChannelView(static_cast<TextureChannelView>(channel_combo_->currentData().toInt()));
    });

    auto* fit_act = toolbar->addAction("Fit (F)");
    connect(fit_act, &QAction::triggered, this, [this]() { canvas_->FitToView(); });

    auto* z100_act = toolbar->addAction("100%");
    connect(z100_act, &QAction::triggered, this, [this]() { canvas_->ResetZoom100(); });

    toolbar->addSeparator();

    live_badge_btn_ = new QPushButton("Live 3D: ON", toolbar);
    live_badge_btn_->setCheckable(true);
    live_badge_btn_->setChecked(true);
    live_badge_btn_->setToolTip(
        "Immediately push unsaved edits into Model Studio & Map Viewer (in-memory LiveTextureOverlay)");
    live_badge_btn_->setStyleSheet("QPushButton:checked { background: #14532d; color: #bbf7d0; font-weight: bold; }");
    toolbar->addWidget(live_badge_btn_);
    connect(live_badge_btn_, &QPushButton::toggled, this, [this](bool checked) {
        live_preview_enabled_ = checked;
        live_badge_btn_->setText(checked ? "Live 3D: ON" : "Live 3D: OFF");
        if (!has_document_ || active_key_.empty()) return;
        if (checked && dirty_) {
            PushLiveOverlayNow();
        } else if (!checked) {
            if (textures::LiveTextureOverlay::Global().Remove(active_key_)) {
                emit liveTextureChanged(QString::fromStdString(active_key_));
                PopulateCatalog();
            }
        }
    });

    // === Основной сплиттер ===
    auto* splitter = new QSplitter(Qt::Horizontal, this);
    root->addWidget(splitter, 1);

    // --- 1. ЛЕВАЯ ПАНЕЛЬ: Каталог текстур VFS ---
    auto* left_panel = new QWidget(splitter);
    auto* left_lay = new QVBoxLayout(left_panel);
    left_lay->setContentsMargins(6, 6, 6, 6);
    left_lay->setSpacing(4);

    tex_browser_ = new ResourceBrowserWidget(left_panel);
    ResourceBrowserCapabilities caps;
    caps.allow_reveal_in_explorer = true;
    caps.show_source_badge = true;
    caps.file_noun = "Texture";
    caps.count_prefix = "Textures";
    tex_browser_->SetCapabilities(caps);
    tex_browser_->SetFilterPlaceholder("Filter textures (e1u1, grunt, skin...)");

    source_filter_combo_ = new QComboBox(tex_browser_);
    source_filter_combo_->addItem("All Sources", "");
    source_filter_combo_->setMinimumWidth(104);
    tex_browser_->AddTopFilterWidget(source_filter_combo_);

    category_filter_combo_ = new QComboBox(tex_browser_);
    category_filter_combo_->addItem("All", "");
    category_filter_combo_->addItem("World", "world");
    category_filter_combo_->addItem("Models", "model");
    category_filter_combo_->addItem("UI / Pics", "ui");
    category_filter_combo_->addItem("Live Unsaved", "live");
    category_filter_combo_->setMinimumWidth(96);
    tex_browser_->AddCountBarWidget(category_filter_combo_);

    left_lay->addWidget(tex_browser_, 1);

    auto* thumb_row = new QHBoxLayout();
    catalog_thumb_label_ = new QLabel("Preview", left_panel);
    catalog_thumb_label_->setFixedSize(72, 72);
    catalog_thumb_label_->setAlignment(Qt::AlignCenter);
    catalog_thumb_label_->setStyleSheet(
        "QLabel { background: #101318; border: 1px solid #3a4252; color: #7d8797; font-size: 10px; }");
    thumb_row->addWidget(catalog_thumb_label_);

    auto* cat_btns_col = new QVBoxLayout();
    auto* open_sel_btn = new QPushButton("Open Selected", left_panel);
    auto* refresh_cat_btn = new QPushButton("Refresh Catalog", left_panel);
    cat_btns_col->addWidget(open_sel_btn);
    cat_btns_col->addWidget(refresh_cat_btn);
    cat_btns_col->addStretch(1);
    thumb_row->addLayout(cat_btns_col, 1);
    left_lay->addLayout(thumb_row);

    // --- 2. ЦЕНТРАЛЬНАЯ ПАНЕЛЬ: Инфо + Полоса опций + [Вертикальная панель инструментов | Холст] + Статус ---
    auto* center_panel = new QWidget(splitter);
    auto* center_lay = new QVBoxLayout(center_panel);
    center_lay->setContentsMargins(0, 0, 0, 0);
    center_lay->setSpacing(0);

    doc_info_label_ = new QLabel("No texture open", center_panel);
    doc_info_label_->setObjectName("TextureDocInfo");
    doc_info_label_->setStyleSheet(
        "#TextureDocInfo { background: #181c24; color: #cbd5e1; padding: 5px 8px; border-bottom: 1px solid #262e3d; }");
    center_lay->addWidget(doc_info_label_);

    // Двухстрочная контекстная полоса параметров активного инструмента (изолированный стиль по #ObjectName)
    tool_options_bar_ = new QWidget(center_panel);
    tool_options_bar_->setObjectName("ToolOptionsBar");
    tool_options_bar_->setAttribute(Qt::WA_StyledBackground, true);
    tool_options_bar_->setStyleSheet(
        "#ToolOptionsBar { background: #1e2430; border-bottom: 1px solid #2d3748; }");
    auto* opt_vbox = new QVBoxLayout(tool_options_bar_);
    opt_vbox->setContentsMargins(8, 5, 8, 5);
    opt_vbox->setSpacing(4);

    auto* opt_row1 = new QHBoxLayout();
    opt_row1->setContentsMargins(0, 0, 0, 0);
    opt_row1->setSpacing(10);

    tool_mode_label_ = new QLabel("Pencil (P)", tool_options_bar_);
    tool_mode_label_->setStyleSheet("font-weight: bold; color: #38e0d2;");
    tool_mode_label_->setMinimumWidth(92);
    opt_row1->addWidget(tool_mode_label_);

    opt_size_group_ = new QWidget(tool_options_bar_);
    auto* size_lay = new QHBoxLayout(opt_size_group_);
    size_lay->setContentsMargins(0, 0, 0, 0);
    size_lay->setSpacing(4);
    brush_size_spin_ = new QSpinBox(opt_size_group_);
    brush_size_spin_->setRange(1, 128);
    brush_size_spin_->setValue(1);
    brush_size_spin_->setSuffix(" px");
    brush_size_spin_->setMinimumWidth(108);
    brush_size_spin_->setToolTip("Brush / Pencil diameter in pixels ([ / ] to adjust)");
    size_lay->addWidget(new QLabel("Size:", opt_size_group_));
    size_lay->addWidget(brush_size_spin_);
    opt_row1->addWidget(opt_size_group_);

    opt_shape_group_ = new QWidget(tool_options_bar_);
    auto* shape_lay = new QHBoxLayout(opt_shape_group_);
    shape_lay->setContentsMargins(0, 0, 0, 0);
    shape_lay->setSpacing(4);
    brush_shape_combo_ = new QComboBox(opt_shape_group_);
    brush_shape_combo_->addItem("Round", static_cast<int>(textures::BrushShape::Round));
    brush_shape_combo_->addItem("Square", static_cast<int>(textures::BrushShape::Square));
    brush_shape_combo_->addItem("Grunge", static_cast<int>(textures::BrushShape::Grunge));
    brush_shape_combo_->setMinimumWidth(96);
    shape_lay->addWidget(new QLabel("Shape:", opt_shape_group_));
    shape_lay->addWidget(brush_shape_combo_);
    opt_row1->addWidget(opt_shape_group_);

    opt_hardness_group_ = new QWidget(tool_options_bar_);
    auto* hard_lay = new QHBoxLayout(opt_hardness_group_);
    hard_lay->setContentsMargins(0, 0, 0, 0);
    hard_lay->setSpacing(4);
    brush_hardness_spin_ = new QDoubleSpinBox(opt_hardness_group_);
    brush_hardness_spin_->setRange(0.0, 1.0);
    brush_hardness_spin_->setSingleStep(0.1);
    brush_hardness_spin_->setDecimals(2);
    brush_hardness_spin_->setValue(0.85);
    brush_hardness_spin_->setMinimumWidth(94);
    hard_lay->addWidget(new QLabel("Hard:", opt_hardness_group_));
    hard_lay->addWidget(brush_hardness_spin_);
    opt_row1->addWidget(opt_hardness_group_);

    opt_opacity_group_ = new QWidget(tool_options_bar_);
    auto* opac_lay = new QHBoxLayout(opt_opacity_group_);
    opac_lay->setContentsMargins(0, 0, 0, 0);
    opac_lay->setSpacing(4);
    brush_opacity_label_ = new QLabel("Opac:", opt_opacity_group_);
    brush_opacity_spin_ = new QDoubleSpinBox(opt_opacity_group_);
    brush_opacity_spin_->setRange(0.05, 1.0);
    brush_opacity_spin_->setSingleStep(0.1);
    brush_opacity_spin_->setDecimals(2);
    brush_opacity_spin_->setValue(1.0);
    brush_opacity_spin_->setMinimumWidth(94);
    opac_lay->addWidget(brush_opacity_label_);
    opac_lay->addWidget(brush_opacity_spin_);
    opt_row1->addWidget(opt_opacity_group_);

    opt_kernel_group_ = new QWidget(tool_options_bar_);
    auto* kern_lay = new QHBoxLayout(opt_kernel_group_);
    kern_lay->setContentsMargins(0, 0, 0, 0);
    kern_lay->setSpacing(4);
    filter_kernel_combo_ = new QComboBox(opt_kernel_group_);
    filter_kernel_combo_->addItem("3x3", 1);
    filter_kernel_combo_->addItem("5x5", 2);
    filter_kernel_combo_->addItem("7x7", 3);
    filter_kernel_combo_->setCurrentIndex(1);
    filter_kernel_combo_->setMinimumWidth(84);
    filter_kernel_combo_->setToolTip("Gaussian kernel size for Blur / Unsharp brush");
    kern_lay->addWidget(new QLabel("Kernel:", opt_kernel_group_));
    kern_lay->addWidget(filter_kernel_combo_);
    opt_row1->addWidget(opt_kernel_group_);

    opt_fill_group_ = new QWidget(tool_options_bar_);
    auto* fill_lay = new QHBoxLayout(opt_fill_group_);
    fill_lay->setContentsMargins(0, 0, 0, 0);
    fill_lay->setSpacing(6);
    fill_tol_spin_ = new QSpinBox(opt_fill_group_);
    fill_tol_spin_->setRange(0, 255);
    fill_tol_spin_->setValue(20);
    fill_tol_spin_->setMinimumWidth(92);
    fill_contiguous_check_ = new QCheckBox("Contiguous", opt_fill_group_);
    fill_contiguous_check_->setChecked(true);
    fill_contiguous_check_->setToolTip("Uncheck (or hold Shift) to replace matching color across entire canvas");
    fill_lay->addWidget(new QLabel("Tol:", opt_fill_group_));
    fill_lay->addWidget(fill_tol_spin_);
    fill_lay->addWidget(fill_contiguous_check_);
    opt_row1->addWidget(opt_fill_group_);

    opt_row1->addStretch(1);
    opt_vbox->addLayout(opt_row1);

    auto* opt_row2 = new QHBoxLayout();
    opt_row2->setContentsMargins(0, 0, 0, 0);
    opt_row2->setSpacing(12);

    pixel_perfect_check_ = new QCheckBox("Pixel-Perfect", tool_options_bar_);
    pixel_perfect_check_->setChecked(true);
    pixel_perfect_check_->setToolTip("Remove extra L-shaped corner pixels when drawing with 1px Pencil");
    opt_row2->addWidget(pixel_perfect_check_);

    lock_alpha_check_ = new QCheckBox("Lock Alpha", tool_options_bar_);
    lock_alpha_check_->setChecked(false);
    lock_alpha_check_->setToolTip("Preserve existing pixel alpha while painting or blurring RGB");
    opt_row2->addWidget(lock_alpha_check_);

    seamless_paint_check_ = new QCheckBox("Seamless Wrap", tool_options_bar_);
    seamless_paint_check_->setChecked(true);
    seamless_paint_check_->setToolTip("Wrap brush strokes, blur/unsharp, fill and pastes seamlessly across edges");
    opt_row2->addWidget(seamless_paint_check_);

    selection_info_label_ = new QLabel("", tool_options_bar_);
    selection_info_label_->setStyleSheet("color: #93c5fd; font-size: 11px;");
    opt_row2->addWidget(selection_info_label_);
    opt_row2->addStretch(1);
    opt_vbox->addLayout(opt_row2);

    center_lay->addWidget(tool_options_bar_);

    // Автоматическая панель управления плавающим фрагментом (появляется при Ctrl+V или перетаскивании выделения)
    floating_bar_ = new QWidget(center_panel);
    floating_bar_->setObjectName("FloatingFragmentBar");
    floating_bar_->setAttribute(Qt::WA_StyledBackground, true);
    floating_bar_->setStyleSheet(
        "#FloatingFragmentBar { background: #172554; border-bottom: 1px solid #38bdf8; }");
    auto* fl_lay = new QHBoxLayout(floating_bar_);
    fl_lay->setContentsMargins(8, 4, 8, 4);
    fl_lay->setSpacing(6);

    auto* fl_lbl = new QLabel("Floating Fragment:", floating_bar_);
    fl_lbl->setStyleSheet("color: #7dd3fc; font-weight: bold;");
    fl_lay->addWidget(fl_lbl);

    auto* fl_fh_btn = new QPushButton("Flip H", floating_bar_);
    auto* fl_fv_btn = new QPushButton("Flip V", floating_bar_);
    auto* fl_rot_btn = new QPushButton("Rot 90 CW", floating_bar_);
    fl_lay->addWidget(fl_fh_btn);
    fl_lay->addWidget(fl_fv_btn);
    fl_lay->addWidget(fl_rot_btn);

    floating_opacity_spin_ = new QDoubleSpinBox(floating_bar_);
    floating_opacity_spin_->setRange(0.05, 1.0);
    floating_opacity_spin_->setSingleStep(0.1);
    floating_opacity_spin_->setDecimals(2);
    floating_opacity_spin_->setValue(1.0);
    floating_opacity_spin_->setMinimumWidth(94);
    fl_lay->addWidget(new QLabel("Opac:", floating_bar_));
    fl_lay->addWidget(floating_opacity_spin_);

    fl_lay->addStretch(1);
    auto* fl_ok_btn = new QPushButton("Commit (Enter)", floating_bar_);
    fl_ok_btn->setStyleSheet("QPushButton { background: #15803d; color: #f0fdf4; font-weight: bold; padding: 3px 10px; }");
    auto* fl_cancel_btn = new QPushButton("Cancel (Esc)", floating_bar_);
    fl_lay->addWidget(fl_ok_btn);
    fl_lay->addWidget(fl_cancel_btn);
    floating_bar_->setVisible(false);
    center_lay->addWidget(floating_bar_);

    // Рабочая зона: [Вертикальная полоса инструментов | Холст]
    auto* canvas_row = new QHBoxLayout();
    canvas_row->setContentsMargins(0, 0, 0, 0);
    canvas_row->setSpacing(0);

    auto* tool_strip = new QWidget(center_panel);
    tool_strip->setObjectName("ToolStrip");
    tool_strip->setAttribute(Qt::WA_StyledBackground, true);
    tool_strip->setFixedWidth(58);
    tool_strip->setStyleSheet(
        "#ToolStrip { background: #161b24; border-right: 1px solid #2d3748; }"
        "#ToolStrip QToolButton { background: transparent; color: #cbd5e1; border: 1px solid transparent; "
        "                         border-radius: 4px; padding: 4px 2px; font-size: 11px; }"
        "#ToolStrip QToolButton:hover { background: #263042; }"
        "#ToolStrip QToolButton:checked { background: #1e3a5f; color: #38e0d2; border: 1px solid #38bdf8; font-weight: bold; }");
    auto* strip_lay = new QVBoxLayout(tool_strip);
    strip_lay->setContentsMargins(4, 6, 4, 6);
    strip_lay->setSpacing(4);

    tool_btn_group_ = new QButtonGroup(this);
    tool_btn_group_->setExclusive(true);

    struct ToolDef {
        TextureCanvasTool tool;
        const char* label;
        const char* tip;
    };
    static constexpr std::array<ToolDef, 10> kToolDefs = {{
        { TextureCanvasTool::Pan,        "Pan",  "Pan / Navigate (V or hold Space)" },
        { TextureCanvasTool::SelectRect, "Sel",  "Rectangular Selection (M)\nDrag inside to move, Ctrl+Drag to duplicate, Del to clear" },
        { TextureCanvasTool::Pencil,     "Pen",  "Pixel Pencil (P)\nCrisp pixels + Pixel-Perfect mode, Shift+Click for straight line" },
        { TextureCanvasTool::Brush,      "Brsh", "Brush (B)\nRound / Square / Grunge with Hardness & Opacity, Shift+Click for line" },
        { TextureCanvasTool::Eraser,     "Ers",  "Eraser (E)\nErase alpha channel smoothly or crisply" },
        { TextureCanvasTool::Eyedropper, "Pick", "Eyedropper (I or RMB / Alt+LMB anywhere)\nLive 7x7 pixel loupe" },
        { TextureCanvasTool::FillBucket, "Fill", "Fill Bucket (G)\nFlood fill with tolerance (Shift+Click for global color replace)" },
        { TextureCanvasTool::CloneStamp, "Cln",  "Clone Stamp (S)\nAlt+LMB sets source point, then paint to clone" },
        { TextureCanvasTool::Blur,       "Blur", "Blur Brush (R)\nLocal alpha-weighted Gaussian blur (3x3 / 5x5 / 7x7), Shift+Click for line" },
        { TextureCanvasTool::Unsharp,    "Shrp", "Unsharp Mask Brush (U)\nLocal edge sharpening (3x3 / 5x5 / 7x7), Shift+Click for line" }
    }};

    for (std::size_t i = 0; i < kToolDefs.size(); ++i) {
        auto* btn = new QToolButton(tool_strip);
        btn->setText(kToolDefs[i].label);
        btn->setToolTip(kToolDefs[i].tip);
        btn->setCheckable(true);
        btn->setFixedSize(48, 30);
        strip_lay->addWidget(btn);
        tool_btn_group_->addButton(btn, static_cast<int>(kToolDefs[i].tool));
        tool_buttons_[i] = btn;
    }
    strip_lay->addStretch(1);

    canvas_row->addWidget(tool_strip);

    canvas_ = new TextureCanvasWidget(center_panel);
    canvas_row->addWidget(canvas_, 1);
    center_lay->addLayout(canvas_row, 1);

    cursor_info_label_ = new QLabel(
        "V:Pan | M:Select | P:Pencil | B:Brush | E:Eraser | I/RMB:Pick | G:Fill | S:Clone | R:Blur | U:Sharp | [/]:Size",
        center_panel);
    cursor_info_label_->setObjectName("TextureCursorInfo");
    cursor_info_label_->setStyleSheet(
        "#TextureCursorInfo { background: #181c24; color: #94a3b8; padding: 4px 8px; "
        "font-family: Consolas, monospace; font-size: 11px; border-top: 1px solid #262e3d; }");
    center_lay->addWidget(cursor_info_label_);

    // --- 3. ПРАВАЯ ПАНЕЛЬ: Draw & UV | Enhance | AI & Export ---
    right_tabs_ = new QTabWidget(splitter);

    // === Вкладка 1: Draw & Color + Geometry + Model UV ===
    auto* draw_scroll = new QScrollArea(right_tabs_);
    draw_scroll->setWidgetResizable(true);
    auto* draw_widget = new QWidget(draw_scroll);
    auto* draw_lay = new QVBoxLayout(draw_widget);
    draw_lay->setContentsMargins(6, 6, 6, 6);
    draw_lay->setSpacing(8);

    auto* color_group = new QGroupBox("Color & Palette", draw_widget);
    auto* color_lay = new QVBoxLayout(color_group);
    color_lay->setContentsMargins(6, 6, 6, 6);
    color_panel_ = new ColorPalettePanel(color_group);
    color_lay->addWidget(color_panel_);
    draw_lay->addWidget(color_group);

    // Геометрия базового слоя
    auto* geom_group = new QGroupBox("Geometry & Seamless Transforms", draw_widget);
    auto* geom_grid = new QGridLayout(geom_group);
    auto* flip_h_btn = new QPushButton("Flip H", geom_group);
    auto* flip_v_btn = new QPushButton("Flip V", geom_group);
    auto* rot_cw_btn = new QPushButton("Rotate 90 CW", geom_group);
    auto* rot_ccw_btn = new QPushButton("Rotate 90 CCW", geom_group);
    auto* offset_half_btn = new QPushButton("Offset 50% (Seams)", geom_group);
    auto* resize_exact_btn = new QPushButton("Resize Base...", geom_group);
    geom_grid->addWidget(flip_h_btn, 0, 0);
    geom_grid->addWidget(flip_v_btn, 0, 1);
    geom_grid->addWidget(rot_cw_btn, 1, 0);
    geom_grid->addWidget(rot_ccw_btn, 1, 1);
    geom_grid->addWidget(offset_half_btn, 2, 0);
    geom_grid->addWidget(resize_exact_btn, 2, 1);
    draw_lay->addWidget(geom_group);

    // UV-оверлей модели
    auto* uv_group = new QGroupBox("Model UV Overlay & Anchor Vertices", draw_widget);
    auto* uv_form = new QFormLayout(uv_group);

    uv_status_label_ = new QLabel(
        "No model UV attached.\nOpen a texture from Model Studio to see UV anchors.", uv_group);
    uv_status_label_->setWordWrap(true);
    uv_form->addRow(uv_status_label_);

    uv_mesh_check_ = new QCheckBox("Show UV Wireframe", uv_group);
    uv_mesh_check_->setChecked(true);
    uv_verts_check_ = new QCheckBox("Show Anchor Vertices (UV Points)", uv_group);
    uv_verts_check_->setChecked(true);
    uv_form->addRow(uv_mesh_check_);
    uv_form->addRow(uv_verts_check_);

    uv_submesh_combo_ = new QComboBox(uv_group);
    uv_form->addRow("Submesh:", uv_submesh_combo_);

    uv_opacity_slider_ = new QSlider(Qt::Horizontal, uv_group);
    uv_opacity_slider_->setRange(10, 100);
    uv_opacity_slider_->setValue(78);
    uv_form->addRow("UV Opacity:", uv_opacity_slider_);

    auto* uv_btn_row1 = new QHBoxLayout();
    uv_color_btn_ = new QPushButton("UV Color...", uv_group);
    clear_uv_btn_ = new QPushButton("Clear UV", uv_group);
    uv_btn_row1->addWidget(uv_color_btn_);
    uv_btn_row1->addWidget(clear_uv_btn_);
    uv_form->addRow(uv_btn_row1);

    auto* uv_btn_row2 = new QHBoxLayout();
    copy_uv_btn_ = new QPushButton("Copy UV Guide", uv_group);
    export_uv_btn_ = new QPushButton("Export UV PNG...", uv_group);
    uv_btn_row2->addWidget(copy_uv_btn_);
    uv_btn_row2->addWidget(export_uv_btn_);
    uv_form->addRow(uv_btn_row2);

    draw_lay->addWidget(uv_group);
    draw_lay->addStretch(1);
    draw_scroll->setWidget(draw_widget);
    right_tabs_->addTab(draw_scroll, "Draw & UV");

    // === Вкладка 2: Enhance (Upscale / Sharpen / Color) ===
    auto* enh_scroll = new QScrollArea(right_tabs_);
    enh_scroll->setWidgetResizable(true);
    auto* enh_widget = new QWidget(enh_scroll);
    auto* enh_lay = new QVBoxLayout(enh_widget);
    enh_lay->setContentsMargins(6, 6, 6, 6);
    enh_lay->setSpacing(8);

    auto* up_group = new QGroupBox("Upscale & Resize (Non-Destructive)", enh_widget);
    auto* up_form = new QFormLayout(up_group);

    upscale_method_combo_ = new QComboBox(up_group);
    upscale_method_combo_->addItem("None (Original Size)", static_cast<int>(textures::UpscaleMethod::None));
    upscale_method_combo_->addItem("xBR Edge-Directed 2x (Retro)", static_cast<int>(textures::UpscaleMethod::EdgeXbr2x));
    upscale_method_combo_->addItem("xBR Edge-Directed 3x (Retro)", static_cast<int>(textures::UpscaleMethod::EdgeXbr3x));
    upscale_method_combo_->addItem("xBR Edge-Directed 4x (Retro)", static_cast<int>(textures::UpscaleMethod::EdgeXbr4x));
    upscale_method_combo_->addItem("Catmull-Rom (Sharp Cubic)", static_cast<int>(textures::UpscaleMethod::CatmullRom));
    upscale_method_combo_->addItem("Mitchell (Smooth Cubic)", static_cast<int>(textures::UpscaleMethod::Mitchell));
    upscale_method_combo_->addItem("Bilinear", static_cast<int>(textures::UpscaleMethod::Bilinear));
    upscale_method_combo_->addItem("Nearest (Crisp Pixels)", static_cast<int>(textures::UpscaleMethod::Nearest));
    up_form->addRow("Method:", upscale_method_combo_);

    upscale_factor_combo_ = new QComboBox(up_group);
    upscale_factor_combo_->addItem("1x", 1);
    upscale_factor_combo_->addItem("2x", 2);
    upscale_factor_combo_->addItem("3x", 3);
    upscale_factor_combo_->addItem("4x", 4);
    upscale_factor_combo_->setCurrentIndex(1);
    up_form->addRow("Scale:", upscale_factor_combo_);

    seamless_filter_check_ = new QCheckBox("Seamless Wrap Edges (for tiling walls)", up_group);
    seamless_filter_check_->setChecked(true);
    up_form->addRow(seamless_filter_check_);
    enh_lay->addWidget(up_group);

    auto* shp_group = new QGroupBox("Sharpening (FidelityFX CAS & Unsharp)", enh_widget);
    auto* shp_form = new QFormLayout(shp_group);

    auto* cas_row = new QHBoxLayout();
    cas_slider_ = new QSlider(Qt::Horizontal, shp_group);
    cas_slider_->setRange(0, 100);
    cas_spin_ = new QDoubleSpinBox(shp_group);
    cas_spin_->setRange(0.0, 1.0);
    cas_spin_->setSingleStep(0.05);
    cas_spin_->setDecimals(2);
    cas_spin_->setMinimumWidth(94);
    cas_row->addWidget(cas_slider_, 1);
    cas_row->addWidget(cas_spin_);
    shp_form->addRow("CAS Strength:", cas_row);

    unsharp_amt_spin_ = new QDoubleSpinBox(shp_group);
    unsharp_amt_spin_->setRange(0.0, 2.5);
    unsharp_amt_spin_->setSingleStep(0.1);
    unsharp_amt_spin_->setDecimals(2);
    unsharp_amt_spin_->setMinimumWidth(94);
    shp_form->addRow("Unsharp Amount:", unsharp_amt_spin_);

    unsharp_rad_spin_ = new QDoubleSpinBox(shp_group);
    unsharp_rad_spin_->setRange(0.5, 5.0);
    unsharp_rad_spin_->setSingleStep(0.2);
    unsharp_rad_spin_->setDecimals(1);
    unsharp_rad_spin_->setValue(1.2);
    unsharp_rad_spin_->setMinimumWidth(94);
    shp_form->addRow("Unsharp Radius:", unsharp_rad_spin_);

    unsharp_thr_spin_ = new QSpinBox(shp_group);
    unsharp_thr_spin_->setRange(0, 64);
    unsharp_thr_spin_->setValue(0);
    unsharp_thr_spin_->setMinimumWidth(94);
    shp_form->addRow("Unsharp Thresh:", unsharp_thr_spin_);
    enh_lay->addWidget(shp_group);

    auto* col_group = new QGroupBox("Color & Palette", enh_widget);
    auto* col_form = new QFormLayout(col_group);

    bright_spin_ = new QDoubleSpinBox(col_group);
    bright_spin_->setRange(-1.0, 1.0);
    bright_spin_->setSingleStep(0.05);
    bright_spin_->setDecimals(2);
    bright_spin_->setMinimumWidth(94);
    col_form->addRow("Brightness:", bright_spin_);

    contrast_spin_ = new QDoubleSpinBox(col_group);
    contrast_spin_->setRange(0.2, 3.0);
    contrast_spin_->setSingleStep(0.05);
    contrast_spin_->setDecimals(2);
    contrast_spin_->setValue(1.0);
    contrast_spin_->setMinimumWidth(94);
    col_form->addRow("Contrast:", contrast_spin_);

    gamma_spin_ = new QDoubleSpinBox(col_group);
    gamma_spin_->setRange(0.2, 3.0);
    gamma_spin_->setSingleStep(0.05);
    gamma_spin_->setDecimals(2);
    gamma_spin_->setValue(1.0);
    gamma_spin_->setMinimumWidth(94);
    col_form->addRow("Gamma:", gamma_spin_);

    sat_spin_ = new QDoubleSpinBox(col_group);
    sat_spin_->setRange(0.0, 2.5);
    sat_spin_->setSingleStep(0.05);
    sat_spin_->setDecimals(2);
    sat_spin_->setValue(1.0);
    sat_spin_->setMinimumWidth(94);
    col_form->addRow("Saturation:", sat_spin_);

    hue_spin_ = new QDoubleSpinBox(col_group);
    hue_spin_->setRange(-180.0, 180.0);
    hue_spin_->setSingleStep(5.0);
    hue_spin_->setDecimals(0);
    hue_spin_->setSuffix(QString::fromUtf8("°"));
    hue_spin_->setMinimumWidth(104);
    col_form->addRow("Hue Shift:", hue_spin_);

    auto make_tint = [&](const char* label, QDoubleSpinBox*& sp) {
        sp = new QDoubleSpinBox(col_group);
        sp->setRange(0.0, 2.0);
        sp->setSingleStep(0.05);
        sp->setDecimals(2);
        sp->setValue(1.0);
        sp->setMinimumWidth(94);
        col_form->addRow(label, sp);
    };
    make_tint("Tint Red:", tint_r_spin_);
    make_tint("Tint Green:", tint_g_spin_);
    make_tint("Tint Blue:", tint_b_spin_);

    auto_levels_check_ = new QCheckBox("Auto-Levels (1%..99%)", col_group);
    invert_rgb_check_ = new QCheckBox("Invert RGB", col_group);
    quantize_q2_check_ = new QCheckBox("Preview Quake II Palette (256 colors)", col_group);
    col_form->addRow(auto_levels_check_);
    col_form->addRow(invert_rgb_check_);
    col_form->addRow(quantize_q2_check_);
    enh_lay->addWidget(col_group);

    auto* stack_btns = new QHBoxLayout();
    auto* bake_filters_btn = new QPushButton("Bake Filters to Base", enh_widget);
    bake_filters_btn->setToolTip("Apply current filter stack permanently into base pixels and reset sliders");
    auto* reset_filters_btn = new QPushButton("Reset Filters", enh_widget);
    stack_btns->addWidget(bake_filters_btn);
    stack_btns->addWidget(reset_filters_btn);
    enh_lay->addLayout(stack_btns);

    enh_lay->addStretch(1);
    enh_scroll->setWidget(enh_widget);
    right_tabs_->addTab(enh_scroll, "Enhance");

    // === Вкладка 3: AI Upscale, PBR Maps & Mod Save ===
    auto* ai_scroll = new QScrollArea(right_tabs_);
    ai_scroll->setWidgetResizable(true);
    auto* ai_widget = new QWidget(ai_scroll);
    auto* ai_lay = new QVBoxLayout(ai_widget);
    ai_lay->setContentsMargins(6, 6, 6, 6);
    ai_lay->setSpacing(8);

    auto* ai_group = new QGroupBox("AI Upscale (realesrgan-ncnn-vulkan CLI)", ai_widget);
    auto* ai_form = new QFormLayout(ai_group);

    QSettings settings("Dequake", "DequakeStudio");
    auto* exe_row = new QHBoxLayout();
    ai_exe_edit_ = new QLineEdit(settings.value("texture_studio/realesrgan_exe").toString(), ai_group);
    ai_exe_edit_->setPlaceholderText("Path to realesrgan-ncnn-vulkan.exe");
    auto* exe_browse_btn = new QPushButton("...", ai_group);
    exe_browse_btn->setMinimumWidth(34);
    exe_browse_btn->setMaximumWidth(38);
    exe_row->addWidget(ai_exe_edit_, 1);
    exe_row->addWidget(exe_browse_btn);
    ai_form->addRow("CLI Binary:", exe_row);

    ai_model_combo_ = new QComboBox(ai_group);
    ai_model_combo_->setEditable(true);
    ai_model_combo_->addItems({
        "realesrgan-x4plus",
        "realesr-animevideov3",
        "realesrnet-x4plus",
        "4x-UltraSharp"
    });
    const QString saved_model = settings.value("texture_studio/realesrgan_model").toString();
    if (!saved_model.isEmpty()) {
        ai_model_combo_->setCurrentText(saved_model);
    }
    ai_form->addRow("Model (-n):", ai_model_combo_);

    ai_scale_combo_ = new QComboBox(ai_group);
    ai_scale_combo_->addItem("2x", 2);
    ai_scale_combo_->addItem("3x", 3);
    ai_scale_combo_->addItem("4x", 4);
    ai_scale_combo_->setCurrentIndex(2);
    ai_form->addRow("Scale (-s):", ai_scale_combo_);

    ai_run_btn_ = new QPushButton("Run AI Upscale on Current Image", ai_group);
    ai_form->addRow(ai_run_btn_);

    ai_status_label_ = new QLabel("Idle. Supports any ncnn model placed in models/ next to the binary.", ai_group);
    ai_status_label_->setWordWrap(true);
    ai_status_label_->setStyleSheet("color: #94a3b8; font-size: 11px;");
    ai_form->addRow(ai_status_label_);
    ai_lay->addWidget(ai_group);

    auto* pbr_group = new QGroupBox("Companion PBR Maps (Remaster / Q2RTX)", ai_widget);
    auto* pbr_form = new QFormLayout(pbr_group);

    normal_str_spin_ = new QDoubleSpinBox(pbr_group);
    normal_str_spin_->setRange(0.2, 16.0);
    normal_str_spin_->setSingleStep(0.5);
    normal_str_spin_->setValue(2.5);
    normal_str_spin_->setMinimumWidth(94);
    pbr_form->addRow("Normal Strength:", normal_str_spin_);

    normal_invert_y_check_ = new QCheckBox("Invert Y (DirectX Normal)", pbr_group);
    pbr_form->addRow(normal_invert_y_check_);

    rough_base_spin_ = new QDoubleSpinBox(pbr_group);
    rough_base_spin_->setRange(0.05, 1.0);
    rough_base_spin_->setSingleStep(0.05);
    rough_base_spin_->setValue(0.65);
    rough_base_spin_->setMinimumWidth(94);
    pbr_form->addRow("Base Roughness:", rough_base_spin_);

    rough_contrast_spin_ = new QDoubleSpinBox(pbr_group);
    rough_contrast_spin_->setRange(0.1, 3.0);
    rough_contrast_spin_->setSingleStep(0.1);
    rough_contrast_spin_->setValue(1.0);
    rough_contrast_spin_->setMinimumWidth(94);
    pbr_form->addRow("Rough Contrast:", rough_contrast_spin_);

    rough_invert_check_ = new QCheckBox("Invert Roughness", pbr_group);
    pbr_form->addRow(rough_invert_check_);

    auto* pbr_btn_row = new QHBoxLayout();
    auto* gen_norm_btn = new QPushButton("Save _normal", pbr_group);
    auto* gen_rough_btn = new QPushButton("Save _rough", pbr_group);
    auto* gen_height_btn = new QPushButton("Save _height", pbr_group);
    pbr_btn_row->addWidget(gen_norm_btn);
    pbr_btn_row->addWidget(gen_rough_btn);
    pbr_btn_row->addWidget(gen_height_btn);
    pbr_form->addRow(pbr_btn_row);
    ai_lay->addWidget(pbr_group);

    auto* save_group = new QGroupBox("Mod Workspace Output", ai_widget);
    auto* save_lay = new QVBoxLayout(save_group);

    export_classic_pair_check_ = new QCheckBox("Also export classic pair (.wal for walls / .pcx for skins)", save_group);
    export_classic_pair_check_->setChecked(true);
    save_lay->addWidget(export_classic_pair_check_);

    auto* save_row = new QHBoxLayout();
    save_mod_btn_ = new QPushButton("Save to Mod Override", save_group);
    save_mod_btn_->setStyleSheet("QPushButton { font-weight: bold; }");
    revert_btn_ = new QPushButton("Revert Live", save_group);
    save_row->addWidget(save_mod_btn_, 1);
    save_row->addWidget(revert_btn_);
    save_lay->addLayout(save_row);

    ai_lay->addWidget(save_group);
    ai_lay->addStretch(1);
    ai_scroll->setWidget(ai_widget);
    right_tabs_->addTab(ai_scroll, "AI & Export");

    splitter->setSizes({ 275, 765, 380 });
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);

    // === Горячие клавиши с модификаторами (безопасны при фокусе в полях ввода) ===
    auto add_sc = [&](const QKeySequence& seq, auto fn) {
        auto* sc = new QShortcut(seq, this);
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, this, fn);
    };
    add_sc(QKeySequence::Copy,  [this]() { OnCopyToClipboard(); });
    add_sc(QKeySequence::Cut,   [this]() { OnCutToClipboard(); });
    add_sc(QKeySequence::Paste, [this]() { OnPasteFromClipboard(false); });
    add_sc(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V), [this]() { OnPasteFromClipboard(true); });
    add_sc(QKeySequence::Undo,  [this]() { OnUndo(); });
    add_sc(QKeySequence::Redo,  [this]() { OnRedo(); });
    add_sc(QKeySequence(Qt::CTRL | Qt::Key_Y), [this]() { OnRedo(); });
    add_sc(QKeySequence::Save,  [this]() { OnSaveToModOverride(); });

    // === Сигналы панели инструментов и контекстных опций ===
    connect(tool_btn_group_, &QButtonGroup::idClicked, this, [this](int id) {
        SetActiveTool(static_cast<TextureCanvasTool>(id));
    });
    connect(brush_size_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            canvas_, &TextureCanvasWidget::SetBrushSize);
    connect(brush_shape_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        canvas_->SetBrushShape(static_cast<textures::BrushShape>(brush_shape_combo_->currentData().toInt()));
    });
    connect(brush_hardness_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double v) { canvas_->SetBrushHardness(static_cast<float>(v)); });
    connect(brush_opacity_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double v) { canvas_->SetBrushOpacity(static_cast<float>(v)); });
    connect(filter_kernel_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        canvas_->SetFilterRadius(filter_kernel_combo_->currentData().toInt());
    });
    connect(pixel_perfect_check_, &QCheckBox::toggled,
            canvas_, &TextureCanvasWidget::SetPixelPerfect);
    connect(lock_alpha_check_, &QCheckBox::toggled,
            canvas_, &TextureCanvasWidget::SetLockAlpha);
    connect(fill_tol_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            canvas_, &TextureCanvasWidget::SetFillTolerance);
    connect(fill_contiguous_check_, &QCheckBox::toggled,
            canvas_, &TextureCanvasWidget::SetFillContiguous);
    connect(seamless_paint_check_, &QCheckBox::toggled,
            canvas_, &TextureCanvasWidget::SetSeamlessPaint);

    // Плавающий слой
    connect(fl_fh_btn, &QPushButton::clicked, canvas_, &TextureCanvasWidget::FlipFloatingHorizontal);
    connect(fl_fv_btn, &QPushButton::clicked, canvas_, &TextureCanvasWidget::FlipFloatingVertical);
    connect(fl_rot_btn, &QPushButton::clicked, canvas_, &TextureCanvasWidget::RotateFloating90CW);
    connect(floating_opacity_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double v) { canvas_->SetFloatingOpacity(static_cast<float>(v)); });
    connect(fl_ok_btn, &QPushButton::clicked, canvas_, &TextureCanvasWidget::CommitFloatingLayer);
    connect(fl_cancel_btn, &QPushButton::clicked, canvas_, &TextureCanvasWidget::CancelFloatingLayer);

    // Панель цвета
    connect(color_panel_, &ColorPalettePanel::foregroundColorChanged,
            canvas_, &TextureCanvasWidget::SetBrushColor);
    connect(color_panel_, &ColorPalettePanel::backgroundColorChanged,
            canvas_, &TextureCanvasWidget::SetSecondaryColor);

    // === Подключение сигналов каталога ===
    connect(source_filter_combo_, &QComboBox::currentIndexChanged, this, [this](int) { PopulateCatalog(); });
    connect(category_filter_combo_, &QComboBox::currentIndexChanged, this, [this](int) { PopulateCatalog(); });
    connect(open_sel_btn, &QPushButton::clicked, this, [this]() {
        if (const auto id = tex_browser_->SelectedItemId(); !id.empty()) {
            OpenVfsTexture(id);
        }
    });
    connect(refresh_cat_btn, &QPushButton::clicked, this, &TextureStudioWidget::RefreshCatalog);
    connect(tex_browser_, &ResourceBrowserWidget::itemActivated, this, [this](const QString& id) {
        if (!id.isEmpty()) OpenVfsTexture(id.toStdString());
    });
    connect(tex_browser_, &ResourceBrowserWidget::diskResourceDeleted,
            this, [this](const QString& id, const QString& disk_path, bool is_folder) {
                if (!is_folder) {
                    const std::string id_str = id.toStdString();
                    textures::LiveTextureOverlay::Global().Remove(id_str);
                }
                emit workspaceResourceDeleted(id, disk_path, is_folder);
            });
    connect(tex_browser_, &ResourceBrowserWidget::selectionChanged, this, [this](const QString& id, bool is_folder) {
        if (is_folder || id.isEmpty() || !vfs_) {
            catalog_thumb_label_->setPixmap(QPixmap());
            catalog_thumb_label_->setText("Preview");
            return;
        }
        const std::string vpath = id.toStdString();
        auto loader = GetOrCreateLoader(vfs_->FindMountPrefix(vpath));
        if (auto img = loader->LoadExactVfsTexture(vpath, true); img && img->Valid()) {
            const QPixmap pm = QPixmap::fromImage(
                TextureCanvasWidget::RgbaToQImage(*img).scaled(
                    68, 68, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            catalog_thumb_label_->setText("");
            catalog_thumb_label_->setPixmap(pm);
        } else {
            catalog_thumb_label_->setPixmap(QPixmap());
            catalog_thumb_label_->setText("N/A");
        }
    });
    connect(tex_browser_, &ResourceBrowserWidget::customContextMenuRequested,
            this, [this](QMenu* menu, const QString& id, bool is_folder, bool is_empty) {
                if (is_empty || is_folder || id.isEmpty()) return;
                const std::string vpath = id.toStdString();
                menu->addSeparator();
                QAction* act_open = menu->addAction("Open in Texture Studio");
                connect(act_open, &QAction::triggered, this, [this, vpath]() { OpenVfsTexture(vpath); });
                if (textures::LiveTextureOverlay::Global().Contains(vpath)) {
                    QAction* act_rev = menu->addAction("Revert Unsaved Live Edit");
                    connect(act_rev, &QAction::triggered, this, [this, vpath]() {
                        if (textures::LiveTextureOverlay::Global().Remove(vpath)) {
                            emit liveTextureChanged(QString::fromStdString(vpath));
                            if (has_document_ && textures::LiveTextureOverlay::CanonicalKey(vpath) == active_key_) {
                                OnRevertToOriginal();
                            } else {
                                PopulateCatalog();
                            }
                        }
                    });
                }
            });

    // === Подключение сигналов холста ===
    connect(canvas_, &TextureCanvasWidget::cursorInfoChanged,
            this, [this](int px, int py, const QColor& c, float u, float v, bool inside) {
                if (!inside) {
                    cursor_info_label_->setText(
                        QString("Zoom: %1%  |  V:Pan  M:Select  P:Pencil  B:Brush  E:Eraser  I/RMB:Pick  G:Fill  S:Clone  R:Blur  U:Sharp")
                            .arg(canvas_->ZoomFactor() * 100.0, 0, 'f', 0));
                    return;
                }
                cursor_info_label_->setText(
                    QString("XY: (%1, %2)  |  UV: (%3, %4)  |  RGBA: (%5, %6, %7, %8)  %9  |  Zoom: %10%")
                        .arg(px).arg(py)
                        .arg(u, 0, 'f', 3).arg(v, 0, 'f', 3)
                        .arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha())
                        .arg(c.name().toUpper())
                        .arg(canvas_->ZoomFactor() * 100.0, 0, 'f', 0));
            });

    connect(canvas_, &TextureCanvasWidget::colorPicked, this, [this](const QColor& c) {
        color_panel_->SetForegroundColor(c, true);
        emit statusMessageRequested(
            QString("Picked color %1 (R:%2 G:%3 B:%4 A:%5)")
                .arg(c.name().toUpper()).arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha()),
            2500);
    });

    connect(canvas_, &TextureCanvasWidget::paintCommitted,
            this, &TextureStudioWidget::OnPaintCommitted);

    connect(canvas_, &TextureCanvasWidget::selectionChanged,
            this, [this](bool has_sel, int x, int y, int w, int h) {
                selection_info_label_->setText(
                    has_sel ? QString("Sel: %1x%2 @ (%3,%4)").arg(w).arg(h).arg(x).arg(y) : QString{});
            });

    connect(canvas_, &TextureCanvasWidget::floatingLayerChanged,
            this, &TextureStudioWidget::UpdateFloatingBarVisible);

    connect(canvas_, &TextureCanvasWidget::fileDropped, this, [this](const QString& local_path, bool shift_held) {
        if (auto img = DecodeLocalImageFile(local_path); img && img->Valid()) {
            const bool standalone = shift_held || !has_document_;
            ApplyImportedImage(*img, "Drop: " + QFileInfo(local_path).fileName(), standalone);
        } else {
            QMessageBox::warning(this, "Drop Image Failed", "Could not decode image:\n" + local_path);
        }
    });

    connect(canvas_, &TextureCanvasWidget::imageDropped, this, [this](const QImage& img, const QString& label) {
        const auto rgba = TextureCanvasWidget::QImageToRgba(img);
        if (rgba.Valid()) {
            ApplyImportedImage(rgba, label, !has_document_);
        }
    });

    // === Подключение сигналов фильтров ===
    auto on_filter_ui_changed = [this]() {
        if (updating_ui_ || !has_document_) return;
        filter_params_ = ReadFilterParamsFromUi();
        dirty_ = true;
        RecomputeProcessedImage(false);
    };

    connect(cas_slider_, &QSlider::valueChanged, this, [this, on_filter_ui_changed](int v) {
        if (updating_ui_) return;
        QSignalBlocker b(cas_spin_);
        cas_spin_->setValue(static_cast<double>(v) / 100.0);
        on_filter_ui_changed();
    });
    connect(cas_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this, on_filter_ui_changed](double v) {
                if (updating_ui_) return;
                QSignalBlocker b(cas_slider_);
                cas_slider_->setValue(static_cast<int>(std::lround(v * 100.0)));
                on_filter_ui_changed();
            });

    connect(upscale_method_combo_, &QComboBox::currentIndexChanged, this, [this, on_filter_ui_changed](int) {
        const auto m = static_cast<textures::UpscaleMethod>(upscale_method_combo_->currentData().toInt());
        const bool fixed_xbr = (m == textures::UpscaleMethod::EdgeXbr2x ||
                                m == textures::UpscaleMethod::EdgeXbr3x ||
                                m == textures::UpscaleMethod::EdgeXbr4x ||
                                m == textures::UpscaleMethod::None);
        upscale_factor_combo_->setEnabled(!fixed_xbr);
        on_filter_ui_changed();
    });
    connect(upscale_factor_combo_, &QComboBox::currentIndexChanged, this, [on_filter_ui_changed](int) { on_filter_ui_changed(); });
    connect(seamless_filter_check_, &QCheckBox::toggled, this, [on_filter_ui_changed](bool) { on_filter_ui_changed(); });
    connect(unsharp_amt_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(unsharp_rad_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(unsharp_thr_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [on_filter_ui_changed](int) { on_filter_ui_changed(); });
    connect(bright_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(contrast_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(gamma_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(sat_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(hue_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(tint_r_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(tint_g_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(tint_b_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [on_filter_ui_changed](double) { on_filter_ui_changed(); });
    connect(auto_levels_check_, &QCheckBox::toggled, this, [on_filter_ui_changed](bool) { on_filter_ui_changed(); });
    connect(invert_rgb_check_, &QCheckBox::toggled, this, [on_filter_ui_changed](bool) { on_filter_ui_changed(); });
    connect(quantize_q2_check_, &QCheckBox::toggled, this, [on_filter_ui_changed](bool) { on_filter_ui_changed(); });

    connect(bake_filters_btn, &QPushButton::clicked, this, &TextureStudioWidget::OnBakeFiltersIntoBase);
    connect(reset_filters_btn, &QPushButton::clicked, this, [this]() {
        if (!has_document_ || filter_params_.IsIdentity()) return;
        const textures::TextureFilterParams prev_filters = filter_params_;
        ResetFilterParamsUi();
        undo_history_.PushFull("Reset Filters", base_image_, base_image_, prev_filters, filter_params_);
        UpdateHistoryButtons();
        RecomputeProcessedImage(true);
    });

    // === Сигналы геометрии и UV ===
    connect(flip_h_btn, &QPushButton::clicked, this, [this]() {
        if (has_document_) ApplyBaseTransform("Flip H", textures::TextureProcessor::FlipHorizontal(base_image_));
    });
    connect(flip_v_btn, &QPushButton::clicked, this, [this]() {
        if (has_document_) ApplyBaseTransform("Flip V", textures::TextureProcessor::FlipVertical(base_image_));
    });
    connect(rot_cw_btn, &QPushButton::clicked, this, [this]() {
        if (has_document_) ApplyBaseTransform("Rotate 90 CW", textures::TextureProcessor::Rotate90CW(base_image_));
    });
    connect(rot_ccw_btn, &QPushButton::clicked, this, [this]() {
        if (has_document_) ApplyBaseTransform("Rotate 90 CCW", textures::TextureProcessor::Rotate90CCW(base_image_));
    });
    connect(offset_half_btn, &QPushButton::clicked, this, [this]() {
        if (has_document_) {
            ApplyBaseTransform(
                "Offset 50%",
                textures::TextureProcessor::OffsetWrap(
                    base_image_,
                    static_cast<int>(base_image_.width / 2U),
                    static_cast<int>(base_image_.height / 2U)));
        }
    });
    connect(resize_exact_btn, &QPushButton::clicked, this, &TextureStudioWidget::OnResizeBaseDialog);

    connect(uv_mesh_check_, &QCheckBox::toggled, canvas_, &TextureCanvasWidget::SetShowUvMesh);
    connect(uv_verts_check_, &QCheckBox::toggled, canvas_, &TextureCanvasWidget::SetShowUvVertices);
    connect(uv_submesh_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        if (uv_submesh_combo_->currentIndex() >= 0) {
            canvas_->SetUvSubmeshFilter(uv_submesh_combo_->currentData().toInt());
        }
    });
    connect(uv_opacity_slider_, &QSlider::valueChanged, this, [this](int v) {
        canvas_->SetUvOpacity(static_cast<float>(v) / 100.0f);
    });
    connect(uv_color_btn_, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(QColor(56, 224, 210), this, "UV Wireframe Color");
        if (c.isValid()) canvas_->SetUvColor(c);
    });
    connect(clear_uv_btn_, &QPushButton::clicked, this, [this]() {
        canvas_->ClearUvOverlay();
        UpdateUvControlsUi();
    });
    connect(copy_uv_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnCopyUvGuide);
    connect(export_uv_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnExportUvGuide);

    // === Сигналы AI, PBR и сохранения ===
    connect(exe_browse_btn, &QPushButton::clicked, this, &TextureStudioWidget::OnBrowseAiExecutable);
    connect(ai_run_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnRunAiUpscale);
    connect(gen_norm_btn, &QPushButton::clicked, this, [this]() { OnGeneratePbrMap(0); });
    connect(gen_rough_btn, &QPushButton::clicked, this, [this]() { OnGeneratePbrMap(1); });
    connect(gen_height_btn, &QPushButton::clicked, this, [this]() { OnGeneratePbrMap(2); });
    connect(save_mod_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnSaveToModOverride);
    connect(revert_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnRevertToOriginal);
}

bool TextureStudioWidget::IsTextInputFocused() const {
    QWidget* fw = QApplication::focusWidget();
    if (!fw) return false;
    return qobject_cast<QLineEdit*>(fw) != nullptr ||
           qobject_cast<QAbstractSpinBox*>(fw) != nullptr ||
           qobject_cast<QPlainTextEdit*>(fw) != nullptr ||
           qobject_cast<QTextEdit*>(fw) != nullptr;
}

void TextureStudioWidget::keyPressEvent(QKeyEvent* event) {
    if (!IsTextInputFocused() && event->modifiers() == Qt::NoModifier) {
        switch (event->key()) {
        case Qt::Key_V: SetActiveTool(TextureCanvasTool::Pan);        event->accept(); return;
        case Qt::Key_M: SetActiveTool(TextureCanvasTool::SelectRect); event->accept(); return;
        case Qt::Key_P: SetActiveTool(TextureCanvasTool::Pencil);     event->accept(); return;
        case Qt::Key_B: SetActiveTool(TextureCanvasTool::Brush);      event->accept(); return;
        case Qt::Key_E: SetActiveTool(TextureCanvasTool::Eraser);     event->accept(); return;
        case Qt::Key_I: SetActiveTool(TextureCanvasTool::Eyedropper); event->accept(); return;
        case Qt::Key_G: SetActiveTool(TextureCanvasTool::FillBucket); event->accept(); return;
        case Qt::Key_S: SetActiveTool(TextureCanvasTool::CloneStamp); event->accept(); return;
        case Qt::Key_R: SetActiveTool(TextureCanvasTool::Blur);       event->accept(); return;
        case Qt::Key_U: SetActiveTool(TextureCanvasTool::Unsharp);    event->accept(); return;
        case Qt::Key_X: color_panel_->SwapColors();                   event->accept(); return;
        case Qt::Key_D: color_panel_->ResetColors();                  event->accept(); return;
        case Qt::Key_BracketLeft:  StepBrushSize(-1);                 event->accept(); return;
        case Qt::Key_BracketRight: StepBrushSize(1);                  event->accept(); return;
        default: break;
        }
    }
    QWidget::keyPressEvent(event);
}

void TextureStudioWidget::SetActiveTool(TextureCanvasTool tool) {
    if (tool_btn_group_) {
        if (auto* btn = tool_btn_group_->button(static_cast<int>(tool))) {
            QSignalBlocker b(tool_btn_group_);
            btn->setChecked(true);
        }
    }

    // При переходе на кисть/фильтр с 1px карандаша ставим удобный стартовый диаметр
    if (tool == TextureCanvasTool::Pencil && brush_size_spin_->value() > 16) {
        brush_size_spin_->setValue(1);
    } else if ((tool == TextureCanvasTool::Brush || tool == TextureCanvasTool::CloneStamp) &&
               brush_size_spin_->value() == 1) {
        brush_size_spin_->setValue(6);
    } else if ((tool == TextureCanvasTool::Blur || tool == TextureCanvasTool::Unsharp) &&
               brush_size_spin_->value() < 4) {
        brush_size_spin_->setValue(12);
    }

    canvas_->SetTool(tool);
    UpdateToolOptionsBar();
}

void TextureStudioWidget::UpdateToolOptionsBar() {
    const TextureCanvasTool tool = canvas_->Tool();
    tool_mode_label_->setText(ToolFriendlyName(tool));

    const bool is_pencil = (tool == TextureCanvasTool::Pencil);
    const bool is_brush  = (tool == TextureCanvasTool::Brush);
    const bool is_eraser = (tool == TextureCanvasTool::Eraser);
    const bool is_clone  = (tool == TextureCanvasTool::CloneStamp);
    const bool is_blur   = (tool == TextureCanvasTool::Blur);
    const bool is_sharp  = (tool == TextureCanvasTool::Unsharp);
    const bool is_filter = is_blur || is_sharp;
    const bool is_fill   = (tool == TextureCanvasTool::FillBucket);
    const bool is_draw   = is_pencil || is_brush || is_eraser || is_clone || is_filter;

    opt_size_group_->setVisible(is_draw);
    opt_shape_group_->setVisible(is_draw);
    opt_hardness_group_->setVisible(is_brush || is_eraser || is_clone || is_filter);
    opt_opacity_group_->setVisible(is_draw);
    brush_opacity_label_->setText(is_filter ? QStringLiteral("Str:") : QStringLiteral("Opac:"));
    brush_opacity_spin_->setToolTip(
        is_filter
            ? QStringLiteral("Filter strength per stroke (0.05..1.00)")
            : QStringLiteral("Brush opacity per stroke (0.05..1.00)"));
    opt_kernel_group_->setVisible(is_filter);
    pixel_perfect_check_->setVisible(is_pencil);
    lock_alpha_check_->setVisible(is_pencil || is_brush || is_clone || is_blur);
    opt_fill_group_->setVisible(is_fill);
    seamless_paint_check_->setVisible(is_draw || is_fill || tool == TextureCanvasTool::SelectRect);
}

void TextureStudioWidget::StepBrushSize(int delta) {
    if (!brush_size_spin_) return;
    const int cur = brush_size_spin_->value();
    const int step = (cur >= 24) ? 4 : ((cur >= 10) ? 2 : 1);
    brush_size_spin_->setValue(std::clamp(cur + delta * step, 1, 128));
}

void TextureStudioWidget::UpdateFloatingBarVisible(bool active) {
    if (!floating_bar_) return;
    floating_bar_->setVisible(active);
    if (active && floating_opacity_spin_) {
        QSignalBlocker b(floating_opacity_spin_);
        floating_opacity_spin_->setValue(1.0);
    }
}

void TextureStudioWidget::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    loader_cache_.clear();
    if (color_panel_) {
        color_panel_->SetQuake2Palette(ActivePalette());
    }
    RefreshCatalog();
}

void TextureStudioWidget::RefreshCatalog() {
    ScanVfsTextures();
    PopulateCatalog();
}

void TextureStudioWidget::RefreshAfterWorkspaceChange(const QString& affected_id, bool is_folder) {
    loader_cache_.clear();
    if (color_panel_) {
        color_panel_->SetQuake2Palette(ActivePalette());
    }
    RefreshCatalog();

    if (!has_document_ || !vfs_ || target_kind_ == TargetKind::Standalone) {
        return;
    }

    const std::string norm_aff = util::ToLowerAscii(util::NormalizeVirtualPath(affected_id.toStdString()));
    auto matches = [&](std::string_view key) -> bool {
        if (norm_aff.empty()) return false;
        const std::string norm_k = util::ToLowerAscii(util::NormalizeVirtualPath(key));
        if (is_folder) {
            return norm_k == norm_aff || norm_k.starts_with(norm_aff + "/");
        }
        return norm_k == norm_aff || StripImageExt(norm_k) == StripImageExt(norm_aff);
    };

    bool active_touched = matches(active_key_) || matches(mod_rel_stem_);
    if (!active_touched) {
        for (const auto& al : active_aliases_) {
            if (matches(al)) {
                active_touched = true;
                break;
            }
        }
    }
    if (!active_touched) {
        UpdateHeaderInfo();
        return;
    }

    // Пробуем перечитать восстановленный оригинал из архивов VFS
    std::optional<textures::RgbaImage> reloaded;
    if (target_kind_ == TargetKind::WorldTexture && !q2_world_name_.empty()) {
        reloaded = GetOrCreateLoader({})->LoadTexture(q2_world_name_, true, false);
    }
    if (!reloaded || !reloaded->Valid()) {
        for (const auto& cand : active_aliases_) {
            const std::string pref = vfs_->FindMountPrefix(cand);
            auto loader = GetOrCreateLoader(pref);
            reloaded = loader->LoadExactVfsTexture(cand, false);
            if (!reloaded || !reloaded->Valid()) {
                reloaded = loader->LoadAssetTexture(cand, {}, true, false);
            }
            if (reloaded && reloaded->Valid()) {
                break;
            }
        }
    }

    if (reloaded && reloaded->Valid()) {
        StopExternalWatch();
        undo_history_.Clear();
        original_image_ = *reloaded;
        base_image_ = *reloaded;
        processed_image_ = *reloaded;
        dirty_ = false;
        ResetFilterParamsUi();
        canvas_->SetImages(original_image_, processed_image_, false);
        UpdateHistoryButtons();
        UpdateHeaderInfo();
    } else {
        ClearDocument();
    }
}

std::shared_ptr<textures::TextureLoader> TextureStudioWidget::GetOrCreateLoader(const std::string& prefix) {
    if (const auto it = loader_cache_.find(prefix); it != loader_cache_.end()) {
        return it->second;
    }
    auto loader = std::make_shared<textures::TextureLoader>(*vfs_, prefix);
    loader_cache_.emplace(prefix, loader);
    return loader;
}

const textures::Palette& TextureStudioWidget::ActivePalette() {
    static const textures::Palette kEmpty;
    if (!vfs_) return kEmpty;
    return GetOrCreateLoader({})->DefaultPalette();
}

std::filesystem::path TextureStudioWidget::WorkspaceRootDir() const {
    return workspace_output_dir_.empty()
    ? (std::filesystem::current_path() / "overrides")
    : workspace_output_dir_;
}

std::size_t TextureStudioWidget::UnsavedLiveCount() const {
    return textures::LiveTextureOverlay::Global().ListPrimaryKeys().size();
}

void TextureStudioWidget::ScanVfsTextures() {
    catalog_items_.clear();
    std::set<std::string> sources;

    if (vfs_) {
        static constexpr std::array<std::string_view, 6> kExts = {
            ".png", ".tga", ".dds", ".wal", ".pcx", ".jpg"
        };
        for (const auto ext : kExts) {
            for (const auto& entry : vfs_->FindByExtension(ext)) {
                catalog_items_.push_back(CatalogItem{
                    entry.virtual_path,
                    entry.source_id,
                    CategorizeVfsPath(entry.virtual_path)
                });
                if (!entry.source_id.empty()) {
                    sources.insert(entry.source_id);
                }
            }
        }
    }

    std::sort(catalog_items_.begin(), catalog_items_.end(), [](const CatalogItem& a, const CatalogItem& b) {
        return a.virtual_path < b.virtual_path;
    });

    const QString prev_src = source_filter_combo_->currentData().toString();
    QSignalBlocker b(source_filter_combo_);
    source_filter_combo_->clear();
    source_filter_combo_->addItem("All Sources", "");
    for (const auto& s : sources) {
        const QString qs = QString::fromStdString(s);
        source_filter_combo_->addItem(qs, qs);
    }
    const int idx = source_filter_combo_->findData(prev_src);
    source_filter_combo_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void TextureStudioWidget::PopulateCatalog() {
    const std::string src_filter = source_filter_combo_->currentData().toString().toStdString();
    const std::string cat_filter = category_filter_combo_->currentData().toString().toStdString();
    const auto& overlay = textures::LiveTextureOverlay::Global();
    const std::filesystem::path ws_root = WorkspaceRootDir();

    std::vector<ResourceBrowserItem> items;
    items.reserve(catalog_items_.size());

    for (const auto& ci : catalog_items_) {
        if (!src_filter.empty() && ci.source_id != src_filter) continue;
        const bool is_live = overlay.Contains(ci.virtual_path);
        if (cat_filter == "live") {
            if (!is_live) continue;
        } else if (!cat_filter.empty() && ci.category != cat_filter) {
            continue;
        }

        ResourceModState st = ResourceStatusStyle::DetectVfsState(vfs_, ci.virtual_path, ci.source_id, true);
        if (is_live) {
            st = ResourceModState::LiveUnsaved;
        }

        ResourceBrowserItem item;
        item.id = ci.virtual_path;
        item.tree_path = ci.virtual_path;
        item.source_badge = ci.source_id;
        item.mod_state = st;
        item.tooltip = ci.virtual_path + " [" + ci.source_id + "]";
        const auto local_file = ws_root / Utf8ToPath(ci.virtual_path);
        if (util::IsExistingRegularFile(local_file)) {
            item.disk_path = local_file;
            if (item.mod_state == ResourceModState::Original) {
                item.mod_state = ResourceModState::ModOverride;
            }
        }
        items.push_back(std::move(item));
    }

    tex_browser_->SetResources(std::move(items));
    if (has_document_ && !active_key_.empty()) {
        tex_browser_->SetActiveId(active_key_);
    }
}

std::string TextureStudioWidget::ExtractModRelativeStem(
    const vfs::VirtualFileSystem* vfs,
    std::string_view vpath) {
    std::string norm = util::ToLowerAscii(util::NormalizeVirtualPath(vpath));
    if (vfs) {
        const std::string pref = util::ToLowerAscii(vfs->FindMountPrefix(norm));
        if (!pref.empty() && norm.starts_with(pref)) {
            norm.erase(0, pref.size());
        }
    }
    static constexpr std::array<std::string_view, 4> kMarkers = {
        "/textures/", "/players/", "/models/", "/pics/"
    };
    for (const auto marker : kMarkers) {
        const std::size_t pos = norm.find(marker);
        if (pos != std::string::npos) {
            norm = norm.substr(pos + 1U);
            break;
        }
    }
    return StripImageExt(std::move(norm));
}

std::string TextureStudioWidget::ExtractQ2WorldName(std::string_view vpath) {
    const std::string rel = ExtractModRelativeStem(nullptr, vpath);
    if (rel.starts_with("textures/")) {
        return rel.substr(9U);
    }
    return rel;
}

TextureStudioWidget::TargetKind TextureStudioWidget::DetectTargetKind(std::string_view rel_stem) {
    if (rel_stem.starts_with("textures/")) return TargetKind::WorldTexture;
    if (rel_stem.starts_with("players/") || rel_stem.starts_with("models/")) return TargetKind::ModelSkin;
    return TargetKind::GenericVfs;
}

bool TextureStudioWidget::OpenVfsTexture(const std::string& virtual_path) {
    if (!vfs_ || virtual_path.empty()) return false;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    const std::string prefix = vfs_->FindMountPrefix(virtual_path);
    auto loader = GetOrCreateLoader(prefix);

    auto orig = loader->LoadExactVfsTexture(virtual_path, false);
    if (!orig || !orig->Valid()) {
        orig = loader->LoadAssetTexture(virtual_path, {}, true, false);
    }
    if (!orig || !orig->Valid()) {
        QMessageBox::warning(
            this, "Open Texture Failed",
            QString("Could not decode texture:\n%1").arg(QString::fromStdString(virtual_path)));
        return false;
    }

    const std::string rel_stem = ExtractModRelativeStem(vfs_, virtual_path);
    const TargetKind kind = DetectTargetKind(rel_stem);
    const std::string q2_name = (kind == TargetKind::WorldTexture) ? ExtractQ2WorldName(rel_stem) : std::string{};

    std::vector<std::string> aliases = { virtual_path, rel_stem };
    if (!q2_name.empty()) aliases.push_back(q2_name);

    canvas_->ClearUvOverlay();
    UpdateUvControlsUi();

    LoadDocument(*orig, virtual_path, std::move(aliases), kind, rel_stem, q2_name,
                 QString::fromStdString(virtual_path));

    if (auto live = textures::LiveTextureOverlay::Global().Find(virtual_path); live && live->Valid()) {
        base_image_ = *live;
        processed_image_ = base_image_;
        dirty_ = true;
        canvas_->SetImages(original_image_, processed_image_, true);
        UpdateHeaderInfo();
    }

    tex_browser_->SetActiveId(virtual_path);
    return true;
}

bool TextureStudioWidget::OpenWorldTexture(
    const std::string& q2_texture_name,
    const std::string& map_prefix) {
    if (!vfs_ || q2_texture_name.empty()) return false;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    auto loader = GetOrCreateLoader(map_prefix);
    std::string resolved_vpath;
    auto orig = loader->LoadTexture(q2_texture_name, true, false, &resolved_vpath);
    if (!orig || !orig->Valid()) {
        orig = loader->LoadAssetTexture(q2_texture_name, {}, true, false, &resolved_vpath);
    }
    if (!orig || !orig->Valid()) {
        QMessageBox::warning(
            this, "Texture Not Found",
            QString("Could not load world texture '%1'.").arg(QString::fromStdString(q2_texture_name)));
        return false;
    }

    const std::string norm_name = util::ToLowerAscii(util::NormalizeVirtualPath(q2_texture_name));
    const std::string rel_stem = norm_name.starts_with("textures/")
                                     ? StripImageExt(norm_name)
                                     : ("textures/" + StripImageExt(norm_name));
    const std::string q2_short = ExtractQ2WorldName(rel_stem);
    const std::string key = resolved_vpath.empty() ? rel_stem : resolved_vpath;

    std::vector<std::string> aliases = { q2_short, rel_stem, key };
    if (!map_prefix.empty()) {
        aliases.push_back(map_prefix + rel_stem);
    }

    canvas_->ClearUvOverlay();
    UpdateUvControlsUi();

    LoadDocument(*orig, key, std::move(aliases), TargetKind::WorldTexture, rel_stem, q2_short,
                 QString("World: %1").arg(QString::fromStdString(q2_short)));

    if (auto live = textures::LiveTextureOverlay::Global().Find(key); live && live->Valid()) {
        base_image_ = *live;
        processed_image_ = base_image_;
        dirty_ = true;
        canvas_->SetImages(original_image_, processed_image_, true);
        UpdateHeaderInfo();
    }

    emit statusMessageRequested(
        QString("Opened world texture '%1' in Texture Studio").arg(QString::fromStdString(q2_short)), 3500);
    return true;
}

bool TextureStudioWidget::OpenModelTexture(
    const std::string& raw_texture_path,
    const std::string& asset_dir,
    const std::string& source_prefix,
    TextureUvOverlay uv_overlay) {
    if (!vfs_ || raw_texture_path.empty()) return false;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    auto loader = GetOrCreateLoader(source_prefix);
    std::string resolved_vpath;
    auto orig = loader->LoadAssetTexture(raw_texture_path, asset_dir, true, false, &resolved_vpath);
    if (!orig || !orig->Valid()) {
        orig = loader->LoadTexture(raw_texture_path, true, false, &resolved_vpath);
    }
    if (!orig || !orig->Valid()) {
        QMessageBox::warning(
            this, "Model Texture Not Found",
            QString("Could not load model texture '%1'.").arg(QString::fromStdString(raw_texture_path)));
        return false;
    }

    const std::string primary_key = resolved_vpath.empty() ? raw_texture_path : resolved_vpath;
    const std::string rel_stem = ExtractModRelativeStem(vfs_, primary_key);

    std::vector<std::string> aliases = { primary_key, raw_texture_path, rel_stem };
    if (!asset_dir.empty()) {
        aliases.push_back(asset_dir + std::string(util::FileName(raw_texture_path)));
    }

    if (!uv_overlay.Empty()) {
        canvas_->SetUvOverlay(std::move(uv_overlay));
    } else {
        canvas_->ClearUvOverlay();
    }
    UpdateUvControlsUi();

    LoadDocument(*orig, primary_key, std::move(aliases), TargetKind::ModelSkin, rel_stem, {},
                 QString("Model: %1").arg(QString::fromStdString(primary_key)));

    if (auto live = textures::LiveTextureOverlay::Global().Find(primary_key); live && live->Valid()) {
        base_image_ = *live;
        processed_image_ = base_image_;
        dirty_ = true;
        canvas_->SetImages(original_image_, processed_image_, true);
        UpdateHeaderInfo();
    }

    emit statusMessageRequested(
        QString("Opened model texture '%1' with UV overlay").arg(ToQString(util::FileName(primary_key))), 3500);
    return true;
}

void TextureStudioWidget::LoadDocument(
    const textures::RgbaImage& original_img,
    const std::string& primary_key,
    std::vector<std::string> aliases,
    TargetKind kind,
    const std::string& mod_rel_stem,
    const std::string& q2_world_name,
    const QString& display_title) {
    StopExternalWatch();
    undo_history_.Clear();

    has_document_ = true;
    dirty_ = false;
    target_kind_ = kind;
    active_key_ = textures::LiveTextureOverlay::CanonicalKey(primary_key);
    active_aliases_ = std::move(aliases);
    mod_rel_stem_ = mod_rel_stem;
    q2_world_name_ = q2_world_name;
    document_title_ = display_title;

    original_image_ = original_img;
    base_image_ = original_img;
    processed_image_ = original_img;

    ResetFilterParamsUi();
    canvas_->SetImages(original_image_, processed_image_, true);
    UpdateHeaderInfo();
    UpdateHistoryButtons();

    emit studioStatusUpdated(
        QString("Texture Studio | %1 (%2x%3)")
            .arg(document_title_)
            .arg(processed_image_.width)
            .arg(processed_image_.height));
}

void TextureStudioWidget::ClearDocument() {
    StopExternalWatch();
    undo_history_.Clear();
    has_document_ = false;
    dirty_ = false;
    active_key_.clear();
    active_aliases_.clear();
    mod_rel_stem_.clear();
    q2_world_name_.clear();
    document_title_.clear();
    original_image_ = {};
    base_image_ = {};
    processed_image_ = {};
    canvas_->Clear();
    UpdateHistoryButtons();
    UpdateHeaderInfo();
}

void TextureStudioWidget::ResetFilterParamsUi() {
    filter_params_ = textures::TextureFilterParams{};
    filter_params_.tile_seamless = (target_kind_ == TargetKind::WorldTexture);
    SyncFilterControlsFromParams();
}

void TextureStudioWidget::SyncFilterControlsFromParams() {
    updating_ui_ = true;
    const int midx = upscale_method_combo_->findData(static_cast<int>(filter_params_.upscale_method));
    upscale_method_combo_->setCurrentIndex(midx >= 0 ? midx : 0);

    const int fidx = upscale_factor_combo_->findData(filter_params_.upscale_factor);
    upscale_factor_combo_->setCurrentIndex(fidx >= 0 ? fidx : 1);

    const bool fixed_xbr = (filter_params_.upscale_method == textures::UpscaleMethod::EdgeXbr2x ||
                            filter_params_.upscale_method == textures::UpscaleMethod::EdgeXbr3x ||
                            filter_params_.upscale_method == textures::UpscaleMethod::EdgeXbr4x ||
                            filter_params_.upscale_method == textures::UpscaleMethod::None);
    upscale_factor_combo_->setEnabled(!fixed_xbr);

    seamless_filter_check_->setChecked(filter_params_.tile_seamless);
    cas_spin_->setValue(filter_params_.cas_strength);
    cas_slider_->setValue(static_cast<int>(std::lround(filter_params_.cas_strength * 100.0f)));
    unsharp_amt_spin_->setValue(filter_params_.unsharp_amount);
    unsharp_rad_spin_->setValue(filter_params_.unsharp_radius);
    unsharp_thr_spin_->setValue(filter_params_.unsharp_threshold);

    bright_spin_->setValue(filter_params_.brightness);
    contrast_spin_->setValue(filter_params_.contrast);
    gamma_spin_->setValue(filter_params_.gamma);
    sat_spin_->setValue(filter_params_.saturation);
    hue_spin_->setValue(filter_params_.hue_shift_deg);
    tint_r_spin_->setValue(filter_params_.tint_rgb.r);
    tint_g_spin_->setValue(filter_params_.tint_rgb.g);
    tint_b_spin_->setValue(filter_params_.tint_rgb.b);
    auto_levels_check_->setChecked(filter_params_.auto_levels);
    invert_rgb_check_->setChecked(filter_params_.invert_rgb);
    quantize_q2_check_->setChecked(filter_params_.quantize_q2_palette);
    updating_ui_ = false;
}

textures::TextureFilterParams TextureStudioWidget::ReadFilterParamsFromUi() const {
    textures::TextureFilterParams p;
    p.upscale_method = static_cast<textures::UpscaleMethod>(upscale_method_combo_->currentData().toInt());
    p.upscale_factor = upscale_factor_combo_->currentData().toInt();
    p.tile_seamless = seamless_filter_check_->isChecked();
    p.cas_strength = static_cast<float>(cas_spin_->value());
    p.unsharp_amount = static_cast<float>(unsharp_amt_spin_->value());
    p.unsharp_radius = static_cast<float>(unsharp_rad_spin_->value());
    p.unsharp_threshold = unsharp_thr_spin_->value();

    p.brightness = static_cast<float>(bright_spin_->value());
    p.contrast = static_cast<float>(contrast_spin_->value());
    p.gamma = static_cast<float>(gamma_spin_->value());
    p.saturation = static_cast<float>(sat_spin_->value());
    p.hue_shift_deg = static_cast<float>(hue_spin_->value());
    p.tint_rgb = glm::vec3(
        static_cast<float>(tint_r_spin_->value()),
        static_cast<float>(tint_g_spin_->value()),
        static_cast<float>(tint_b_spin_->value()));
    p.auto_levels = auto_levels_check_->isChecked();
    p.invert_rgb = invert_rgb_check_->isChecked();
    p.quantize_q2_palette = quantize_q2_check_->isChecked();
    return p;
}

void TextureStudioWidget::RecomputeProcessedImage(bool immediate_live_push) {
    if (!has_document_ || !base_image_.Valid()) return;

    const textures::Palette* pal = filter_params_.quantize_q2_palette ? &ActivePalette() : nullptr;
    processed_image_ = textures::TextureProcessor::Process(base_image_, filter_params_, pal);
    canvas_->SetProcessedImage(processed_image_);
    UpdateHeaderInfo();

    if (live_preview_enabled_ && !active_key_.empty()) {
        if (immediate_live_push) {
            live_debounce_timer_->stop();
            PushLiveOverlayNow();
        } else {
            live_debounce_timer_->start();
        }
    }
}

void TextureStudioWidget::PushLiveOverlayNow() {
    if (!has_document_ || !live_preview_enabled_ || active_key_.empty() || !processed_image_.Valid()) {
        return;
    }
    const bool was_live = textures::LiveTextureOverlay::Global().Contains(active_key_);
    textures::LiveTextureOverlay::Global().Set(active_key_, processed_image_, active_aliases_);
    emit liveTextureChanged(QString::fromStdString(active_key_));
    if (!was_live) {
        PopulateCatalog();
    }
    UpdateHeaderInfo();
}

void TextureStudioWidget::OnPaintCommitted(
    const textures::RgbaImage& before,
    const textures::RgbaImage& after,
    const textures::PixelRect& dirty_rect,
    const QString& label) {
    if (!has_document_ || !after.Valid()) return;

    if (filter_params_.IsIdentity()) {
        undo_history_.PushPatch(
            label.toStdString(),
            before,
            after,
            dirty_rect,
            filter_params_,
            filter_params_);
        base_image_ = after;
    } else {
        // Если поверх базы висели активные фильтры, атомарно запекаем их в этот шаг Undo
        const textures::TextureFilterParams prev_filters = filter_params_;
        const bool keep_seamless = filter_params_.tile_seamless;
        filter_params_ = textures::TextureFilterParams{};
        filter_params_.tile_seamless = keep_seamless;
        SyncFilterControlsFromParams();

        undo_history_.PushFull(
            (label + " (baked filters)").toStdString(),
            base_image_,
            after,
            prev_filters,
            filter_params_);
        base_image_ = after;
    }

    processed_image_ = base_image_;
    dirty_ = true;

    if (color_panel_ &&
        (canvas_->Tool() == TextureCanvasTool::Pencil ||
         canvas_->Tool() == TextureCanvasTool::Brush ||
         canvas_->Tool() == TextureCanvasTool::FillBucket)) {
        color_panel_->AddRecentColor(color_panel_->ForegroundColor());
    }

    UpdateHistoryButtons();
    UpdateHeaderInfo();
    if (live_preview_enabled_) {
        live_debounce_timer_->start();
    }
}

void TextureStudioWidget::OnUndo() {
    if (!has_document_) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CancelFloatingLayer();
        return;
    }
    if (!undo_history_.CanUndo()) return;

    std::string label;
    if (!undo_history_.Undo(base_image_, &filter_params_, &label)) {
        return;
    }
    SyncFilterControlsFromParams();
    dirty_ = true;
    RecomputeProcessedImage(true);
    UpdateHistoryButtons();
    emit statusMessageRequested("Undo: " + QString::fromStdString(label), 2500);
}

void TextureStudioWidget::OnRedo() {
    if (!has_document_) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }
    if (!undo_history_.CanRedo()) return;

    std::string label;
    if (!undo_history_.Redo(base_image_, &filter_params_, &label)) {
        return;
    }
    SyncFilterControlsFromParams();
    dirty_ = true;
    RecomputeProcessedImage(true);
    UpdateHistoryButtons();
    emit statusMessageRequested("Redo: " + QString::fromStdString(label), 2500);
}

void TextureStudioWidget::UpdateHistoryButtons() {
    const bool can_u = undo_history_.CanUndo();
    const bool can_r = undo_history_.CanRedo();
    undo_btn_->setEnabled(can_u);
    redo_btn_->setEnabled(can_r);

    if (can_u) {
        undo_btn_->setToolTip(
            QString("Undo: %1 (Ctrl+Z)\nHistory: %2 step(s), %3 KB")
                .arg(ToQString(undo_history_.NextUndoLabel()))
                .arg(undo_history_.UndoCount())
                .arg((undo_history_.EstimatedMemoryBytes() + 1023U) / 1024U));
    } else {
        undo_btn_->setToolTip("Undo (Ctrl+Z)");
    }

    if (can_r) {
        redo_btn_->setToolTip(
            QString("Redo: %1 (Ctrl+Y / Ctrl+Shift+Z)").arg(ToQString(undo_history_.NextRedoLabel())));
    } else {
        redo_btn_->setToolTip("Redo (Ctrl+Y / Ctrl+Shift+Z)");
    }
}

void TextureStudioWidget::UpdateHeaderInfo() {
    if (!has_document_) {
        doc_info_label_->setText("No texture open — select from catalog, Model Studio / Map Viewer, or paste (Ctrl+V)");
        save_mod_btn_->setEnabled(false);
        revert_btn_->setEnabled(false);
        return;
    }

    const bool is_live = textures::LiveTextureOverlay::Global().Contains(active_key_);
    const bool is_mod = vfs_ && !active_key_.empty() && vfs_->IsWorkspaceOverride(active_key_);
    QString dims = QString("%1x%2").arg(processed_image_.width).arg(processed_image_.height);
    if (processed_image_.width != original_image_.width || processed_image_.height != original_image_.height) {
        dims = QString("%1x%2 -> %3x%4")
        .arg(original_image_.width).arg(original_image_.height)
            .arg(processed_image_.width).arg(processed_image_.height);
    }

    QString html = QString("<b>%1</b>  |  %2").arg(document_title_.toHtmlEscaped(), dims);
    if (is_live) {
        html += "  " + ResourceStatusStyle::HtmlBadge(ResourceModState::LiveUnsaved);
    } else if (is_mod) {
        html += "  " + ResourceStatusStyle::HtmlBadge(ResourceModState::ModOverride);
    } else if (dirty_) {
        html += "  <span style='color:#fbbf24;'><b>[Modified]</b></span>";
    }
    if (!ext_temp_file_.isEmpty()) {
        html += "  <span style='color:#38bdf8;'>[External Watch]</span>";
    }
    doc_info_label_->setText(html);

    save_mod_btn_->setEnabled(true);
    revert_btn_->setEnabled(dirty_ || is_live);
}

void TextureStudioWidget::UpdateUvControlsUi() {
    const bool has_uv = canvas_->HasUvOverlay();
    uv_mesh_check_->setEnabled(has_uv);
    uv_verts_check_->setEnabled(has_uv);
    uv_submesh_combo_->setEnabled(has_uv);
    uv_opacity_slider_->setEnabled(has_uv);
    uv_color_btn_->setEnabled(has_uv);
    copy_uv_btn_->setEnabled(has_uv);
    export_uv_btn_->setEnabled(has_uv);
    clear_uv_btn_->setEnabled(has_uv);

    QSignalBlocker b(uv_submesh_combo_);
    uv_submesh_combo_->clear();
    if (!has_uv) {
        uv_status_label_->setText("No model UV attached.\nUse 'Edit in Texture Studio' in Model Studio to show UV vertices.");
        return;
    }

    const auto& ov = canvas_->UvOverlay();
    std::size_t total_verts = 0;
    std::size_t total_tris = 0;
    uv_submesh_combo_->addItem("All Submeshes", -1);
    for (int i = 0; i < static_cast<int>(ov.submeshes.size()); ++i) {
        const auto& sub = ov.submeshes[static_cast<std::size_t>(i)];
        total_verts += sub.uvs.size();
        total_tris += sub.indices.size() / 3U;
        const QString nm = sub.name.empty()
                               ? QString("Submesh #%1").arg(i)
                               : QString::fromStdString(sub.name);
        uv_submesh_combo_->addItem(QString("%1 (%2 verts)").arg(nm).arg(sub.uvs.size()), i);
    }

    const int fidx = uv_submesh_combo_->findData(ov.active_submesh_filter);
    uv_submesh_combo_->setCurrentIndex(fidx >= 0 ? fidx : 0);

    uv_status_label_->setText(
        QString("<b>%1</b><br>Submeshes: %2 | UV Vertices: %3 | Tris: %4")
            .arg(QString::fromStdString(ov.model_label).toHtmlEscaped())
            .arg(ov.submeshes.size())
            .arg(total_verts)
            .arg(total_tris));
}

void TextureStudioWidget::OnCopyToClipboard() {
    if (auto* le = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
        le->copy();
        return;
    }
    if (!has_document_ || !processed_image_.Valid()) return;

    const textures::RgbaImage region = canvas_->CopyActiveRegion();
    if (!region.Valid()) return;

    if (auto* cb = QApplication::clipboard()) {
        cb->setImage(TextureCanvasWidget::RgbaToQImage(region));
        const bool is_partial = canvas_->HasSelection() || canvas_->HasFloatingLayer();
        emit statusMessageRequested(
            QString("Copied %1 (%2x%3) to clipboard")
                .arg(is_partial ? "selection" : "texture")
                .arg(region.width).arg(region.height),
            3000);
    }
}

void TextureStudioWidget::OnCutToClipboard() {
    if (auto* le = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
        le->cut();
        return;
    }
    if (!has_document_ || !processed_image_.Valid()) return;

    const auto cut_img = canvas_->CutActiveRegion();
    if (!cut_img || !cut_img->Valid()) return;

    if (auto* cb = QApplication::clipboard()) {
        cb->setImage(TextureCanvasWidget::RgbaToQImage(*cut_img));
        emit statusMessageRequested(
            QString("Cut %1x%2 region to clipboard").arg(cut_img->width).arg(cut_img->height),
            3000);
    }
}

void TextureStudioWidget::OnPasteFromClipboard(bool replace_whole_base) {
    if (auto* le = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
        le->paste();
        return;
    }
    auto* cb = QApplication::clipboard();
    if (!cb) return;
    const QImage img = cb->image();
    if (img.isNull()) {
        emit statusMessageRequested("Clipboard does not contain an image", 2500);
        return;
    }
    const auto rgba = TextureCanvasWidget::QImageToRgba(img);
    if (!rgba.Valid()) return;

    if (!has_document_ || replace_whole_base) {
        ApplyImportedImage(rgba, "Paste Replace Base", !has_document_);
        return;
    }

    canvas_->BeginFloatingPaste(rgba);
    emit statusMessageRequested(
        QString("Pasted %1x%2 floating fragment (drag / arrows, Enter to commit, Esc to cancel)")
            .arg(rgba.width).arg(rgba.height),
        4000);
}

std::optional<textures::RgbaImage> TextureStudioWidget::DecodeLocalImageFile(const QString& local_path) {
    const QString ext = QFileInfo(local_path).suffix().toLower();
    if (ext == "dds" || ext == "wal" || ext == "pcx") {
        QFile f(local_path);
        if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
        const QByteArray raw = f.readAll();
        std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(raw.constData()),
                                         static_cast<std::size_t>(raw.size()));
        if (ext == "dds") return textures::DdsLoader::Decode(bytes);
        if (ext == "wal") return textures::WalLoader::Decode(bytes, ActivePalette());
        return textures::PcxLoader::Decode(bytes, ActivePalette());
    }

    QImage img(local_path);
    if (img.isNull()) return std::nullopt;
    return TextureCanvasWidget::QImageToRgba(img);
}

void TextureStudioWidget::ApplyImportedImage(
    const textures::RgbaImage& img,
    const QString& label,
    bool as_new_standalone) {
    if (!img.Valid()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CancelFloatingLayer();
    }

    if (as_new_standalone || !has_document_) {
        LoadDocument(img, "custom_texture", {}, TargetKind::Standalone, "textures/custom_texture",
                     "custom_texture", label);
        dirty_ = true;
        UpdateHeaderInfo();
        emit statusMessageRequested(
            QString("Opened %1 (%2x%3)").arg(label).arg(img.width).arg(img.height), 3500);
        return;
    }

    const textures::RgbaImage prev_base = base_image_;
    const textures::TextureFilterParams prev_filters = filter_params_;
    base_image_ = img;
    const bool keep_seamless = filter_params_.tile_seamless;
    filter_params_ = textures::TextureFilterParams{};
    filter_params_.tile_seamless = keep_seamless;
    SyncFilterControlsFromParams();

    undo_history_.PushFull(label.toStdString(), prev_base, base_image_, prev_filters, filter_params_);
    UpdateHistoryButtons();
    dirty_ = true;
    RecomputeProcessedImage(true);
    emit statusMessageRequested(
        QString("Replaced base layer via %1 (%2x%3)").arg(label).arg(img.width).arg(img.height), 3500);
}

void TextureStudioWidget::OnImportFromFile() {
    const QString chosen = QFileDialog::getOpenFileName(
        this,
        "Import Texture Image",
        {},
        "Images (*.png *.tga *.jpg *.jpeg *.bmp *.dds *.wal *.pcx);;All Files (*.*)");
    if (chosen.isEmpty()) return;

    if (auto img = DecodeLocalImageFile(chosen); img && img->Valid()) {
        ApplyImportedImage(*img, "Import: " + QFileInfo(chosen).fileName(), !has_document_);
    } else {
        QMessageBox::warning(this, "Import Failed", "Could not decode image:\n" + chosen);
    }
}

void TextureStudioWidget::OnExportToFile() {
    if (!has_document_ || !processed_image_.Valid()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    const QString default_name = SanitizeFilename(
                                     QString::fromStdString(std::string(util::FileStem(mod_rel_stem_)))) + ".png";
    const QString chosen = QFileDialog::getSaveFileName(
        this,
        "Export Processed Texture",
        default_name,
        "PNG Image (*.png);;Quake II WAL (*.wal);;Quake II PCX 8-bit (*.pcx);;JPEG Image (*.jpg);;BMP Image (*.bmp)");
    if (chosen.isEmpty()) return;

    try {
        const std::filesystem::path out_p(chosen.toStdU16String());
        const QString ext = QFileInfo(chosen).suffix().toLower();
        if (ext == "wal") {
            const std::uint32_t bw = original_image_.Valid() ? original_image_.width : processed_image_.width;
            const std::uint32_t bh = original_image_.Valid() ? original_image_.height : processed_image_.height;
            textures::WalWriter::SaveToFile(
                out_p, processed_image_, ActivePalette(), q2_world_name_, bw, bh, 0, 0, 0);
        } else if (ext == "pcx") {
            textures::TextureAtlasPacker::SavePcx8(out_p, processed_image_, ActivePalette());
        } else if (ext == "png") {
            textures::TextureAtlasPacker::SavePng(out_p, processed_image_);
        } else {
            const QImage qimg = TextureCanvasWidget::RgbaToQImage(processed_image_);
            if (!qimg.save(chosen)) {
                throw std::runtime_error("QImage::save failed");
            }
        }
        emit statusMessageRequested("Exported texture: " + chosen, 4000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Export Failed", QString::fromUtf8(ex.what()));
    }
}

void TextureStudioWidget::OnSaveToModOverride() {
    if (!has_document_ || !processed_image_.Valid()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    if (target_kind_ == TargetKind::Standalone || mod_rel_stem_.empty()) {
        OnExportToFile();
        return;
    }

    try {
        const std::filesystem::path ws_root = WorkspaceRootDir();
        const std::filesystem::path png_path = ws_root / Utf8ToPath(mod_rel_stem_ + ".png");
        textures::TextureAtlasPacker::SavePng(png_path, processed_image_);

        QString extra_note;
        if (export_classic_pair_check_->isChecked()) {
            if (target_kind_ == TargetKind::WorldTexture && !q2_world_name_.empty()) {
                std::uint32_t bw = original_image_.width;
                std::uint32_t bh = original_image_.height;
                if (vfs_) {
                    const glm::vec2 base_sz = GetOrCreateLoader({})->ResolveBaseSize(q2_world_name_);
                    if (base_sz.x >= 8.0f && base_sz.y >= 8.0f) {
                        bw = static_cast<std::uint32_t>(std::lround(base_sz.x));
                        bh = static_cast<std::uint32_t>(std::lround(base_sz.y));
                    }
                }
                const std::filesystem::path wal_path = ws_root / Utf8ToPath(mod_rel_stem_ + ".wal");
                textures::WalWriter::SaveToFile(
                    wal_path, processed_image_, ActivePalette(), q2_world_name_, bw, bh, 0, 0, 0);
                extra_note = " + .wal";
            } else if (target_kind_ == TargetKind::ModelSkin) {
                const std::filesystem::path pcx_path = ws_root / Utf8ToPath(mod_rel_stem_ + ".pcx");
                textures::TextureAtlasPacker::SavePcx8(pcx_path, processed_image_, ActivePalette());
                extra_note = " + .pcx";
            }
        }

        original_image_ = processed_image_;
        base_image_ = processed_image_;
        ResetFilterParamsUi();
        dirty_ = false;
        canvas_->SetImages(original_image_, processed_image_, false);

        if (!active_key_.empty()) {
            textures::LiveTextureOverlay::Global().Remove(active_key_);
        }

        UpdateHeaderInfo();
        emit textureSavedToMod(PathToQString(png_path), QString::fromStdString(active_key_));
        emit liveTextureChanged(QString::fromStdString(active_key_));
        emit statusMessageRequested(
            QString("Saved mod override: %1%2").arg(PathToQString(png_path), extra_note), 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Save to Mod Failed", QString::fromUtf8(ex.what()));
    }
}

void TextureStudioWidget::OnRevertToOriginal() {
    if (!has_document_) return;
    StopExternalWatch();
    if (canvas_->HasFloatingLayer()) {
        canvas_->CancelFloatingLayer();
    }

    const textures::RgbaImage prev_base = base_image_;
    const textures::TextureFilterParams prev_filters = filter_params_;
    base_image_ = original_image_;
    ResetFilterParamsUi();
    processed_image_ = original_image_;
    dirty_ = false;

    undo_history_.PushFull("Revert to Original", prev_base, base_image_, prev_filters, filter_params_);
    UpdateHistoryButtons();
    canvas_->SetImages(original_image_, processed_image_, false);

    if (!active_key_.empty()) {
        textures::LiveTextureOverlay::Global().Remove(active_key_);
        emit liveTextureChanged(QString::fromStdString(active_key_));
    }

    UpdateHeaderInfo();
    PopulateCatalog();
    emit statusMessageRequested("Reverted texture to original VFS version", 3500);
}

void TextureStudioWidget::OnBakeFiltersIntoBase() {
    if (!has_document_ || filter_params_.IsIdentity()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    const textures::RgbaImage prev_base = base_image_;
    const textures::TextureFilterParams prev_filters = filter_params_;
    base_image_ = processed_image_;
    const bool keep_seamless = filter_params_.tile_seamless;
    filter_params_ = textures::TextureFilterParams{};
    filter_params_.tile_seamless = keep_seamless;
    SyncFilterControlsFromParams();

    undo_history_.PushFull("Bake Filters", prev_base, base_image_, prev_filters, filter_params_);
    UpdateHistoryButtons();
    dirty_ = true;
    UpdateHeaderInfo();
    emit statusMessageRequested("Baked filter stack into base layer", 3000);
}

void TextureStudioWidget::StopExternalWatch() {
    if (ext_reload_timer_) ext_reload_timer_->stop();
    if (ext_watcher_ && !ext_watcher_->files().isEmpty()) {
        ext_watcher_->removePaths(ext_watcher_->files());
    }
    ext_temp_file_.clear();
}

void TextureStudioWidget::OnEditExternally() {
    if (!has_document_ || !processed_image_.Valid()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    StopExternalWatch();
    const QString temp_dir = QDir::tempPath() + "/dequake_studio_ext";
    QDir().mkpath(temp_dir);

    const QString stem = SanitizeFilename(
        QString::fromStdString(std::string(util::FileStem(mod_rel_stem_))));
    ext_temp_file_ = temp_dir + "/" + stem + ".png";

    try {
        textures::TextureAtlasPacker::SavePng(
            std::filesystem::path(ext_temp_file_.toStdU16String()), processed_image_);

        QString uv_note;
        if (canvas_->HasUvOverlay()) {
            const QImage uv_img = canvas_->RenderUvGuideImage(
                static_cast<int>(processed_image_.width),
                static_cast<int>(processed_image_.height));
            if (!uv_img.isNull()) {
                const QString uv_path = temp_dir + "/" + stem + "_uv.png";
                uv_img.save(uv_path, "PNG");
                uv_note = " (UV guide saved alongside as " + stem + "_uv.png)";
            }
        }

        ext_watcher_->addPath(ext_temp_file_);
        QDesktopServices::openUrl(QUrl::fromLocalFile(ext_temp_file_));
        UpdateHeaderInfo();
        emit statusMessageRequested(
            "Watching external file for Ctrl+S: " + ext_temp_file_ + uv_note, 6000);
    } catch (const std::exception& ex) {
        ext_temp_file_.clear();
        QMessageBox::warning(this, "Edit Externally Failed", QString::fromUtf8(ex.what()));
    }
}

void TextureStudioWidget::OnExternalFileChanged() {
    if (ext_temp_file_.isEmpty() || !has_document_) return;

    if (QFileInfo::exists(ext_temp_file_) && !ext_watcher_->files().contains(ext_temp_file_)) {
        ext_watcher_->addPath(ext_temp_file_);
    }

    if (auto img = DecodeLocalImageFile(ext_temp_file_); img && img->Valid()) {
        ApplyImportedImage(*img, "External Editor Sync", false);
    }
}

void TextureStudioWidget::ApplyBaseTransform(const QString& label, const textures::RgbaImage& transformed) {
    if (!has_document_ || !transformed.Valid()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    const textures::RgbaImage prev_base = base_image_;
    base_image_ = transformed;
    undo_history_.PushFull(label.toStdString(), prev_base, base_image_, filter_params_, filter_params_);
    UpdateHistoryButtons();
    dirty_ = true;
    RecomputeProcessedImage(true);
    emit statusMessageRequested("Applied: " + label, 2500);
}

void TextureStudioWidget::OnResizeBaseDialog() {
    if (!has_document_) return;

    QDialog dlg(this);
    dlg.setWindowTitle("Resize Base Image");
    auto* form = new QFormLayout(&dlg);

    auto* w_spin = new QSpinBox(&dlg);
    w_spin->setRange(16, 4096);
    w_spin->setValue(static_cast<int>(base_image_.width));
    w_spin->setMinimumWidth(108);
    auto* h_spin = new QSpinBox(&dlg);
    h_spin->setRange(16, 4096);
    h_spin->setValue(static_cast<int>(base_image_.height));
    h_spin->setMinimumWidth(108);

    auto* method_combo = new QComboBox(&dlg);
    method_combo->addItem("Catmull-Rom", static_cast<int>(textures::UpscaleMethod::CatmullRom));
    method_combo->addItem("Mitchell", static_cast<int>(textures::UpscaleMethod::Mitchell));
    method_combo->addItem("Bilinear", static_cast<int>(textures::UpscaleMethod::Bilinear));
    method_combo->addItem("Nearest", static_cast<int>(textures::UpscaleMethod::Nearest));

    form->addRow("Width:", w_spin);
    form->addRow("Height:", h_spin);
    form->addRow("Filter:", method_combo);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    const auto m = static_cast<textures::UpscaleMethod>(method_combo->currentData().toInt());
    const auto resized = textures::TextureProcessor::Resize(
        base_image_,
        static_cast<std::uint32_t>(w_spin->value()),
        static_cast<std::uint32_t>(h_spin->value()),
        m,
        seamless_filter_check_->isChecked());
    ApplyBaseTransform(
        QString("Resize %1x%2").arg(w_spin->value()).arg(h_spin->value()), resized);
}

void TextureStudioWidget::OnGeneratePbrMap(int map_kind) {
    if (!has_document_ || !processed_image_.Valid()) return;
    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    textures::RgbaImage generated;
    std::string suffix;
    if (map_kind == 0) {
        textures::NormalMapParams np;
        np.strength = static_cast<float>(normal_str_spin_->value());
        np.invert_y = normal_invert_y_check_->isChecked();
        np.tile_seamless = seamless_filter_check_->isChecked();
        generated = textures::TextureProcessor::GenerateNormalMap(processed_image_, np);
        suffix = "_normal";
    } else if (map_kind == 1) {
        generated = textures::TextureProcessor::GenerateRoughnessMap(
            processed_image_,
            static_cast<float>(rough_base_spin_->value()),
            static_cast<float>(rough_contrast_spin_->value()),
            rough_invert_check_->isChecked());
        suffix = "_roughness";
    } else {
        generated = textures::TextureProcessor::GenerateHeightMap(processed_image_);
        suffix = "_height";
    }

    if (!generated.Valid()) return;

    const std::filesystem::path default_path = (!mod_rel_stem_.empty())
                                                   ? (WorkspaceRootDir() / Utf8ToPath(mod_rel_stem_ + suffix + ".png"))
                                                   : (std::filesystem::current_path() / ("texture" + suffix + ".png"));
    if (default_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(default_path.parent_path(), ec);
    }

    const QString chosen = QFileDialog::getSaveFileName(
        this,
        QString("Save Generated %1 Map").arg(QString::fromStdString(suffix)),
        PathToQString(default_path),
        "PNG Image (*.png)");
    if (chosen.isEmpty()) return;

    try {
        textures::TextureAtlasPacker::SavePng(std::filesystem::path(chosen.toStdU16String()), generated);
        emit statusMessageRequested("Saved PBR map: " + chosen, 4500);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Save PBR Map Failed", QString::fromUtf8(ex.what()));
    }
}

void TextureStudioWidget::OnCopyUvGuide() {
    if (!has_document_ || !canvas_->HasUvOverlay()) return;
    const QImage uv_img = canvas_->RenderUvGuideImage(
        static_cast<int>(processed_image_.width),
        static_cast<int>(processed_image_.height));
    if (!uv_img.isNull()) {
        if (auto* cb = QApplication::clipboard()) {
            cb->setImage(uv_img);
            emit statusMessageRequested("Copied transparent UV guide PNG to clipboard", 3000);
        }
    }
}

void TextureStudioWidget::OnExportUvGuide() {
    if (!has_document_ || !canvas_->HasUvOverlay()) return;
    const QImage uv_img = canvas_->RenderUvGuideImage(
        static_cast<int>(processed_image_.width),
        static_cast<int>(processed_image_.height));
    if (uv_img.isNull()) return;

    const QString default_name = SanitizeFilename(
                                     QString::fromStdString(std::string(util::FileStem(mod_rel_stem_)))) + "_uv.png";
    const QString chosen = QFileDialog::getSaveFileName(
        this, "Export Transparent UV Guide", default_name, "PNG Image (*.png)");
    if (chosen.isEmpty()) return;

    if (uv_img.save(chosen, "PNG")) {
        emit statusMessageRequested("Exported UV guide: " + chosen, 4000);
    } else {
        QMessageBox::warning(this, "Export UV Failed", "Could not save UV guide to:\n" + chosen);
    }
}

void TextureStudioWidget::OnBrowseAiExecutable() {
    const QString chosen = QFileDialog::getOpenFileName(
        this,
        "Locate realesrgan-ncnn-vulkan Executable",
        ai_exe_edit_->text(),
        "Executables (*.exe);;All Files (*.*)");
    if (!chosen.isEmpty()) {
        ai_exe_edit_->setText(chosen);
        QSettings settings("Dequake", "DequakeStudio");
        settings.setValue("texture_studio/realesrgan_exe", chosen);
    }
}

void TextureStudioWidget::OnRunAiUpscale() {
    if (!has_document_ || !base_image_.Valid()) return;
    if (ai_process_ && ai_process_->state() != QProcess::NotRunning) {
        ai_process_->kill();
        ai_status_label_->setText("AI upscale cancelled.");
        return;
    }

    const QString exe = ai_exe_edit_->text().trimmed();
    if (exe.isEmpty() || !QFileInfo::exists(exe)) {
        QMessageBox::information(
            this,
            "AI Upscaler Binary Not Set",
            "Specify the path to realesrgan-ncnn-vulkan.exe first.\n"
            "You can download the prebuilt Vulkan CLI binary from GitHub (xinntao/Real-ESRGAN-ncnn-vulkan).");
        return;
    }

    if (canvas_->HasFloatingLayer()) {
        canvas_->CommitFloatingLayer();
    }

    const QString model = ai_model_combo_->currentText().trimmed();
    const int scale = ai_scale_combo_->currentData().toInt();

    QSettings settings("Dequake", "DequakeStudio");
    settings.setValue("texture_studio/realesrgan_exe", exe);
    settings.setValue("texture_studio/realesrgan_model", model);

    const QString temp_dir = QDir::tempPath() + "/dequake_studio_ai";
    QDir().mkpath(temp_dir);
    ai_temp_in_ = temp_dir + "/ai_in.png";
    ai_temp_out_ = temp_dir + "/ai_out.png";
    QFile::remove(ai_temp_out_);

    try {
        textures::TextureAtlasPacker::SavePng(
            std::filesystem::path(ai_temp_in_.toStdU16String()), processed_image_);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "AI Upscale Error", QString::fromUtf8(ex.what()));
        return;
    }

    if (!ai_process_) {
        ai_process_ = new QProcess(this);
        connect(ai_process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &TextureStudioWidget::OnAiProcessFinished);
    }

    QStringList args;
    args << "-i" << ai_temp_in_
         << "-o" << ai_temp_out_
         << "-s" << QString::number(scale)
         << "-f" << "png";
    if (!model.isEmpty()) {
        args << "-n" << model;
    }

    ai_process_->setWorkingDirectory(QFileInfo(exe).absolutePath());
    ai_run_btn_->setText("Cancel AI Upscale...");
    ai_status_label_->setText(QString("Running %1 (%2x)...").arg(model).arg(scale));
    ai_process_->start(exe, args);
}

void TextureStudioWidget::OnAiProcessFinished(int exit_code, QProcess::ExitStatus exit_status) {
    ai_run_btn_->setText("Run AI Upscale on Current Image");

    if (exit_status != QProcess::NormalExit || exit_code != 0 || !QFileInfo::exists(ai_temp_out_)) {
        const QString err_txt = ai_process_
                                    ? QString::fromLocal8Bit(ai_process_->readAllStandardError()).trimmed()
                                    : QString{};
        ai_status_label_->setText(
            QString("AI upscale failed (code %1). %2").arg(exit_code).arg(err_txt.left(200)));
        return;
    }

    if (auto img = DecodeLocalImageFile(ai_temp_out_); img && img->Valid()) {
        ai_status_label_->setText(
            QString("AI upscale complete: %1x%2").arg(img->width).arg(img->height));
        ApplyImportedImage(*img, "AI Upscale (" + ai_model_combo_->currentText() + ")", false);
    } else {
        ai_status_label_->setText("AI upscale finished, but output PNG could not be decoded.");
    }
}

} // namespace dequake::app

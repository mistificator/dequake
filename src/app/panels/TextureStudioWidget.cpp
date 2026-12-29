#include "TextureStudioWidget.hpp"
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
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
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
    UpdateHeaderInfo();
    UpdateHistoryButtons();
    UpdateUvControlsUi();
    UpdateBrushColorButton();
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
    copy_act->setToolTip("Copy processed texture to clipboard (Ctrl+C)");
    connect(copy_act, &QAction::triggered, this, &TextureStudioWidget::OnCopyToClipboard);

    auto* paste_act = toolbar->addAction("Paste");
    paste_act->setToolTip("Paste image from clipboard into base layer (Ctrl+V)");
    connect(paste_act, &QAction::triggered, this, &TextureStudioWidget::OnPasteFromClipboard);

    auto* drag_out_act = toolbar->addAction("Drag Out");
    drag_out_act->setToolTip("Drag current texture directly into Photoshop / Krita / GIMP / Explorer");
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
    undo_btn_->setToolTip("Undo last base change (Ctrl+Z)");
    toolbar->addWidget(undo_btn_);
    connect(undo_btn_, &QPushButton::clicked, this, &TextureStudioWidget::OnUndo);

    redo_btn_ = new QPushButton("Redo", toolbar);
    redo_btn_->setToolTip("Redo (Ctrl+Y)");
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
    channel_combo_->setFixedWidth(68);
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
                UpdateHeaderInfo();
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
    source_filter_combo_->setFixedWidth(98);
    tex_browser_->AddTopFilterWidget(source_filter_combo_);

    category_filter_combo_ = new QComboBox(tex_browser_);
    category_filter_combo_->addItem("All", "");
    category_filter_combo_->addItem("World", "world");
    category_filter_combo_->addItem("Models", "model");
    category_filter_combo_->addItem("UI / Pics", "ui");
    category_filter_combo_->addItem("Live Unsaved", "live");
    category_filter_combo_->setFixedWidth(88);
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

    // --- 2. ЦЕНТРАЛЬНАЯ ПАНЕЛЬ: Холст + нижняя строка координат ---
    auto* center_panel = new QWidget(splitter);
    auto* center_lay = new QVBoxLayout(center_panel);
    center_lay->setContentsMargins(0, 0, 0, 0);
    center_lay->setSpacing(0);

    doc_info_label_ = new QLabel("No texture open", center_panel);
    doc_info_label_->setStyleSheet("QLabel { background: #181c24; color: #cbd5e1; padding: 5px 8px; }");
    center_lay->addWidget(doc_info_label_);

    canvas_ = new TextureCanvasWidget(center_panel);
    center_lay->addWidget(canvas_, 1);

    cursor_info_label_ = new QLabel("LMB: Tool / Pan | RMB: Pick Color | Wheel: Zoom | Space+LMB: Pan", center_panel);
    cursor_info_label_->setStyleSheet(
        "QLabel { background: #181c24; color: #94a3b8; padding: 4px 8px; font-family: Consolas, monospace; font-size: 11px; }");
    center_lay->addWidget(cursor_info_label_);

    // --- 3. ПРАВАЯ ПАНЕЛЬ: Enhance | Tools & UV | AI & PBR ---
    right_tabs_ = new QTabWidget(splitter);

    // === Вкладка 1: Enhance (Upscale / Sharpen / Color) ===
    auto* enh_scroll = new QScrollArea(right_tabs_);
    enh_scroll->setWidgetResizable(true);
    auto* enh_widget = new QWidget(enh_scroll);
    auto* enh_lay = new QVBoxLayout(enh_widget);
    enh_lay->setContentsMargins(6, 6, 6, 6);
    enh_lay->setSpacing(8);

    // Блок апскейла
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

    // Блок резкости
    auto* shp_group = new QGroupBox("Sharpening (FidelityFX CAS & Unsharp)", enh_widget);
    auto* shp_form = new QFormLayout(shp_group);

    auto* cas_row = new QHBoxLayout();
    cas_slider_ = new QSlider(Qt::Horizontal, shp_group);
    cas_slider_->setRange(0, 100);
    cas_spin_ = new QDoubleSpinBox(shp_group);
    cas_spin_->setRange(0.0, 1.0);
    cas_spin_->setSingleStep(0.05);
    cas_spin_->setDecimals(2);
    cas_spin_->setFixedWidth(64);
    cas_row->addWidget(cas_slider_, 1);
    cas_row->addWidget(cas_spin_);
    shp_form->addRow("CAS Strength:", cas_row);

    unsharp_amt_spin_ = new QDoubleSpinBox(shp_group);
    unsharp_amt_spin_->setRange(0.0, 2.5);
    unsharp_amt_spin_->setSingleStep(0.1);
    unsharp_amt_spin_->setDecimals(2);
    shp_form->addRow("Unsharp Amount:", unsharp_amt_spin_);

    unsharp_rad_spin_ = new QDoubleSpinBox(shp_group);
    unsharp_rad_spin_->setRange(0.5, 5.0);
    unsharp_rad_spin_->setSingleStep(0.2);
    unsharp_rad_spin_->setDecimals(1);
    unsharp_rad_spin_->setValue(1.2);
    shp_form->addRow("Unsharp Radius:", unsharp_rad_spin_);

    unsharp_thr_spin_ = new QSpinBox(shp_group);
    unsharp_thr_spin_->setRange(0, 64);
    unsharp_thr_spin_->setValue(0);
    shp_form->addRow("Unsharp Thresh:", unsharp_thr_spin_);

    enh_lay->addWidget(shp_group);

    // Блок цветокоррекции
    auto* col_group = new QGroupBox("Color & Palette", enh_widget);
    auto* col_form = new QFormLayout(col_group);

    bright_spin_ = new QDoubleSpinBox(col_group);
    bright_spin_->setRange(-1.0, 1.0);
    bright_spin_->setSingleStep(0.05);
    bright_spin_->setDecimals(2);
    col_form->addRow("Brightness:", bright_spin_);

    contrast_spin_ = new QDoubleSpinBox(col_group);
    contrast_spin_->setRange(0.2, 3.0);
    contrast_spin_->setSingleStep(0.05);
    contrast_spin_->setDecimals(2);
    contrast_spin_->setValue(1.0);
    col_form->addRow("Contrast:", contrast_spin_);

    gamma_spin_ = new QDoubleSpinBox(col_group);
    gamma_spin_->setRange(0.2, 3.0);
    gamma_spin_->setSingleStep(0.05);
    gamma_spin_->setDecimals(2);
    gamma_spin_->setValue(1.0);
    col_form->addRow("Gamma:", gamma_spin_);

    sat_spin_ = new QDoubleSpinBox(col_group);
    sat_spin_->setRange(0.0, 2.5);
    sat_spin_->setSingleStep(0.05);
    sat_spin_->setDecimals(2);
    sat_spin_->setValue(1.0);
    col_form->addRow("Saturation:", sat_spin_);

    hue_spin_ = new QDoubleSpinBox(col_group);
    hue_spin_->setRange(-180.0, 180.0);
    hue_spin_->setSingleStep(5.0);
    hue_spin_->setDecimals(0);
    hue_spin_->setSuffix(QString::fromUtf8("°"));
    col_form->addRow("Hue Shift:", hue_spin_);

    auto* tint_row = new QHBoxLayout();
    auto make_tint = [&](QDoubleSpinBox*& sp) {
        sp = new QDoubleSpinBox(col_group);
        sp->setRange(0.0, 2.0);
        sp->setSingleStep(0.05);
        sp->setDecimals(2);
        sp->setValue(1.0);
        tint_row->addWidget(sp);
    };
    make_tint(tint_r_spin_);
    make_tint(tint_g_spin_);
    make_tint(tint_b_spin_);
    col_form->addRow("RGB Tint:", tint_row);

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

    // === Вкладка 2: Tools, Geometry & Model UV ===
    auto* tools_scroll = new QScrollArea(right_tabs_);
    tools_scroll->setWidgetResizable(true);
    auto* tools_widget = new QWidget(tools_scroll);
    auto* tools_lay = new QVBoxLayout(tools_widget);
    tools_lay->setContentsMargins(6, 6, 6, 6);
    tools_lay->setSpacing(8);

    auto* paint_group = new QGroupBox("Basic Paint & Retouch Tools", tools_widget);
    auto* paint_form = new QFormLayout(paint_group);

    tool_combo_ = new QComboBox(paint_group);
    tool_combo_->addItem("View / Pan", static_cast<int>(TextureCanvasTool::Pan));
    tool_combo_->addItem("Eyedropper (Pick Color)", static_cast<int>(TextureCanvasTool::Eyedropper));
    tool_combo_->addItem("Brush", static_cast<int>(TextureCanvasTool::Brush));
    tool_combo_->addItem("Eraser (Alpha)", static_cast<int>(TextureCanvasTool::Eraser));
    tool_combo_->addItem("Fill Bucket", static_cast<int>(TextureCanvasTool::FillBucket));
    tool_combo_->addItem("Clone Stamp (Alt+Click source)", static_cast<int>(TextureCanvasTool::CloneStamp));
    paint_form->addRow("Active Tool:", tool_combo_);

    brush_color_btn_ = new QPushButton("#FFFFFF", paint_group);
    paint_form->addRow("Color:", brush_color_btn_);

    brush_radius_spin_ = new QSpinBox(paint_group);
    brush_radius_spin_->setRange(1, 64);
    brush_radius_spin_->setValue(3);
    brush_radius_spin_->setSuffix(" px");
    paint_form->addRow("Brush Radius:", brush_radius_spin_);

    brush_opacity_spin_ = new QDoubleSpinBox(paint_group);
    brush_opacity_spin_->setRange(0.05, 1.0);
    brush_opacity_spin_->setSingleStep(0.1);
    brush_opacity_spin_->setDecimals(2);
    brush_opacity_spin_->setValue(1.0);
    paint_form->addRow("Opacity:", brush_opacity_spin_);

    fill_tol_spin_ = new QSpinBox(paint_group);
    fill_tol_spin_->setRange(0, 128);
    fill_tol_spin_->setValue(20);
    paint_form->addRow("Fill Tolerance:", fill_tol_spin_);

    seamless_paint_check_ = new QCheckBox("Seamless Wrap Painting", paint_group);
    seamless_paint_check_->setChecked(true);
    paint_form->addRow(seamless_paint_check_);

    tools_lay->addWidget(paint_group);

    // Геометрия базового слоя
    auto* geom_group = new QGroupBox("Geometry & Seamless Transforms", tools_widget);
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
    tools_lay->addWidget(geom_group);

    // UV-оверлей модели
    auto* uv_group = new QGroupBox("Model UV Overlay & Anchor Vertices", tools_widget);
    auto* uv_form = new QFormLayout(uv_group);

    uv_status_label_ = new QLabel("No model UV attached.\nOpen a texture from Model Studio to see UV anchors.", uv_group);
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

    tools_lay->addWidget(uv_group);
    tools_lay->addStretch(1);
    tools_scroll->setWidget(tools_widget);
    right_tabs_->addTab(tools_scroll, "Tools & UV");

    // === Вкладка 3: AI Upscale, PBR Maps & Mod Save ===
    auto* ai_scroll = new QScrollArea(right_tabs_);
    ai_scroll->setWidgetResizable(true);
    auto* ai_widget = new QWidget(ai_scroll);
    auto* ai_lay = new QVBoxLayout(ai_widget);
    ai_lay->setContentsMargins(6, 6, 6, 6);
    ai_lay->setSpacing(8);

    // Внешний CLI Real-ESRGAN
    auto* ai_group = new QGroupBox("AI Upscale (realesrgan-ncnn-vulkan CLI)", ai_widget);
    auto* ai_form = new QFormLayout(ai_group);

    QSettings settings("Dequake", "DequakeStudio");
    auto* exe_row = new QHBoxLayout();
    ai_exe_edit_ = new QLineEdit(settings.value("texture_studio/realesrgan_exe").toString(), ai_group);
    ai_exe_edit_->setPlaceholderText("Path to realesrgan-ncnn-vulkan.exe");
    auto* exe_browse_btn = new QPushButton("...", ai_group);
    exe_browse_btn->setFixedWidth(28);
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

    // Генератор PBR-карт
    auto* pbr_group = new QGroupBox("Companion PBR Maps (Remaster / Q2RTX)", ai_widget);
    auto* pbr_form = new QFormLayout(pbr_group);

    normal_str_spin_ = new QDoubleSpinBox(pbr_group);
    normal_str_spin_->setRange(0.2, 16.0);
    normal_str_spin_->setSingleStep(0.5);
    normal_str_spin_->setValue(2.5);
    pbr_form->addRow("Normal Strength:", normal_str_spin_);

    normal_invert_y_check_ = new QCheckBox("Invert Y (DirectX Normal)", pbr_group);
    pbr_form->addRow(normal_invert_y_check_);

    rough_base_spin_ = new QDoubleSpinBox(pbr_group);
    rough_base_spin_->setRange(0.05, 1.0);
    rough_base_spin_->setSingleStep(0.05);
    rough_base_spin_->setValue(0.65);
    pbr_form->addRow("Base Roughness:", rough_base_spin_);

    rough_contrast_spin_ = new QDoubleSpinBox(pbr_group);
    rough_contrast_spin_->setRange(0.1, 3.0);
    rough_contrast_spin_->setSingleStep(0.1);
    rough_contrast_spin_->setValue(1.0);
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

    // Сохранение в мод и откат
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

    splitter->setSizes({ 280, 760, 360 });
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);

    // === Горячие клавиши ===
    auto add_sc = [&](const QKeySequence& seq, auto fn) {
        auto* sc = new QShortcut(seq, this);
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, this, fn);
    };
    add_sc(QKeySequence::Copy,  [this]() { OnCopyToClipboard(); });
    add_sc(QKeySequence::Paste, [this]() { OnPasteFromClipboard(); });
    add_sc(QKeySequence::Undo,  [this]() { OnUndo(); });
    add_sc(QKeySequence::Redo,  [this]() { OnRedo(); });
    add_sc(QKeySequence::Save,  [this]() { OnSaveToModOverride(); });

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
    connect(tex_browser_, &ResourceBrowserWidget::diskResourceDeleted,
            this, [this](const QString& id, const QString& disk_path, bool is_folder) {
                if (!is_folder) {
                    const std::string id_str = id.toStdString();
                    if (textures::LiveTextureOverlay::Global().Remove(id_str)) {
                        emit liveTextureChanged(id);
                    }
                }
                emit workspaceResourceDeleted(id, disk_path, is_folder);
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
                        QString("Zoom: %1%  |  LMB: Tool / Pan  |  RMB: Pick Color  |  Wheel: Zoom  |  Drag & Drop supported")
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
        current_brush_color_ = c;
        UpdateBrushColorButton();
        emit statusMessageRequested(
            QString("Picked color %1 (R:%2 G:%3 B:%4 A:%5)")
                .arg(c.name().toUpper()).arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha()),
            2500);
    });

    connect(canvas_, &TextureCanvasWidget::paintStrokeFinished,
            this, [this](const textures::RgbaImage& edited, const QString& label) {
                if (!has_document_ || !edited.Valid()) return;
                PushUndoState(label);
                base_image_ = edited;
                const bool keep_seamless = filter_params_.tile_seamless;
                filter_params_ = textures::TextureFilterParams{};
                filter_params_.tile_seamless = keep_seamless;
                SyncFilterControlsFromParams();
                processed_image_ = base_image_;
                dirty_ = true;
                UpdateHeaderInfo();
                if (live_preview_enabled_) {
                    live_debounce_timer_->start();
                }
            });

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
        if (!has_document_) return;
        PushUndoState("Reset Filters");
        ResetFilterParamsUi();
        RecomputeProcessedImage(true);
    });

    // === Сигналы кистей, геометрии и UV ===
    connect(tool_combo_, &QComboBox::currentIndexChanged, this, [this](int) {
        canvas_->SetTool(static_cast<TextureCanvasTool>(tool_combo_->currentData().toInt()));
    });
    connect(brush_color_btn_, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(
            current_brush_color_, this, "Pick Brush Color", QColorDialog::ShowAlphaChannel);
        if (c.isValid()) {
            current_brush_color_ = c;
            canvas_->SetBrushColor(c);
            UpdateBrushColorButton();
        }
    });
    connect(brush_radius_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            canvas_, &TextureCanvasWidget::SetBrushRadius);
    connect(brush_opacity_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double v) { canvas_->SetBrushOpacity(static_cast<float>(v)); });
    connect(fill_tol_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            canvas_, &TextureCanvasWidget::SetFillTolerance);
    connect(seamless_paint_check_, &QCheckBox::toggled,
            canvas_, &TextureCanvasWidget::SetSeamlessPaint);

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

void TextureStudioWidget::SetVfs(
    const vfs::VirtualFileSystem* vfs,
    std::filesystem::path workspace_output_dir) {
    vfs_ = vfs;
    workspace_output_dir_ = std::move(workspace_output_dir);
    loader_cache_.clear();
    RefreshCatalog();
}

void TextureStudioWidget::RefreshCatalog() {
    ScanVfsTextures();
    PopulateCatalog();
}

void TextureStudioWidget::RefreshAfterWorkspaceChange(const QString& affected_id, bool is_folder) {
    loader_cache_.clear();
    RefreshCatalog();

    if (!has_document_) {
        return;
    }

    bool doc_affected = affected_id.isEmpty();
    if (!doc_affected) {
        const std::string norm_aff = util::ToLowerAscii(util::NormalizeVirtualPath(affected_id.toStdString()));
        if (is_folder) {
            const std::string pref = norm_aff.empty() ? std::string{} : (norm_aff + "/");
            if (!pref.empty() &&
                (active_key_.starts_with(pref) || mod_rel_stem_.starts_with(pref))) {
                doc_affected = true;
            }
        } else {
            const std::string aff_canon = textures::LiveTextureOverlay::CanonicalKey(norm_aff);
            if (aff_canon == active_key_ || aff_canon == mod_rel_stem_) {
                doc_affected = true;
            }
        }
    }

    if (doc_affected && !dirty_ && vfs_) {
        std::optional<textures::RgbaImage> reloaded;
        auto loader = GetOrCreateLoader({});
        if (target_kind_ == TargetKind::WorldTexture && !q2_world_name_.empty()) {
            reloaded = loader->LoadTexture(q2_world_name_, true, false);
        } else if (!active_key_.empty()) {
            reloaded = loader->LoadAssetTexture(active_key_, {}, true, false);
        }
        if ((!reloaded || !reloaded->Valid()) && !mod_rel_stem_.empty()) {
            reloaded = loader->LoadAssetTexture(mod_rel_stem_, {}, true, false);
        }

        if (reloaded && reloaded->Valid()) {
            original_image_ = *reloaded;
            base_image_ = *reloaded;
            processed_image_ = *reloaded;
            ResetFilterParamsUi();
            canvas_->SetImages(original_image_, processed_image_, false);
        } else {
            ClearDocument();
            return;
        }
    }

    UpdateHeaderInfo();
}

void TextureStudioWidget::ClearDocument() {
    StopExternalWatch();
    undo_stack_.clear();
    redo_stack_.clear();
    has_document_ = false;
    dirty_ = false;
    target_kind_ = TargetKind::Standalone;
    active_key_.clear();
    active_aliases_.clear();
    mod_rel_stem_.clear();
    q2_world_name_.clear();
    document_title_.clear();
    original_image_ = {};
    base_image_ = {};
    processed_image_ = {};
    canvas_->Clear();
    canvas_->ClearUvOverlay();
    tex_browser_->SetActiveId({});
    UpdateUvControlsUi();
    UpdateHeaderInfo();
    UpdateHistoryButtons();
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
    const std::filesystem::path ws_root = WorkspaceRootDir();

    std::vector<ResourceBrowserItem> items;
    items.reserve(catalog_items_.size());

    for (const auto& ci : catalog_items_) {
        if (!src_filter.empty() && ci.source_id != src_filter) continue;
        const ResourceModState mod_state =
            ResourceStatusStyle::DetectVfsState(vfs_, ci.virtual_path, ci.source_id, true);

        if (cat_filter == "live") {
            if (mod_state != ResourceModState::LiveUnsaved) continue;
        } else if (!cat_filter.empty() && ci.category != cat_filter) {
            continue;
        }

        ResourceBrowserItem item;
        item.id = ci.virtual_path;
        item.tree_path = ci.virtual_path;
        item.source_badge = ci.source_id;
        item.mod_state = mod_state;
        item.tooltip = ci.virtual_path + " [" + ci.source_id + "]";
        const auto local_file = ws_root / Utf8ToPath(ci.virtual_path);
        if (util::IsExistingRegularFile(local_file)) {
            item.disk_path = local_file;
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

    // Если по этой текстуре уже есть живая несохранённая правка — подхватываем её в базовый слой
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
    const std::string rel_stem = norm_name.starts_with("textures/") ? StripImageExt(norm_name) : ("textures/" + StripImageExt(norm_name));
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
    undo_stack_.clear();
    redo_stack_.clear();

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
    UpdateHeaderInfo();
    if (!was_live) {
        PopulateCatalog();
    }
}

void TextureStudioWidget::PushUndoState(const QString& label) {
    if (!has_document_) return;
    undo_stack_.push_back(HistorySnapshot{ base_image_, filter_params_, label });
    while (undo_stack_.size() > kMaxHistoryDepth) {
        undo_stack_.pop_front();
    }
    redo_stack_.clear();
    UpdateHistoryButtons();
}

void TextureStudioWidget::OnUndo() {
    if (!has_document_ || undo_stack_.empty()) return;
    redo_stack_.push_back(HistorySnapshot{ base_image_, filter_params_, "Redo" });
    const HistorySnapshot snap = std::move(undo_stack_.back());
    undo_stack_.pop_back();

    base_image_ = snap.base_image;
    filter_params_ = snap.filters;
    SyncFilterControlsFromParams();
    dirty_ = true;
    RecomputeProcessedImage(true);
    UpdateHistoryButtons();
    emit statusMessageRequested("Undo: " + snap.label, 2500);
}

void TextureStudioWidget::OnRedo() {
    if (!has_document_ || redo_stack_.empty()) return;
    undo_stack_.push_back(HistorySnapshot{ base_image_, filter_params_, "Undo" });
    const HistorySnapshot snap = std::move(redo_stack_.back());
    redo_stack_.pop_back();

    base_image_ = snap.base_image;
    filter_params_ = snap.filters;
    SyncFilterControlsFromParams();
    dirty_ = true;
    RecomputeProcessedImage(true);
    UpdateHistoryButtons();
}

void TextureStudioWidget::UpdateHistoryButtons() {
    undo_btn_->setEnabled(!undo_stack_.empty());
    redo_btn_->setEnabled(!redo_stack_.empty());
}

void TextureStudioWidget::UpdateHeaderInfo() {
    if (!has_document_) {
        doc_info_label_->setText("No texture open — select from catalog, Model Studio / Map Viewer, or paste (Ctrl+V)");
        save_mod_btn_->setEnabled(false);
        revert_btn_->setEnabled(false);
        return;
    }

    ResourceModState mod_state = ResourceModState::Original;
    if (!active_key_.empty()) {
        if (textures::LiveTextureOverlay::Global().Contains(active_key_)) {
            mod_state = ResourceModState::LiveUnsaved;
        } else if (vfs_) {
            bool is_ws = vfs_->IsWorkspaceOverride(active_key_);
            if (!is_ws && !mod_rel_stem_.empty()) {
                for (const char* ext : { ".png", ".tga", ".jpg", ".dds", ".wal", ".pcx" }) {
                    if (vfs_->IsWorkspaceOverride(mod_rel_stem_ + ext)) {
                        is_ws = true;
                        break;
                    }
                }
            }
            if (is_ws) {
                mod_state = ResourceModState::ModOverride;
            }
        }
    }

    QString dims = QString("%1x%2").arg(processed_image_.width).arg(processed_image_.height);
    if (processed_image_.width != original_image_.width || processed_image_.height != original_image_.height) {
        dims = QString("%1x%2 -> %3x%4")
        .arg(original_image_.width).arg(original_image_.height)
            .arg(processed_image_.width).arg(processed_image_.height);
    }

    QString html = QString("<b>%1</b>  |  %2").arg(document_title_.toHtmlEscaped(), dims);
    if (mod_state != ResourceModState::Original) {
        html += "  " + ResourceStatusStyle::HtmlBadge(mod_state);
    } else if (dirty_) {
        html += "  <span style='color:#fbbf24;'><b>[Modified]</b></span>";
    }
    if (!ext_temp_file_.isEmpty()) {
        html += "  <span style='color:#38bdf8;'>[External Watch]</span>";
    }
    doc_info_label_->setText(html);

    save_mod_btn_->setEnabled(true);
    revert_btn_->setEnabled(dirty_ || mod_state == ResourceModState::LiveUnsaved);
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

void TextureStudioWidget::UpdateBrushColorButton() {
    const QString hex = current_brush_color_.name(QColor::HexArgb).toUpper();
    const bool light_bg = (current_brush_color_.lightness() > 130);
    brush_color_btn_->setText(hex);
    brush_color_btn_->setStyleSheet(
        QString("QPushButton { background: %1; color: %2; font-weight: bold; }")
            .arg(current_brush_color_.name(), light_bg ? "#0f172a" : "#f8fafc"));
}

void TextureStudioWidget::OnCopyToClipboard() {
    if (!has_document_ || !processed_image_.Valid()) return;
    if (auto* cb = QApplication::clipboard()) {
        cb->setImage(TextureCanvasWidget::RgbaToQImage(processed_image_));
        emit statusMessageRequested(
            QString("Copied %1x%2 texture to clipboard")
                .arg(processed_image_.width).arg(processed_image_.height),
            3000);
    }
}

void TextureStudioWidget::OnPasteFromClipboard() {
    auto* cb = QApplication::clipboard();
    if (!cb) return;
    const QImage img = cb->image();
    if (img.isNull()) {
        emit statusMessageRequested("Clipboard does not contain an image", 2500);
        return;
    }
    const auto rgba = TextureCanvasWidget::QImageToRgba(img);
    if (rgba.Valid()) {
        ApplyImportedImage(rgba, "Paste Clipboard", !has_document_);
    }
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

    if (as_new_standalone || !has_document_) {
        LoadDocument(img, "custom_texture", {}, TargetKind::Standalone, "textures/custom_texture",
                     "custom_texture", label);
        dirty_ = true;
        UpdateHeaderInfo();
        emit statusMessageRequested(
            QString("Opened %1 (%2x%3)").arg(label).arg(img.width).arg(img.height), 3500);
        return;
    }

    PushUndoState(label);
    base_image_ = img;
    const bool keep_seamless = filter_params_.tile_seamless;
    filter_params_ = textures::TextureFilterParams{};
    filter_params_.tile_seamless = keep_seamless;
    SyncFilterControlsFromParams();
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

        // Обновляем базу и снимаем временный живой оверлей, т.к. файл теперь на диске в моде
        original_image_ = processed_image_;
        base_image_ = processed_image_;
        ResetFilterParamsUi();
        dirty_ = false;
        canvas_->SetImages(original_image_, processed_image_, false);

        if (!active_key_.empty()) {
            textures::LiveTextureOverlay::Global().Remove(active_key_);
        }

        emit textureSavedToMod(PathToQString(png_path), QString::fromStdString(active_key_));
        emit liveTextureChanged(QString::fromStdString(active_key_));
        UpdateHeaderInfo();
        emit statusMessageRequested(
            QString("Saved mod override: %1%2").arg(PathToQString(png_path), extra_note), 5000);
    } catch (const std::exception& ex) {
        QMessageBox::warning(this, "Save to Mod Failed", QString::fromUtf8(ex.what()));
    }
}

void TextureStudioWidget::OnRevertToOriginal() {
    if (!has_document_) return;
    StopExternalWatch();
    PushUndoState("Revert to Original");

    base_image_ = original_image_;
    ResetFilterParamsUi();
    processed_image_ = original_image_;
    dirty_ = false;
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
    PushUndoState("Bake Filters");
    base_image_ = processed_image_;
    const bool keep_seamless = filter_params_.tile_seamless;
    filter_params_ = textures::TextureFilterParams{};
    filter_params_.tile_seamless = keep_seamless;
    SyncFilterControlsFromParams();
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
    PushUndoState(label);
    base_image_ = transformed;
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
    auto* h_spin = new QSpinBox(&dlg);
    h_spin->setRange(16, 4096);
    h_spin->setValue(static_cast<int>(base_image_.height));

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

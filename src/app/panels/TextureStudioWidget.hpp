#pragma once

#include "panels/ColorPalettePanel.hpp"
#include "panels/ResourceBrowserWidget.hpp"
#include "panels/TextureCanvasWidget.hpp"
#include "textures/ImageData.hpp"
#include "textures/Palette.hpp"
#include "textures/TextureLoader.hpp"
#include "textures/TextureProcessor.hpp"
#include "textures/TextureUndoHistory.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileSystemWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QWidget>

namespace dequake::app {

class TextureStudioWidget final : public QWidget {
    Q_OBJECT

public:
    explicit TextureStudioWidget(QWidget* parent = nullptr);
    ~TextureStudioWidget() override;

    void SetVfs(const vfs::VirtualFileSystem* vfs, std::filesystem::path workspace_output_dir = {});
    void RefreshCatalog();
    void RefreshAfterWorkspaceChange(const QString& affected_id = {}, bool is_folder = false);

    // Открытие текстуры из каталога VFS
    bool OpenVfsTexture(const std::string& virtual_path);

    // Открытие текстуры геометрии уровня из Map Viewer / TexturePatchDock
    bool OpenWorldTexture(const std::string& q2_texture_name, const std::string& map_prefix = {});

    // Открытие текстуры/скина модели из Model Studio вместе с UV-развёрткой и вершинами
    bool OpenModelTexture(
        const std::string& raw_texture_path,
        const std::string& asset_dir,
        const std::string& source_prefix,
        TextureUvOverlay uv_overlay = {});

    // Возвращает число активных несохранённых живых текстур в LiveTextureOverlay
    std::size_t UnsavedLiveCount() const;

signals:
    void liveTextureChanged(const QString& canonical_key);
    void textureSavedToMod(const QString& saved_path, const QString& canonical_key);
    void workspaceResourceDeleted(const QString& id_or_folder,
                                  const QString& deleted_disk_path,
                                  bool is_folder);
    void statusMessageRequested(const QString& message, int timeout_ms = 4000);
    void studioStatusUpdated(const QString& text);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    enum class TargetKind : std::uint8_t {
        GenericVfs = 0,
        WorldTexture,
        ModelSkin,
        Standalone
    };

    struct CatalogItem {
        std::string virtual_path;
        std::string source_id;
        std::string category; // "world", "model", "ui", "other"
    };

    void BuildUi();
    void ScanVfsTextures();
    void PopulateCatalog();

    std::shared_ptr<textures::TextureLoader> GetOrCreateLoader(const std::string& prefix);
    const textures::Palette& ActivePalette();

    void LoadDocument(
        const textures::RgbaImage& original_img,
        const std::string& primary_key,
        std::vector<std::string> aliases,
        TargetKind kind,
        const std::string& mod_rel_stem,
        const std::string& q2_world_name,
        const QString& display_title);
    void ClearDocument();

    void SetActiveTool(TextureCanvasTool tool);
    void UpdateToolOptionsBar();
    void StepBrushSize(int delta);
    void UpdateFloatingBarVisible(bool active);
    bool IsTextInputFocused() const;

    void RecomputeProcessedImage(bool immediate_live_push = false);
    void PushLiveOverlayNow();
    void SyncFilterControlsFromParams();
    textures::TextureFilterParams ReadFilterParamsFromUi() const;
    void ResetFilterParamsUi();

    void OnPaintCommitted(
        const textures::RgbaImage& before,
        const textures::RgbaImage& after,
        const textures::PixelRect& dirty_rect,
        const QString& label);
    void OnUndo();
    void OnRedo();
    void UpdateHistoryButtons();
    void UpdateHeaderInfo();
    void UpdateUvControlsUi();

    // Операции буфера обмена, импорта/экспорта и внешних редакторов
    void OnCopyToClipboard();
    void OnCutToClipboard();
    void OnPasteFromClipboard(bool replace_whole_base = false);
    void OnImportFromFile();
    void OnExportToFile();
    void OnSaveToModOverride();
    void OnRevertToOriginal();
    void OnBakeFiltersIntoBase();
    void OnEditExternally();
    void OnExternalFileChanged();
    void StopExternalWatch();

    // Геометрические операции
    void ApplyBaseTransform(const QString& label, const textures::RgbaImage& transformed);
    void OnResizeBaseDialog();

    // PBR-карты и UV-шаблон
    void OnGeneratePbrMap(int map_kind); // 0 = Normal, 1 = Roughness, 2 = Height
    void OnExportUvGuide();
    void OnCopyUvGuide();

    // AI-апскейл через внешний CLI (realesrgan-ncnn-vulkan)
    void OnBrowseAiExecutable();
    void OnRunAiUpscale();
    void OnAiProcessFinished(int exit_code, QProcess::ExitStatus exit_status);

    // Декодирование произвольного локального файла (.png/.tga/.jpg/.bmp/.dds/.wal/.pcx)
    std::optional<textures::RgbaImage> DecodeLocalImageFile(const QString& local_path);
    void ApplyImportedImage(const textures::RgbaImage& img, const QString& label, bool as_new_standalone);

    std::filesystem::path WorkspaceRootDir() const;
    static std::string ExtractModRelativeStem(const vfs::VirtualFileSystem* vfs, std::string_view vpath);
    static std::string ExtractQ2WorldName(std::string_view vpath);
    static TargetKind DetectTargetKind(std::string_view rel_stem);

    const vfs::VirtualFileSystem* vfs_ = nullptr;
    std::filesystem::path workspace_output_dir_;
    std::vector<CatalogItem> catalog_items_;
    std::unordered_map<std::string, std::shared_ptr<textures::TextureLoader>> loader_cache_;

    // Активный документ текстуры
    bool has_document_ = false;
    bool dirty_ = false;
    bool live_preview_enabled_ = true;
    bool updating_ui_ = false;
    TargetKind target_kind_ = TargetKind::Standalone;
    std::string active_key_;           // Канонический ключ для LiveTextureOverlay
    std::vector<std::string> active_aliases_;
    std::string mod_rel_stem_;         // Относительный путь в моде без расширения (напр. "textures/e1u1/wall1")
    std::string q2_world_name_;        // Короткое имя для .wal (напр. "e1u1/wall1")
    QString document_title_;

    textures::RgbaImage original_image_;  // Исходник из VFS (для Before/After и Revert)
    textures::RgbaImage base_image_;      // Текущий базовый слой (после кистей/импорта/геометрии)
    textures::RgbaImage processed_image_; // Итог после недеструктивного стека фильтров
    textures::TextureFilterParams filter_params_;
    textures::TextureUndoHistory undo_history_;

    // Таймер дебаунса живого превью в 3D
    QTimer* live_debounce_timer_ = nullptr;

    // Автоподхват правок из внешнего редактора
    QFileSystemWatcher* ext_watcher_ = nullptr;
    QTimer* ext_reload_timer_ = nullptr;
    QString ext_temp_file_;

    // Внешний AI-апскейлер (realesrgan-ncnn-vulkan)
    QProcess* ai_process_ = nullptr;
    QString ai_temp_in_;
    QString ai_temp_out_;

    // --- Левая панель: каталог ---
    QComboBox* source_filter_combo_ = nullptr;
    QComboBox* category_filter_combo_ = nullptr;
    ResourceBrowserWidget* tex_browser_ = nullptr;
    QLabel* catalog_thumb_label_ = nullptr;

    // --- Центральная панель: левая полоса инструментов + полоса опций + холст ---
    QButtonGroup* tool_btn_group_ = nullptr;
    std::array<QToolButton*, 10> tool_buttons_{};

    QWidget* tool_options_bar_ = nullptr;
    QLabel* tool_mode_label_ = nullptr;
    QWidget* opt_size_group_ = nullptr;
    QSpinBox* brush_size_spin_ = nullptr;
    QWidget* opt_shape_group_ = nullptr;
    QComboBox* brush_shape_combo_ = nullptr;
    QWidget* opt_hardness_group_ = nullptr;
    QDoubleSpinBox* brush_hardness_spin_ = nullptr;
    QWidget* opt_opacity_group_ = nullptr;
    QLabel* brush_opacity_label_ = nullptr;
    QDoubleSpinBox* brush_opacity_spin_ = nullptr;
    QWidget* opt_kernel_group_ = nullptr;
    QComboBox* filter_kernel_combo_ = nullptr;
    QCheckBox* pixel_perfect_check_ = nullptr;
    QCheckBox* lock_alpha_check_ = nullptr;
    QWidget* opt_fill_group_ = nullptr;
    QSpinBox* fill_tol_spin_ = nullptr;
    QCheckBox* fill_contiguous_check_ = nullptr;
    QCheckBox* seamless_paint_check_ = nullptr;
    QLabel* selection_info_label_ = nullptr;

    QWidget* floating_bar_ = nullptr;
    QDoubleSpinBox* floating_opacity_spin_ = nullptr;

    TextureCanvasWidget* canvas_ = nullptr;
    QLabel* doc_info_label_ = nullptr;
    QLabel* cursor_info_label_ = nullptr;
    QComboBox* channel_combo_ = nullptr;
    QPushButton* undo_btn_ = nullptr;
    QPushButton* redo_btn_ = nullptr;
    QPushButton* live_badge_btn_ = nullptr;

    // --- Правая панель: Draw & UV | Enhance | AI & Export ---
    QTabWidget* right_tabs_ = nullptr;

    // Вкладка 1: Draw & Color + Geometry + Model UV
    ColorPalettePanel* color_panel_ = nullptr;
    QLabel* uv_status_label_ = nullptr;
    QCheckBox* uv_mesh_check_ = nullptr;
    QCheckBox* uv_verts_check_ = nullptr;
    QComboBox* uv_submesh_combo_ = nullptr;
    QSlider* uv_opacity_slider_ = nullptr;
    QPushButton* uv_color_btn_ = nullptr;
    QPushButton* export_uv_btn_ = nullptr;
    QPushButton* copy_uv_btn_ = nullptr;
    QPushButton* clear_uv_btn_ = nullptr;

    // Вкладка 2: Enhance (Upscale / Sharpen / Color)
    QComboBox* upscale_method_combo_ = nullptr;
    QComboBox* upscale_factor_combo_ = nullptr;
    QCheckBox* seamless_filter_check_ = nullptr;
    QDoubleSpinBox* cas_spin_ = nullptr;
    QSlider* cas_slider_ = nullptr;
    QDoubleSpinBox* unsharp_amt_spin_ = nullptr;
    QDoubleSpinBox* unsharp_rad_spin_ = nullptr;
    QSpinBox* unsharp_thr_spin_ = nullptr;

    QDoubleSpinBox* bright_spin_ = nullptr;
    QDoubleSpinBox* contrast_spin_ = nullptr;
    QDoubleSpinBox* gamma_spin_ = nullptr;
    QDoubleSpinBox* sat_spin_ = nullptr;
    QDoubleSpinBox* hue_spin_ = nullptr;
    QDoubleSpinBox* tint_r_spin_ = nullptr;
    QDoubleSpinBox* tint_g_spin_ = nullptr;
    QDoubleSpinBox* tint_b_spin_ = nullptr;
    QCheckBox* auto_levels_check_ = nullptr;
    QCheckBox* invert_rgb_check_ = nullptr;
    QCheckBox* quantize_q2_check_ = nullptr;

    // Вкладка 3: AI & PBR + Export
    QLineEdit* ai_exe_edit_ = nullptr;
    QComboBox* ai_model_combo_ = nullptr;
    QComboBox* ai_scale_combo_ = nullptr;
    QPushButton* ai_run_btn_ = nullptr;
    QLabel* ai_status_label_ = nullptr;

    QDoubleSpinBox* normal_str_spin_ = nullptr;
    QCheckBox* normal_invert_y_check_ = nullptr;
    QDoubleSpinBox* rough_base_spin_ = nullptr;
    QDoubleSpinBox* rough_contrast_spin_ = nullptr;
    QCheckBox* rough_invert_check_ = nullptr;

    QCheckBox* export_classic_pair_check_ = nullptr;
    QPushButton* save_mod_btn_ = nullptr;
    QPushButton* revert_btn_ = nullptr;
};

} // namespace dequake::app

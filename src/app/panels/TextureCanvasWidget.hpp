#pragma once

#include "textures/ImageData.hpp"
#include "textures/TexturePaintEngine.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRectF>
#include <QTimer>
#include <QWidget>

namespace dequake::app {

enum class TextureChannelView : std::uint8_t {
    Rgba = 0,
    RgbOpaque,
    Red,
    Green,
    Blue,
    Alpha
};

enum class TextureCanvasTool : std::uint8_t {
    Pan = 0,
    SelectRect,
    Pencil,
    Brush,
    Eraser,
    Eyedropper,
    FillBucket,
    CloneStamp,
    Blur,
    Unsharp
};

struct TextureUvSubmesh {
    std::string name;
    std::string material_name;
    std::string texture_path;
    std::vector<std::pair<float, float>> uvs;
    std::vector<std::uint32_t> indices;
};

struct TextureUvOverlay {
    std::string model_label;
    std::vector<TextureUvSubmesh> submeshes;
    int active_submesh_filter = -1; // -1 = все сабмеши

    bool Empty() const noexcept { return submeshes.empty(); }
};

class TextureCanvasWidget final : public QWidget {
    Q_OBJECT

public:
    explicit TextureCanvasWidget(QWidget* parent = nullptr);

    static QImage RgbaToQImage(const textures::RgbaImage& img);
    static textures::RgbaImage QImageToRgba(const QImage& img);

    void SetImages(
        const textures::RgbaImage& original,
        const textures::RgbaImage& processed,
        bool fit_view = false);
    void SetProcessedImage(const textures::RgbaImage& processed);
    void Clear();

    // Режимы отображения
    void SetTilingPreview(bool enabled);
    void SetSplitCompare(bool enabled);
    void SetNearestDisplay(bool nearest);
    void SetChannelView(TextureChannelView view);

    void FitToView();
    void ResetZoom100();
    double ZoomFactor() const noexcept { return zoom_; }
    void StartDragOut(const QString& suggested_stem = "texture");

    // UV-оверлей модели
    void SetUvOverlay(TextureUvOverlay overlay);
    void ClearUvOverlay();
    bool HasUvOverlay() const noexcept { return !uv_overlay_.Empty(); }
    const TextureUvOverlay& UvOverlay() const noexcept { return uv_overlay_; }
    void SetShowUvMesh(bool show);
    void SetShowUvVertices(bool show);
    void SetUvSubmeshFilter(int submesh_index);
    void SetUvOpacity(float opacity);
    void SetUvColor(const QColor& color);
    QImage RenderUvGuideImage(int width, int height) const;

    // Инструменты рисования
    void SetTool(TextureCanvasTool tool);
    TextureCanvasTool Tool() const noexcept { return tool_; }
    void SetBrushColor(const QColor& color);
    void SetSecondaryColor(const QColor& color);
    void SetBrushRadius(int radius); // Совместимость: переводит радиус в диаметр (2*r - 1)
    void SetBrushSize(int size_px);
    int BrushSize() const noexcept { return brush_settings_.size; }
    void SetBrushHardness(float hardness);
    float BrushHardness() const noexcept { return brush_settings_.hardness; }
    void SetBrushShape(textures::BrushShape shape);
    textures::BrushShape BrushShape() const noexcept { return brush_settings_.shape; }
    void SetBrushOpacity(float opacity);
    float BrushOpacity() const noexcept { return brush_settings_.opacity; }
    void SetBrushSpacing(float spacing);
    void SetFilterRadius(int radius_px);
    int FilterRadius() const noexcept { return brush_settings_.filter_radius; }
    void SetPixelPerfect(bool enabled);
    void SetLockAlpha(bool enabled);
    void SetFillTolerance(int tolerance);
    void SetFillContiguous(bool contiguous);
    void SetSeamlessPaint(bool seamless);

    // Выделение и плавающий фрагмент (Copy / Cut / Paste)
    bool HasSelection() const noexcept { return selection_rect_.has_value() && !selection_rect_->Empty(); }
    textures::PixelRect SelectionRect() const noexcept { return selection_rect_.value_or(textures::PixelRect{}); }
    void SetSelectionRect(const textures::PixelRect& rect);
    void SelectAll();
    void ClearSelection();

    bool HasFloatingLayer() const noexcept { return floating_active_ && floating_image_.Valid(); }
    void BeginFloatingPaste(const textures::RgbaImage& fragment);
    bool CommitFloatingLayer();
    void CancelFloatingLayer();
    void NudgeFloatingLayer(int dx, int dy);
    void FlipFloatingHorizontal();
    void FlipFloatingVertical();
    void RotateFloating90CW();
    void SetFloatingOpacity(float opacity);

    // Контекстные операции над выделением / плавающим фрагментом / всем холстом
    textures::RgbaImage CopyActiveRegion() const;
    std::optional<textures::RgbaImage> CutActiveRegion();
    bool DeleteActiveRegion();

signals:
    void cursorInfoChanged(int px, int py, const QColor& color, float u, float v, bool inside);
    void colorPicked(const QColor& color);
    void paintStrokeFinished(const textures::RgbaImage& edited, const QString& label);
    void paintCommitted(
        const textures::RgbaImage& before,
        const textures::RgbaImage& after,
        const textures::PixelRect& dirty_rect,
        const QString& label);
    void selectionChanged(bool has_selection, int x, int y, int width, int height);
    void floatingLayerChanged(bool active);
    void fileDropped(const QString& local_path, bool shift_held);
    void imageDropped(const QImage& image, const QString& label);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    QRectF ImageDisplayRect() const noexcept;
    QPointF WidgetToTexF(const QPointF& wpos) const noexcept;
    bool WidgetToTexPixel(const QPointF& wpos, int& out_x, int& out_y, bool allow_outside = false) const noexcept;
    QPointF TexToWidgetF(double tx, double ty) const noexcept;
    double SplitLineWidgetX() const noexcept;
    bool IsOverSplitHandle(const QPointF& wpos) const noexcept;
    bool IsInsideFloatingLayer(int px, int py) const noexcept;

    void RebuildDisplayImages();
    QImage ApplyChannelFilter(const textures::RgbaImage& src) const;
    void UpdateCursorShape();
    void UpdateAntsTimerState();
    void EmitCursorInfoAt(const QPointF& wpos);
    void PickColorAt(const QPointF& wpos);
    void BeginPaintAt(int px, int py, bool shift_line);
    void FinishActivePaintStroke();
    void LiftSelectionIntoFloating(bool keep_original_copy, int grab_x, int grab_y);
    void EmitCommittedChange(
        const textures::RgbaImage& before,
        const textures::RgbaImage& after,
        const textures::PixelRect& dirty_rect,
        const QString& label);

    void DrawCheckerboard(QPainter& p, const QRectF& rect) const;
    void DrawPixelGrid(QPainter& p, const QRectF& img_rect) const;
    void DrawUvOverlay(QPainter& p, const QRectF& img_rect) const;
    void DrawFloatingLayer(QPainter& p, const QRectF& img_rect) const;
    void DrawSelectionAnts(QPainter& p, const QRectF& img_rect) const;
    void DrawBrushCursor(QPainter& p) const;
    void DrawEyedropperLoupe(QPainter& p) const;

    static textures::RgbaColor QColorToRgba(const QColor& c) noexcept;
    static QColor RgbaToQColor(textures::RgbaColor c) noexcept;
    static QString PaintToolActionLabel(TextureCanvasTool tool);

    textures::RgbaImage original_rgba_;
    textures::RgbaImage processed_rgba_;
    QImage original_qimg_;
    QImage processed_qimg_;

    // Вьюпорт: зум и сдвиг от центра виджета
    double zoom_ = 1.0;
    QPointF pan_offset_{ 0.0, 0.0 };
    bool tiling_preview_ = false;
    bool split_compare_ = false;
    double split_ratio_ = 0.5;
    bool nearest_display_ = true;
    TextureChannelView channel_view_ = TextureChannelView::Rgba;

    // UV-оверлей модели
    TextureUvOverlay uv_overlay_;
    bool show_uv_mesh_ = true;
    bool show_uv_verts_ = true;
    float uv_opacity_ = 0.78f;
    QColor uv_color_{ 56, 224, 210 };

    // Состояние инструментов рисования
    TextureCanvasTool tool_ = TextureCanvasTool::Pan;
    textures::PaintBrushSettings brush_settings_{};
    QColor secondary_color_{ 0, 0, 0, 255 };
    int fill_tolerance_ = 20;
    bool fill_contiguous_ = true;
    textures::TexturePaintSession paint_session_;
    QString active_stroke_label_;

    bool has_last_paint_point_ = false;
    int last_paint_x_ = 0;
    int last_paint_y_ = 0;

    bool has_clone_source_ = false;
    int clone_src_x_ = 0;
    int clone_src_y_ = 0;

    // Выделение и плавающий слой
    std::optional<textures::PixelRect> selection_rect_;
    bool dragging_selection_ = false;
    int sel_anchor_x_ = 0;
    int sel_anchor_y_ = 0;

    bool floating_active_ = false;
    textures::RgbaImage floating_image_;
    QImage floating_qimg_;
    int floating_x_ = 0;
    int floating_y_ = 0;
    float floating_opacity_ = 1.0f;
    bool dragging_floating_ = false;
    int floating_grab_dx_ = 0;
    int floating_grab_dy_ = 0;
    bool floating_lifted_from_canvas_ = false;
    textures::RgbaImage floating_pre_lift_image_;

    QTimer* ants_timer_ = nullptr;
    int ants_phase_ = 0;

    // Взаимодействие мышью/клавиатурой
    bool space_held_ = false;
    bool shift_held_ = false;
    bool alt_held_ = false;
    bool panning_ = false;
    bool dragging_split_ = false;
    bool rmb_picking_ = false;
    QPointF last_mouse_pos_;
    QPointF hover_widget_pos_;
    bool hover_inside_widget_ = false;
    bool hover_inside_tex_ = false;
    int hover_tex_x_ = 0;
    int hover_tex_y_ = 0;
};

} // namespace dequake::app

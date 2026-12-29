#pragma once

#include "textures/ImageData.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRectF>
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
    Eyedropper,
    Brush,
    Eraser,
    FillBucket,
    CloneStamp
};

struct TextureUvSubmesh {
    std::string name;
    std::string material_name;
    std::string texture_path;
    std::vector<QPointF> uvs;
    std::vector<std::uint32_t> indices; // Тройки индексов треугольников
};

struct TextureUvOverlay {
    std::string model_label;
    std::vector<TextureUvSubmesh> submeshes;
    int active_submesh_filter = -1; // -1 = все сабмеши, >= 0 = конкретный сабмеш

    bool Empty() const noexcept { return submeshes.empty(); }
};

class TextureCanvasWidget final : public QWidget {
    Q_OBJECT

public:
    explicit TextureCanvasWidget(QWidget* parent = nullptr);

    // Конвертация между внутренним RgbaImage и Qt QImage
    static QImage RgbaToQImage(const textures::RgbaImage& img);
    static textures::RgbaImage QImageToRgba(const QImage& img);

    // Установка изображений (original = "До", processed = "После" стека фильтров)
    void SetImages(
        const textures::RgbaImage& original,
        const textures::RgbaImage& processed,
        bool fit_view = false);
    void SetProcessedImage(const textures::RgbaImage& processed);
    void Clear();

    bool HasImage() const noexcept { return !processed_img_.isNull(); }
    QImage CurrentProcessedQImage() const { return processed_img_; }

    // Навигация
    void FitToView();
    void ResetZoom100();
    void ZoomIn();
    void ZoomOut();
    double ZoomFactor() const noexcept { return zoom_; }

    // Режимы отображения
    void SetChannelView(TextureChannelView mode);
    void SetTilingPreview(bool enabled);
    void SetSplitCompare(bool enabled);
    void SetSplitRatio(double ratio);
    void SetNearestDisplay(bool nearest);
    void SetPixelGridEnabled(bool enabled);

    // UV-оверлей модели (рёбра + точки привязки вершин)
    void SetUvOverlay(TextureUvOverlay overlay);
    void ClearUvOverlay();
    void SetShowUvMesh(bool enabled);
    void SetShowUvVertices(bool enabled);
    void SetUvSubmeshFilter(int submesh_index);
    void SetUvColor(const QColor& color);
    void SetUvOpacity(float opacity);
    bool HasUvOverlay() const noexcept { return !uv_overlay_.Empty(); }
    const TextureUvOverlay& UvOverlay() const noexcept { return uv_overlay_; }

    // Рендерит прозрачный PNG только с UV-сеткой и вершинами для экспорта в Photoshop/Krita
    QImage RenderUvGuideImage(int width, int height) const;

    // Инструменты базового редактирования
    void SetTool(TextureCanvasTool tool);
    TextureCanvasTool CurrentTool() const noexcept { return tool_; }
    void SetBrushColor(const QColor& color);
    QColor BrushColor() const noexcept { return brush_color_; }
    void SetBrushRadius(int radius_px);
    void SetBrushOpacity(float opacity);
    void SetFillTolerance(int tolerance);
    void SetSeamlessPaint(bool seamless);

    // Исходящий Drag-and-Drop текущей текстуры во внешний редактор (Photoshop / Krita / GIMP)
    void StartDragOut(const QString& suggested_file_stem = "texture");

signals:
    void paintStrokeFinished(const dequake::textures::RgbaImage& edited_pixels, const QString& undo_label);
    void colorPicked(const QColor& color);
    void fileDropped(const QString& local_file_path, bool shift_held);
    void imageDropped(const QImage& image, const QString& source_label);
    void cursorInfoChanged(int px, int py, const QColor& rgba, float u, float v, bool inside);
    void zoomChanged(double zoom_percent);

protected:
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    void RebuildDisplayCaches();
    QImage ApplyChannelFilter(const QImage& src) const;
    QRectF MainImageScreenRect() const noexcept;
    QPointF ScreenToImage(const QPointF& screen_pos) const noexcept;
    QPointF ImageToScreen(const QPointF& img_pos) const noexcept;
    bool IsNearSplitHandle(const QPointF& screen_pos) const noexcept;
    void UpdateCursorShape(const QPointF& hover_pos);
    void ZoomAtScreenPos(double factor, const QPointF& screen_pos);

    void DrawCheckerboard(QPainter& p, const QRectF& rect) const;
    void DrawPixelGrid(QPainter& p, const QRectF& img_rect) const;
    void DrawUvOverlayOnPainter(QPainter& p, const QRectF& dst_rect) const;

    void BeginPaintStroke(const QPointF& img_pos);
    void ContinuePaintStroke(const QPointF& img_pos);
    void EndPaintStroke();
    void StampBrushDab(int cx, int cy);
    void StampCloneDab(int cx, int cy);
    void ApplyFloodFill(int start_x, int start_y);
    void PickColorAt(const QPointF& img_pos);

    QImage original_img_;
    QImage processed_img_;
    QImage display_original_;
    QImage display_processed_;

    double zoom_ = 1.0;
    QPointF pan_offset_{ 0.0, 0.0 };

    TextureChannelView channel_view_ = TextureChannelView::Rgba;
    bool tiling_preview_ = false;
    bool split_compare_ = false;
    double split_ratio_ = 0.5;
    bool nearest_display_ = true;
    bool show_pixel_grid_ = true;

    // UV-оверлей модели
    TextureUvOverlay uv_overlay_;
    bool show_uv_mesh_ = true;
    bool show_uv_vertices_ = true;
    QColor uv_color_{ 56, 224, 210 };
    float uv_opacity_ = 0.78f;

    // Инструменты рисования
    TextureCanvasTool tool_ = TextureCanvasTool::Pan;
    QColor brush_color_{ 255, 255, 255, 255 };
    int brush_radius_ = 3;
    float brush_opacity_ = 1.0f;
    int fill_tolerance_ = 20;
    bool seamless_paint_ = true;

    // Состояние взаимодействия
    bool panning_ = false;
    bool space_held_ = false;
    bool dragging_split_ = false;
    bool drop_hover_ = false;
    QPointF last_mouse_screen_;
    QPointF hover_screen_pos_;
    bool has_hover_ = false;

    // Состояние активного штриха рисования / клон-штампа
    bool painting_ = false;
    QImage paint_working_;
    QImage paint_snapshot_;
    QPointF last_paint_pos_;
    bool has_clone_source_ = false;
    QPoint clone_source_px_{ 0, 0 };
    QPoint clone_offset_px_{ 0, 0 };
};

} // namespace dequake::app
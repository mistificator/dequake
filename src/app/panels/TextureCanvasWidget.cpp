#include "TextureCanvasWidget.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>

#include <QApplication>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QUrl>
#include <QWheelEvent>

namespace dequake::app {

namespace {

inline int WrapInt(int v, int size) noexcept {
    if (size <= 1) return 0;
    const int m = v % size;
    return (m < 0) ? (m + size) : m;
}

bool IsSupportedImageExtension(const QString& ext_lower) {
    return ext_lower == "png" || ext_lower == "tga" || ext_lower == "jpg" ||
           ext_lower == "jpeg" || ext_lower == "bmp" || ext_lower == "webp" ||
           ext_lower == "dds" || ext_lower == "wal" || ext_lower == "pcx";
}

QString SanitizeTempStem(const QString& raw) {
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

} // namespace

TextureCanvasWidget::TextureCanvasWidget(QWidget* parent)
    : QWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    setMinimumSize(260, 220);
}

QImage TextureCanvasWidget::RgbaToQImage(const textures::RgbaImage& img) {
    if (!img.Valid()) {
        return {};
    }
    QImage out(static_cast<int>(img.width), static_cast<int>(img.height), QImage::Format_RGBA8888);
    const std::size_t row_bytes = static_cast<std::size_t>(img.width) * 4U;
    for (std::uint32_t y = 0; y < img.height; ++y) {
        std::memcpy(
            out.scanLine(static_cast<int>(y)),
            img.pixels.data() + static_cast<std::size_t>(y) * row_bytes,
            row_bytes);
    }
    return out;
}

textures::RgbaImage TextureCanvasWidget::QImageToRgba(const QImage& img) {
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        return {};
    }
    const QImage rgba = (img.format() == QImage::Format_RGBA8888)
        ? img
        : img.convertToFormat(QImage::Format_RGBA8888);

    textures::RgbaImage out;
    out.width = static_cast<std::uint32_t>(rgba.width());
    out.height = static_cast<std::uint32_t>(rgba.height());
    const std::size_t row_bytes = static_cast<std::size_t>(out.width) * 4U;
    out.pixels.resize(row_bytes * out.height);

    for (std::uint32_t y = 0; y < out.height; ++y) {
        std::memcpy(
            out.pixels.data() + static_cast<std::size_t>(y) * row_bytes,
            rgba.constScanLine(static_cast<int>(y)),
            row_bytes);
    }
    return out;
}

void TextureCanvasWidget::SetImages(
    const textures::RgbaImage& original,
    const textures::RgbaImage& processed,
    bool fit_view) {
    const QSize prev_size = processed_img_.size();
    original_img_ = RgbaToQImage(original);
    processed_img_ = RgbaToQImage(processed);
    if (original_img_.isNull()) {
        original_img_ = processed_img_;
    }
    RebuildDisplayCaches();

    if (fit_view || prev_size.isEmpty()) {
        FitToView();
    } else {
        update();
    }
}

void TextureCanvasWidget::SetProcessedImage(const textures::RgbaImage& processed) {
    const bool had_img = !processed_img_.isNull();
    processed_img_ = RgbaToQImage(processed);
    if (original_img_.isNull()) {
        original_img_ = processed_img_;
    }
    RebuildDisplayCaches();
    if (!had_img && !processed_img_.isNull()) {
        FitToView();
    } else {
        update();
    }
}

void TextureCanvasWidget::Clear() {
    original_img_ = QImage();
    processed_img_ = QImage();
    display_original_ = QImage();
    display_processed_ = QImage();
    painting_ = false;
    has_clone_source_ = false;
    update();
}

void TextureCanvasWidget::FitToView() {
    if (processed_img_.isNull() || width() <= 8 || height() <= 8) {
        zoom_ = 1.0;
        pan_offset_ = QPointF(0.0, 0.0);
        emit zoomChanged(zoom_ * 100.0);
        update();
        return;
    }

    const double pad = 32.0;
    const double avail_w = std::max(32.0, static_cast<double>(width()) - pad);
    const double avail_h = std::max(32.0, static_cast<double>(height()) - pad);
    const double tile_mult = tiling_preview_ ? 3.0 : 1.0;
    const double zx = avail_w / (static_cast<double>(processed_img_.width()) * tile_mult);
    const double zy = avail_h / (static_cast<double>(processed_img_.height()) * tile_mult);
    zoom_ = std::clamp(std::min(zx, zy), 0.125, 32.0);
    pan_offset_ = QPointF(0.0, 0.0);
    emit zoomChanged(zoom_ * 100.0);
    update();
}

void TextureCanvasWidget::ResetZoom100() {
    zoom_ = 1.0;
    pan_offset_ = QPointF(0.0, 0.0);
    emit zoomChanged(100.0);
    update();
}

void TextureCanvasWidget::ZoomIn() {
    ZoomAtScreenPos(1.25, QPointF(width() * 0.5, height() * 0.5));
}

void TextureCanvasWidget::ZoomOut() {
    ZoomAtScreenPos(0.8, QPointF(width() * 0.5, height() * 0.5));
}

void TextureCanvasWidget::SetChannelView(TextureChannelView mode) {
    if (channel_view_ == mode) return;
    channel_view_ = mode;
    RebuildDisplayCaches();
    update();
}

void TextureCanvasWidget::SetTilingPreview(bool enabled) {
    if (tiling_preview_ == enabled) return;
    tiling_preview_ = enabled;
    update();
}

void TextureCanvasWidget::SetSplitCompare(bool enabled) {
    if (split_compare_ == enabled) return;
    split_compare_ = enabled;
    update();
}

void TextureCanvasWidget::SetSplitRatio(double ratio) {
    split_ratio_ = std::clamp(ratio, 0.02, 0.98);
    update();
}

void TextureCanvasWidget::SetNearestDisplay(bool nearest) {
    if (nearest_display_ == nearest) return;
    nearest_display_ = nearest;
    update();
}

void TextureCanvasWidget::SetPixelGridEnabled(bool enabled) {
    if (show_pixel_grid_ == enabled) return;
    show_pixel_grid_ = enabled;
    update();
}

void TextureCanvasWidget::SetUvOverlay(TextureUvOverlay overlay) {
    uv_overlay_ = std::move(overlay);
    update();
}

void TextureCanvasWidget::ClearUvOverlay() {
    uv_overlay_ = TextureUvOverlay{};
    update();
}

void TextureCanvasWidget::SetShowUvMesh(bool enabled) {
    show_uv_mesh_ = enabled;
    update();
}

void TextureCanvasWidget::SetShowUvVertices(bool enabled) {
    show_uv_vertices_ = enabled;
    update();
}

void TextureCanvasWidget::SetUvSubmeshFilter(int submesh_index) {
    uv_overlay_.active_submesh_filter = submesh_index;
    update();
}

void TextureCanvasWidget::SetUvColor(const QColor& color) {
    if (color.isValid()) {
        uv_color_ = color;
        update();
    }
}

void TextureCanvasWidget::SetUvOpacity(float opacity) {
    uv_opacity_ = std::clamp(opacity, 0.05f, 1.0f);
    update();
}

void TextureCanvasWidget::SetTool(TextureCanvasTool tool) {
    tool_ = tool;
    if (has_hover_) {
        UpdateCursorShape(hover_screen_pos_);
    } else {
        UpdateCursorShape(QPointF(-1000.0, -1000.0));
    }
    update();
}

void TextureCanvasWidget::SetBrushColor(const QColor& color) {
    if (color.isValid()) {
        brush_color_ = color;
    }
}

void TextureCanvasWidget::SetBrushRadius(int radius_px) {
    brush_radius_ = std::clamp(radius_px, 1, 64);
    update();
}

void TextureCanvasWidget::SetBrushOpacity(float opacity) {
    brush_opacity_ = std::clamp(opacity, 0.05f, 1.0f);
}

void TextureCanvasWidget::SetFillTolerance(int tolerance) {
    fill_tolerance_ = std::clamp(tolerance, 0, 128);
}

void TextureCanvasWidget::SetSeamlessPaint(bool seamless) {
    seamless_paint_ = seamless;
}

void TextureCanvasWidget::StartDragOut(const QString& suggested_file_stem) {
    if (processed_img_.isNull()) {
        return;
    }

    const QString temp_dir_path = QDir::tempPath() + "/dequake_studio_drag";
    QDir().mkpath(temp_dir_path);
    const QString png_path = temp_dir_path + "/" + SanitizeTempStem(suggested_file_stem) + ".png";
    processed_img_.save(png_path, "PNG");

    auto* mime = new QMimeData();
    mime->setImageData(processed_img_);
    mime->setUrls({ QUrl::fromLocalFile(png_path) });

    auto* drag = new QDrag(this);
    drag->setMimeData(mime);

    QPixmap thumb = QPixmap::fromImage(
        processed_img_.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    drag->setPixmap(thumb);
    drag->setHotSpot(QPoint(thumb.width() / 2, thumb.height() / 2));
    drag->exec(Qt::CopyAction);
}

QImage TextureCanvasWidget::RenderUvGuideImage(int width, int height) const {
    if (width <= 0 || height <= 0 || uv_overlay_.Empty()) {
        return {};
    }
    QImage out(width, height, QImage::Format_RGBA8888);
    out.fill(Qt::transparent);

    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    DrawUvOverlayOnPainter(p, QRectF(0.0, 0.0, static_cast<qreal>(width), static_cast<qreal>(height)));
    return out;
}

QImage TextureCanvasWidget::ApplyChannelFilter(const QImage& src) const {
    if (src.isNull() || channel_view_ == TextureChannelView::Rgba) {
        return src;
    }

    const QImage rgba = (src.format() == QImage::Format_RGBA8888)
        ? src
        : src.convertToFormat(QImage::Format_RGBA8888);
    QImage out(rgba.width(), rgba.height(), QImage::Format_RGBA8888);

    const int w = rgba.width();
    const int h = rgba.height();
    for (int y = 0; y < h; ++y) {
        const auto* sp = rgba.constScanLine(y);
        auto* dp = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t r = sp[x * 4 + 0];
            const std::uint8_t g = sp[x * 4 + 1];
            const std::uint8_t b = sp[x * 4 + 2];
            const std::uint8_t a = sp[x * 4 + 3];

            switch (channel_view_) {
            case TextureChannelView::RgbOpaque:
                dp[x * 4 + 0] = r; dp[x * 4 + 1] = g; dp[x * 4 + 2] = b; dp[x * 4 + 3] = 255;
                break;
            case TextureChannelView::Red:
                dp[x * 4 + 0] = r; dp[x * 4 + 1] = r; dp[x * 4 + 2] = r; dp[x * 4 + 3] = 255;
                break;
            case TextureChannelView::Green:
                dp[x * 4 + 0] = g; dp[x * 4 + 1] = g; dp[x * 4 + 2] = g; dp[x * 4 + 3] = 255;
                break;
            case TextureChannelView::Blue:
                dp[x * 4 + 0] = b; dp[x * 4 + 1] = b; dp[x * 4 + 2] = b; dp[x * 4 + 3] = 255;
                break;
            case TextureChannelView::Alpha:
                dp[x * 4 + 0] = a; dp[x * 4 + 1] = a; dp[x * 4 + 2] = a; dp[x * 4 + 3] = 255;
                break;
            case TextureChannelView::Rgba:
            default:
                dp[x * 4 + 0] = r; dp[x * 4 + 1] = g; dp[x * 4 + 2] = b; dp[x * 4 + 3] = a;
                break;
            }
        }
    }
    return out;
}

void TextureCanvasWidget::RebuildDisplayCaches() {
    display_original_ = ApplyChannelFilter(original_img_);
    display_processed_ = ApplyChannelFilter(painting_ ? paint_working_ : processed_img_);
}

QRectF TextureCanvasWidget::MainImageScreenRect() const noexcept {
    if (processed_img_.isNull()) {
        return {};
    }
    const double dw = static_cast<double>(processed_img_.width()) * zoom_;
    const double dh = static_cast<double>(processed_img_.height()) * zoom_;
    const double cx = static_cast<double>(width()) * 0.5 + pan_offset_.x();
    const double cy = static_cast<double>(height()) * 0.5 + pan_offset_.y();
    return QRectF(cx - dw * 0.5, cy - dh * 0.5, dw, dh);
}

QPointF TextureCanvasWidget::ScreenToImage(const QPointF& screen_pos) const noexcept {
    const QRectF r = MainImageScreenRect();
    if (r.width() <= 1e-6 || r.height() <= 1e-6) {
        return QPointF(-1.0, -1.0);
    }
    return QPointF(
        (screen_pos.x() - r.left()) / zoom_,
        (screen_pos.y() - r.top()) / zoom_);
}

QPointF TextureCanvasWidget::ImageToScreen(const QPointF& img_pos) const noexcept {
    const QRectF r = MainImageScreenRect();
    return QPointF(r.left() + img_pos.x() * zoom_, r.top() + img_pos.y() * zoom_);
}

bool TextureCanvasWidget::IsNearSplitHandle(const QPointF& screen_pos) const noexcept {
    if (!split_compare_ || processed_img_.isNull()) {
        return false;
    }
    const QRectF r = MainImageScreenRect();
    const double split_x = r.left() + r.width() * split_ratio_;
    return std::abs(screen_pos.x() - split_x) <= 8.0 &&
           screen_pos.y() >= r.top() - 24.0 &&
           screen_pos.y() <= r.bottom() + 24.0;
}

void TextureCanvasWidget::UpdateCursorShape(const QPointF& hover_pos) {
    if (panning_ || space_held_) {
        setCursor(panning_ ? Qt::ClosedHandCursor : Qt::OpenHandCursor);
        return;
    }
    if (dragging_split_ || IsNearSplitHandle(hover_pos)) {
        setCursor(Qt::SplitHCursor);
        return;
    }
    switch (tool_) {
    case TextureCanvasTool::Pan:
        setCursor(Qt::OpenHandCursor);
        break;
    case TextureCanvasTool::Eyedropper:
    case TextureCanvasTool::Brush:
    case TextureCanvasTool::Eraser:
    case TextureCanvasTool::FillBucket:
    case TextureCanvasTool::CloneStamp:
        setCursor(Qt::CrossCursor);
        break;
    }
}

void TextureCanvasWidget::ZoomAtScreenPos(double factor, const QPointF& screen_pos) {
    if (processed_img_.isNull()) return;
    const double new_zoom = std::clamp(zoom_ * factor, 0.125, 64.0);
    if (std::abs(new_zoom - zoom_) < 1e-6) return;

    const QPointF img_before = ScreenToImage(screen_pos);
    zoom_ = new_zoom;

    const double dw = static_cast<double>(processed_img_.width()) * zoom_;
    const double dh = static_cast<double>(processed_img_.height()) * zoom_;
    const double desired_left = screen_pos.x() - img_before.x() * zoom_;
    const double desired_top = screen_pos.y() - img_before.y() * zoom_;
    pan_offset_ = QPointF(
        desired_left + dw * 0.5 - static_cast<double>(width()) * 0.5,
        desired_top + dh * 0.5 - static_cast<double>(height()) * 0.5);

    emit zoomChanged(zoom_ * 100.0);
    update();
}

void TextureCanvasWidget::DrawCheckerboard(QPainter& p, const QRectF& rect) const {
    static const QPixmap tile = []() {
        QPixmap pm(16, 16);
        QPainter tp(&pm);
        tp.fillRect(0, 0, 8, 8, QColor("#2a2f3a"));
        tp.fillRect(8, 8, 8, 8, QColor("#2a2f3a"));
        tp.fillRect(8, 0, 8, 8, QColor("#1f232c"));
        tp.fillRect(0, 8, 8, 8, QColor("#1f232c"));
        return pm;
    }();
    p.drawTiledPixmap(rect, tile);
}

void TextureCanvasWidget::DrawPixelGrid(QPainter& p, const QRectF& img_rect) const {
    if (!show_pixel_grid_ || zoom_ < 8.0 || processed_img_.isNull()) {
        return;
    }
    const int w = processed_img_.width();
    const int h = processed_img_.height();
    p.setPen(QPen(QColor(255, 255, 255, 34), 1.0));

    const int x0 = std::max(0, static_cast<int>(std::floor((0.0 - img_rect.left()) / zoom_)));
    const int x1 = std::min(w, static_cast<int>(std::ceil((static_cast<double>(width()) - img_rect.left()) / zoom_)));
    const int y0 = std::max(0, static_cast<int>(std::floor((0.0 - img_rect.top()) / zoom_)));
    const int y1 = std::min(h, static_cast<int>(std::ceil((static_cast<double>(height()) - img_rect.top()) / zoom_)));

    for (int x = x0; x <= x1; ++x) {
        const double sx = img_rect.left() + x * zoom_;
        p.drawLine(QPointF(sx, img_rect.top()), QPointF(sx, img_rect.bottom()));
    }
    for (int y = y0; y <= y1; ++y) {
        const double sy = img_rect.top() + y * zoom_;
        p.drawLine(QPointF(img_rect.left(), sy), QPointF(img_rect.right(), sy));
    }
}

void TextureCanvasWidget::DrawUvOverlayOnPainter(QPainter& p, const QRectF& dst_rect) const {
    if (uv_overlay_.Empty() || (!show_uv_mesh_ && !show_uv_vertices_)) {
        return;
    }

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor edge_col = uv_color_;
    edge_col.setAlphaF(uv_opacity_);

    QColor vert_fill(255, 232, 92);
    vert_fill.setAlphaF(std::min(1.0f, uv_opacity_ + 0.18f));
    QColor vert_border(15, 23, 42);
    vert_border.setAlphaF(std::min(1.0f, uv_opacity_ + 0.15f));

    const auto uv_to_pt = [&](const QPointF& uv) noexcept -> QPointF {
        return QPointF(
            dst_rect.left() + uv.x() * dst_rect.width(),
            dst_rect.top() + uv.y() * dst_rect.height());
    };

    const int filter = uv_overlay_.active_submesh_filter;
    for (int si = 0; si < static_cast<int>(uv_overlay_.submeshes.size()); ++si) {
        if (filter >= 0 && si != filter) {
            continue;
        }
        const auto& sub = uv_overlay_.submeshes[static_cast<std::size_t>(si)];
        if (sub.uvs.empty()) continue;

        if (show_uv_mesh_ && sub.indices.size() >= 3U) {
            QPainterPath wire;
            const std::size_t tri_count = sub.indices.size() / 3U;
            for (std::size_t t = 0; t < tri_count; ++t) {
                const std::uint32_t i0 = sub.indices[t * 3U + 0];
                const std::uint32_t i1 = sub.indices[t * 3U + 1];
                const std::uint32_t i2 = sub.indices[t * 3U + 2];
                if (i0 >= sub.uvs.size() || i1 >= sub.uvs.size() || i2 >= sub.uvs.size()) {
                    continue;
                }
                const QPointF p0 = uv_to_pt(sub.uvs[i0]);
                const QPointF p1 = uv_to_pt(sub.uvs[i1]);
                const QPointF p2 = uv_to_pt(sub.uvs[i2]);
                wire.moveTo(p0);
                wire.lineTo(p1);
                wire.lineTo(p2);
                wire.lineTo(p0);
            }
            p.setPen(QPen(edge_col, 1.15));
            p.setBrush(Qt::NoBrush);
            p.drawPath(wire);
        }

        if (show_uv_vertices_) {
            const qreal r = std::clamp<qreal>(dst_rect.width() / 220.0, 2.0, 3.6);
            p.setPen(QPen(vert_border, 1.0));
            p.setBrush(vert_fill);
            for (const QPointF& uv : sub.uvs) {
                p.drawEllipse(uv_to_pt(uv), r, r);
            }
        }
    }

    p.restore();
}

void TextureCanvasWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor("#12151c"));

    if (display_processed_.isNull()) {
        p.setPen(QColor("#7d8797"));
        p.drawText(
            rect(),
            Qt::AlignCenter,
            "Select a texture from the catalog, pick one from Model Studio / Map Viewer,\n"
            "paste from clipboard (Ctrl+V), or drag & drop an image file here.");
        if (drop_hover_) {
            p.setPen(QPen(QColor("#38bdf8"), 3.0, Qt::DashLine));
            p.drawRect(rect().adjusted(6, 6, -6, -6));
        }
        return;
    }

    const QRectF main_rect = MainImageScreenRect();
    p.setRenderHint(QPainter::SmoothPixmapTransform, !nearest_display_);

    auto draw_one_tile = [&](const QRectF& tile_rect, bool allow_split) {
        DrawCheckerboard(p, tile_rect);
        if (allow_split && split_compare_ && !display_original_.isNull()) {
            const double split_x = tile_rect.left() + tile_rect.width() * split_ratio_;

            p.save();
            p.setClipRect(QRectF(tile_rect.left(), tile_rect.top(),
                                 std::max(0.0, split_x - tile_rect.left()), tile_rect.height()));
            p.drawImage(tile_rect, display_original_);
            p.restore();

            p.save();
            p.setClipRect(QRectF(split_x, tile_rect.top(),
                                 std::max(0.0, tile_rect.right() - split_x), tile_rect.height()));
            p.drawImage(tile_rect, display_processed_);
            p.restore();
        } else {
            p.drawImage(tile_rect, display_processed_);
        }
    };

    if (tiling_preview_) {
        for (int ty = -1; ty <= 1; ++ty) {
            for (int tx = -1; tx <= 1; ++tx) {
                const QRectF tr = main_rect.translated(tx * main_rect.width(), ty * main_rect.height());
                draw_one_tile(tr, tx == 0 && ty == 0);
            }
        }
        p.setPen(QPen(QColor("#38bdf8"), 1.5, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(main_rect);
    } else {
        draw_one_tile(main_rect, true);
        p.setPen(QPen(QColor("#3a4252"), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(main_rect);
    }

    DrawPixelGrid(p, main_rect);
    DrawUvOverlayOnPainter(p, main_rect);

    // Линия шторки "До / После"
    if (split_compare_) {
        const double sx = main_rect.left() + main_rect.width() * split_ratio_;
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor("#facc15"), 2.0));
        p.drawLine(QPointF(sx, main_rect.top() - 12.0), QPointF(sx, main_rect.bottom() + 12.0));

        // Метки BEFORE / AFTER
        QFont badge_font("Consolas", 8, QFont::Bold);
        p.setFont(badge_font);
        const QRectF left_badge(sx - 66.0, main_rect.top() + 6.0, 58.0, 18.0);
        const QRectF right_badge(sx + 8.0, main_rect.top() + 6.0, 52.0, 18.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(15, 23, 42, 190));
        p.drawRoundedRect(left_badge, 3.0, 3.0);
        p.drawRoundedRect(right_badge, 3.0, 3.0);
        p.setPen(QColor("#fde047"));
        p.drawText(left_badge, Qt::AlignCenter, "BEFORE");
        p.setPen(QColor("#4ade80"));
        p.drawText(right_badge, Qt::AlignCenter, "AFTER");
    }

    // Контур кисти и источник клон-штампа
    if (has_hover_ && !panning_ && !space_held_ &&
        (tool_ == TextureCanvasTool::Brush ||
         tool_ == TextureCanvasTool::Eraser ||
         tool_ == TextureCanvasTool::CloneStamp)) {
        const double rad_screen = std::max(2.0, static_cast<double>(brush_radius_) * zoom_);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(255, 255, 255, 210), 1.2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(hover_screen_pos_, rad_screen, rad_screen);

        if (tool_ == TextureCanvasTool::CloneStamp && has_clone_source_) {
            const QPointF src_pt = painting_
                ? ImageToScreen(ScreenToImage(hover_screen_pos_) + QPointF(clone_offset_px_))
                : ImageToScreen(QPointF(clone_source_px_) + QPointF(0.5, 0.5));
            p.setPen(QPen(QColor("#f97316"), 1.5));
            p.drawLine(src_pt + QPointF(-6, 0), src_pt + QPointF(6, 0));
            p.drawLine(src_pt + QPointF(0, -6), src_pt + QPointF(0, 6));
            p.drawEllipse(src_pt, 4.0, 4.0);
        }
    }

    if (drop_hover_) {
        p.setPen(QPen(QColor("#38bdf8"), 3.0, Qt::DashLine));
        p.setBrush(QColor(56, 189, 248, 24));
        p.drawRect(rect().adjusted(4, 4, -4, -4));
    }
}

void TextureCanvasWidget::wheelEvent(QWheelEvent* event) {
    if (processed_img_.isNull()) return;
    const double steps = static_cast<double>(event->angleDelta().y()) / 120.0;
    if (std::abs(steps) > 1e-4) {
        ZoomAtScreenPos(std::pow(1.2, steps), event->position());
    }
    event->accept();
}

void TextureCanvasWidget::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);
    last_mouse_screen_ = event->position();
    hover_screen_pos_ = event->position();
    has_hover_ = true;

    if (processed_img_.isNull()) return;

    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && (space_held_ || tool_ == TextureCanvasTool::Pan))) {
        if (event->button() == Qt::LeftButton && IsNearSplitHandle(event->position())) {
            dragging_split_ = true;
            UpdateCursorShape(event->position());
            return;
        }
        panning_ = true;
        UpdateCursorShape(event->position());
        return;
    }

    if (event->button() == Qt::LeftButton && IsNearSplitHandle(event->position())) {
        dragging_split_ = true;
        UpdateCursorShape(event->position());
        return;
    }

    const QPointF img_pos = ScreenToImage(event->position());

    // Правая кнопка в режимах рисования работает как быстрая пипетка
    if (event->button() == Qt::RightButton) {
        PickColorAt(img_pos);
        return;
    }

    if (event->button() != Qt::LeftButton) {
        return;
    }

    if (tool_ == TextureCanvasTool::Eyedropper) {
        PickColorAt(img_pos);
        return;
    }

    if (tool_ == TextureCanvasTool::CloneStamp && (event->modifiers() & Qt::AltModifier)) {
        const int ix = static_cast<int>(std::floor(img_pos.x()));
        const int iy = static_cast<int>(std::floor(img_pos.y()));
        if (ix >= 0 && iy >= 0 && ix < processed_img_.width() && iy < processed_img_.height()) {
            clone_source_px_ = QPoint(ix, iy);
            has_clone_source_ = true;
            update();
        }
        return;
    }

    if (tool_ == TextureCanvasTool::FillBucket) {
        const int ix = static_cast<int>(std::floor(img_pos.x()));
        const int iy = static_cast<int>(std::floor(img_pos.y()));
        if (ix >= 0 && iy >= 0 && ix < processed_img_.width() && iy < processed_img_.height()) {
            ApplyFloodFill(ix, iy);
        }
        return;
    }

    if (tool_ == TextureCanvasTool::Brush ||
        tool_ == TextureCanvasTool::Eraser ||
        tool_ == TextureCanvasTool::CloneStamp) {
        BeginPaintStroke(img_pos);
    }
}

void TextureCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    hover_screen_pos_ = event->position();
    has_hover_ = true;

    if (dragging_split_) {
        const QRectF r = MainImageScreenRect();
        if (r.width() > 1.0) {
            split_ratio_ = std::clamp((event->position().x() - r.left()) / r.width(), 0.02, 0.98);
            update();
        }
        return;
    }

    if (panning_) {
        const QPointF delta = event->position() - last_mouse_screen_;
        last_mouse_screen_ = event->position();
        pan_offset_ += delta;
        update();
        return;
    }

    const QPointF img_pos = ScreenToImage(event->position());
    if (painting_) {
        ContinuePaintStroke(img_pos);
    }

    if (!processed_img_.isNull()) {
        const int ix = static_cast<int>(std::floor(img_pos.x()));
        const int iy = static_cast<int>(std::floor(img_pos.y()));
        const bool inside = (ix >= 0 && iy >= 0 &&
                             ix < processed_img_.width() && iy < processed_img_.height());
        const QImage& sample_src = painting_ ? paint_working_ : processed_img_;
        const QColor col = inside ? sample_src.pixelColor(ix, iy) : QColor();
        const float u = static_cast<float>(img_pos.x() / std::max(1, processed_img_.width()));
        const float v = static_cast<float>(img_pos.y() / std::max(1, processed_img_.height()));
        emit cursorInfoChanged(ix, iy, col, u, v, inside);
    }

    UpdateCursorShape(event->position());
    if (tool_ == TextureCanvasTool::Brush ||
        tool_ == TextureCanvasTool::Eraser ||
        tool_ == TextureCanvasTool::CloneStamp) {
        update();
    }
}

void TextureCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (dragging_split_ && event->button() == Qt::LeftButton) {
        dragging_split_ = false;
        UpdateCursorShape(event->position());
        return;
    }
    if (panning_ && (event->button() == Qt::MiddleButton || event->button() == Qt::LeftButton)) {
        panning_ = false;
        UpdateCursorShape(event->position());
        return;
    }
    if (painting_ && event->button() == Qt::LeftButton) {
        EndPaintStroke();
    }
}

void TextureCanvasWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        space_held_ = true;
        UpdateCursorShape(hover_screen_pos_);
        return;
    }
    if (event->key() == Qt::Key_F) {
        FitToView();
        return;
    }
    if (event->key() == Qt::Key_0 || event->key() == Qt::Key_1) {
        ResetZoom100();
        return;
    }
    QWidget::keyPressEvent(event);
}

void TextureCanvasWidget::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        space_held_ = false;
        UpdateCursorShape(hover_screen_pos_);
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void TextureCanvasWidget::leaveEvent(QEvent*) {
    has_hover_ = false;
    emit cursorInfoChanged(-1, -1, QColor(), 0.0f, 0.0f, false);
    update();
}

void TextureCanvasWidget::dragEnterEvent(QDragEnterEvent* event) {
    const QMimeData* mime = event->mimeData();
    if (!mime) return;

    if (mime->hasImage()) {
        drop_hover_ = true;
        event->acceptProposedAction();
        update();
        return;
    }

    if (mime->hasUrls()) {
        for (const QUrl& url : mime->urls()) {
            if (!url.isLocalFile()) continue;
            const QString ext = QFileInfo(url.toLocalFile()).suffix().toLower();
            if (IsSupportedImageExtension(ext)) {
                drop_hover_ = true;
                event->acceptProposedAction();
                update();
                return;
            }
        }
    }
}

void TextureCanvasWidget::dragLeaveEvent(QDragLeaveEvent*) {
    drop_hover_ = false;
    update();
}

void TextureCanvasWidget::dropEvent(QDropEvent* event) {
    drop_hover_ = false;
    update();

    const QMimeData* mime = event->mimeData();
    if (!mime) return;

    if (mime->hasUrls()) {
        for (const QUrl& url : mime->urls()) {
            if (!url.isLocalFile()) continue;
            const QString local = url.toLocalFile();
            const QString ext = QFileInfo(local).suffix().toLower();
            if (IsSupportedImageExtension(ext)) {
                event->acceptProposedAction();
                const bool shift = (event->modifiers() & Qt::ShiftModifier) != 0;
                emit fileDropped(local, shift);
                return;
            }
        }
    }

    if (mime->hasImage()) {
        const QImage img = qvariant_cast<QImage>(mime->imageData());
        if (!img.isNull()) {
            event->acceptProposedAction();
            emit imageDropped(img, "Dropped Image");
        }
    }
}

void TextureCanvasWidget::PickColorAt(const QPointF& img_pos) {
    if (processed_img_.isNull()) return;
    const int ix = static_cast<int>(std::floor(img_pos.x()));
    const int iy = static_cast<int>(std::floor(img_pos.y()));
    if (ix < 0 || iy < 0 || ix >= processed_img_.width() || iy >= processed_img_.height()) {
        return;
    }
    const QColor c = processed_img_.pixelColor(ix, iy);
    brush_color_ = c;
    emit colorPicked(c);
}

void TextureCanvasWidget::BeginPaintStroke(const QPointF& img_pos) {
    if (processed_img_.isNull()) return;
    if (tool_ == TextureCanvasTool::CloneStamp && !has_clone_source_) {
        return;
    }

    paint_working_ = processed_img_.convertToFormat(QImage::Format_RGBA8888);
    paint_snapshot_ = paint_working_.copy();
    painting_ = true;
    last_paint_pos_ = img_pos;

    const int ix = static_cast<int>(std::floor(img_pos.x()));
    const int iy = static_cast<int>(std::floor(img_pos.y()));
    if (tool_ == TextureCanvasTool::CloneStamp) {
        clone_offset_px_ = clone_source_px_ - QPoint(ix, iy);
        StampCloneDab(ix, iy);
    } else {
        StampBrushDab(ix, iy);
    }

    display_processed_ = ApplyChannelFilter(paint_working_);
    update();
}

void TextureCanvasWidget::ContinuePaintStroke(const QPointF& img_pos) {
    if (!painting_) return;

    const double dx = img_pos.x() - last_paint_pos_.x();
    const double dy = img_pos.y() - last_paint_pos_.y();
    const double dist = std::hypot(dx, dy);
    const double step = std::max(0.5, static_cast<double>(brush_radius_) * 0.35);
    const int steps = std::max(1, static_cast<int>(std::ceil(dist / step)));

    for (int s = 1; s <= steps; ++s) {
        const double t = static_cast<double>(s) / static_cast<double>(steps);
        const int ix = static_cast<int>(std::floor(last_paint_pos_.x() + dx * t));
        const int iy = static_cast<int>(std::floor(last_paint_pos_.y() + dy * t));
        if (tool_ == TextureCanvasTool::CloneStamp) {
            StampCloneDab(ix, iy);
        } else {
            StampBrushDab(ix, iy);
        }
    }

    last_paint_pos_ = img_pos;
    display_processed_ = ApplyChannelFilter(paint_working_);
    update();
}

void TextureCanvasWidget::EndPaintStroke() {
    if (!painting_) return;
    painting_ = false;
    processed_img_ = paint_working_;
    display_processed_ = ApplyChannelFilter(processed_img_);

    QString label = "Brush Stroke";
    if (tool_ == TextureCanvasTool::Eraser)          label = "Eraser Stroke";
    else if (tool_ == TextureCanvasTool::CloneStamp) label = "Clone Stamp";

    emit paintStrokeFinished(QImageToRgba(processed_img_), label);
    paint_working_ = QImage();
    paint_snapshot_ = QImage();
    update();
}

void TextureCanvasWidget::StampBrushDab(int cx, int cy) {
    const int w = paint_working_.width();
    const int h = paint_working_.height();
    const int r = std::max(1, brush_radius_);
    const float r_f = static_cast<float>(r);
    const bool erase = (tool_ == TextureCanvasTool::Eraser);

    for (int dy = -r; dy <= r; ++dy) {
        for (int dx = -r; dx <= r; ++dx) {
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
            if (dist > r_f) continue;

            int px = cx + dx;
            int py = cy + dy;
            if (seamless_paint_) {
                px = WrapInt(px, w);
                py = WrapInt(py, h);
            } else if (px < 0 || py < 0 || px >= w || py >= h) {
                continue;
            }

            // Мягкое сглаживание внешнего 1px края кисти
            const float edge_falloff = (r <= 1) ? 1.0f : std::clamp((r_f - dist) * 1.4f, 0.0f, 1.0f);
            const float alpha = brush_opacity_ * edge_falloff;

            auto* dst = paint_working_.scanLine(py) + px * 4;
            if (erase) {
                const float cur_a = static_cast<float>(dst[3]) / 255.0f;
                dst[3] = static_cast<std::uint8_t>(std::lround(std::clamp(cur_a * (1.0f - alpha), 0.0f, 1.0f) * 255.0f));
            } else {
                const float inv = 1.0f - alpha;
                dst[0] = static_cast<std::uint8_t>(std::clamp(std::lround(dst[0] * inv + brush_color_.red() * alpha), 0L, 255L));
                dst[1] = static_cast<std::uint8_t>(std::clamp(std::lround(dst[1] * inv + brush_color_.green() * alpha), 0L, 255L));
                dst[2] = static_cast<std::uint8_t>(std::clamp(std::lround(dst[2] * inv + brush_color_.blue() * alpha), 0L, 255L));
                dst[3] = static_cast<std::uint8_t>(std::clamp(std::lround(dst[3] * inv + brush_color_.alpha() * alpha), 0L, 255L));
            }
        }
    }
}

void TextureCanvasWidget::StampCloneDab(int cx, int cy) {
    const int w = paint_working_.width();
    const int h = paint_working_.height();
    const int r = std::max(1, brush_radius_);
    const float r_f = static_cast<float>(r);

    for (int dy = -r; dy <= r; ++dy) {
        for (int dx = -r; dx <= r; ++dx) {
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
            if (dist > r_f) continue;

            int dst_x = cx + dx;
            int dst_y = cy + dy;
            int src_x = dst_x + clone_offset_px_.x();
            int src_y = dst_y + clone_offset_px_.y();

            if (seamless_paint_) {
                dst_x = WrapInt(dst_x, w);
                dst_y = WrapInt(dst_y, h);
                src_x = WrapInt(src_x, w);
                src_y = WrapInt(src_y, h);
            } else {
                if (dst_x < 0 || dst_y < 0 || dst_x >= w || dst_y >= h) continue;
                if (src_x < 0 || src_y < 0 || src_x >= w || src_y >= h) continue;
            }

            const float edge_falloff = (r <= 1) ? 1.0f : std::clamp((r_f - dist) * 1.25f, 0.0f, 1.0f);
            const float alpha = brush_opacity_ * edge_falloff;
            const float inv = 1.0f - alpha;

            const auto* src = paint_snapshot_.constScanLine(src_y) + src_x * 4;
            auto* dst = paint_working_.scanLine(dst_y) + dst_x * 4;
            for (int ch = 0; ch < 4; ++ch) {
                dst[ch] = static_cast<std::uint8_t>(std::clamp(std::lround(dst[ch] * inv + src[ch] * alpha), 0L, 255L));
            }
        }
    }
}

void TextureCanvasWidget::ApplyFloodFill(int start_x, int start_y) {
    QImage work = processed_img_.convertToFormat(QImage::Format_RGBA8888);
    const int w = work.width();
    const int h = work.height();
    const auto* seed = work.constScanLine(start_y) + start_x * 4;
    const std::uint8_t sr = seed[0], sg = seed[1], sb = seed[2], sa = seed[3];

    const std::uint8_t fr = static_cast<std::uint8_t>(brush_color_.red());
    const std::uint8_t fg = static_cast<std::uint8_t>(brush_color_.green());
    const std::uint8_t fb = static_cast<std::uint8_t>(brush_color_.blue());
    const std::uint8_t fa = static_cast<std::uint8_t>(brush_color_.alpha());

    if (sr == fr && sg == fg && sb == fb && sa == fa) {
        return;
    }

    auto matches_seed = [&](const std::uint8_t* p) noexcept -> bool {
        return std::abs(static_cast<int>(p[0]) - static_cast<int>(sr)) <= fill_tolerance_ &&
               std::abs(static_cast<int>(p[1]) - static_cast<int>(sg)) <= fill_tolerance_ &&
               std::abs(static_cast<int>(p[2]) - static_cast<int>(sb)) <= fill_tolerance_ &&
               std::abs(static_cast<int>(p[3]) - static_cast<int>(sa)) <= fill_tolerance_;
    };

    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * h, 0U);
    std::queue<QPoint> q;
    visited[static_cast<std::size_t>(start_y) * w + start_x] = 1U;
    q.emplace(start_x, start_y);

    const float alpha = brush_opacity_;
    const float inv = 1.0f - alpha;

    while (!q.empty()) {
        const QPoint pt = q.front();
        q.pop();

        auto* px = work.scanLine(pt.y()) + pt.x() * 4;
        px[0] = static_cast<std::uint8_t>(std::clamp(std::lround(px[0] * inv + fr * alpha), 0L, 255L));
        px[1] = static_cast<std::uint8_t>(std::clamp(std::lround(px[1] * inv + fg * alpha), 0L, 255L));
        px[2] = static_cast<std::uint8_t>(std::clamp(std::lround(px[2] * inv + fb * alpha), 0L, 255L));
        px[3] = static_cast<std::uint8_t>(std::clamp(std::lround(px[3] * inv + fa * alpha), 0L, 255L));

        static constexpr int kDx[4] = { -1, 1, 0, 0 };
        static constexpr int kDy[4] = { 0, 0, -1, 1 };
        for (int d = 0; d < 4; ++d) {
            int nx = pt.x() + kDx[d];
            int ny = pt.y() + kDy[d];
            if (seamless_paint_) {
                nx = WrapInt(nx, w);
                ny = WrapInt(ny, h);
            } else if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                continue;
            }
            const std::size_t idx = static_cast<std::size_t>(ny) * w + nx;
            if (visited[idx]) continue;
            const auto* np = work.constScanLine(ny) + nx * 4;
            if (matches_seed(np)) {
                visited[idx] = 1U;
                q.emplace(nx, ny);
            }
        }
    }

    processed_img_ = work;
    display_processed_ = ApplyChannelFilter(processed_img_);
    emit paintStrokeFinished(QImageToRgba(processed_img_), "Flood Fill");
    update();
}

} // namespace dequake::app
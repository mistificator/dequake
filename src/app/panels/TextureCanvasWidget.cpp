#include "TextureCanvasWidget.hpp"
#include "textures/TextureAtlasPacker.hpp"
#include "textures/TextureProcessor.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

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
#include <QUrl>
#include <QWheelEvent>

namespace dequake::app {

namespace {

bool IsPaintDrawingTool(TextureCanvasTool t) noexcept {
    return t == TextureCanvasTool::Pencil ||
           t == TextureCanvasTool::Brush ||
           t == TextureCanvasTool::Eraser ||
           t == TextureCanvasTool::CloneStamp ||
           t == TextureCanvasTool::Blur ||
           t == TextureCanvasTool::Unsharp;
}

textures::PaintMode ToolToPaintMode(TextureCanvasTool t) noexcept {
    switch (t) {
    case TextureCanvasTool::Pencil:     return textures::PaintMode::Pencil;
    case TextureCanvasTool::Eraser:     return textures::PaintMode::Eraser;
    case TextureCanvasTool::CloneStamp: return textures::PaintMode::CloneStamp;
    case TextureCanvasTool::Blur:       return textures::PaintMode::Blur;
    case TextureCanvasTool::Unsharp:    return textures::PaintMode::Unsharp;
    case TextureCanvasTool::Brush:
    default:                            return textures::PaintMode::Brush;
    }
}

} // namespace

TextureCanvasWidget::TextureCanvasWidget(QWidget* parent)
    : QWidget(parent) {
    setMouseTracking(true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(240, 240);

    brush_settings_.mode = textures::PaintMode::Brush;
    brush_settings_.shape = textures::BrushShape::Round;
    brush_settings_.color = textures::RgbaColor{ 255, 255, 255, 255 };
    brush_settings_.size = 5;
    brush_settings_.hardness = 0.85f;
    brush_settings_.opacity = 1.0f;
    brush_settings_.spacing = 0.25f;
    brush_settings_.filter_radius = 2;
    brush_settings_.seamless_wrap = true;
    brush_settings_.pixel_perfect = true;

    ants_timer_ = new QTimer(this);
    ants_timer_->setInterval(120);
    connect(ants_timer_, &QTimer::timeout, this, [this]() {
        ants_phase_ = (ants_phase_ + 1) % 8;
        update();
    });

    UpdateCursorShape();
}

textures::RgbaColor TextureCanvasWidget::QColorToRgba(const QColor& c) noexcept {
    return textures::RgbaColor{
        static_cast<std::uint8_t>(std::clamp(c.red(), 0, 255)),
        static_cast<std::uint8_t>(std::clamp(c.green(), 0, 255)),
        static_cast<std::uint8_t>(std::clamp(c.blue(), 0, 255)),
        static_cast<std::uint8_t>(std::clamp(c.alpha(), 0, 255))
    };
}

QColor TextureCanvasWidget::RgbaToQColor(textures::RgbaColor c) noexcept {
    return QColor(c.r, c.g, c.b, c.a);
}

QString TextureCanvasWidget::PaintToolActionLabel(TextureCanvasTool tool) {
    switch (tool) {
    case TextureCanvasTool::Pencil:     return QStringLiteral("Pencil");
    case TextureCanvasTool::Brush:      return QStringLiteral("Brush");
    case TextureCanvasTool::Eraser:     return QStringLiteral("Eraser");
    case TextureCanvasTool::CloneStamp: return QStringLiteral("Clone Stamp");
    case TextureCanvasTool::Blur:       return QStringLiteral("Blur");
    case TextureCanvasTool::Unsharp:    return QStringLiteral("Unsharp");
    case TextureCanvasTool::FillBucket: return QStringLiteral("Fill");
    default:                            return QStringLiteral("Paint");
    }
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
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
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
    if (paint_session_.IsActive()) {
        paint_session_.Finish();
    }
    if (fit_view) {
        CancelFloatingLayer();
        ClearSelection();
        has_last_paint_point_ = false;
        has_clone_source_ = false;
    }

    original_rgba_ = original;
    processed_rgba_ = processed;
    if (selection_rect_ && processed_rgba_.Valid()) {
        const textures::PixelRect bounds{
            0, 0, static_cast<int>(processed_rgba_.width), static_cast<int>(processed_rgba_.height)
        };
        const auto clamped = bounds.Intersect(*selection_rect_);
        if (clamped.Empty()) {
            ClearSelection();
        } else {
            selection_rect_ = clamped;
        }
    }

    RebuildDisplayImages();
    if (fit_view) {
        FitToView();
    } else {
        update();
    }
}

void TextureCanvasWidget::SetProcessedImage(const textures::RgbaImage& processed) {
    if (paint_session_.IsActive()) {
        paint_session_.Finish();
    }
    const bool size_changed =
        processed_rgba_.Valid() &&
        (processed.width != processed_rgba_.width || processed.height != processed_rgba_.height);
    processed_rgba_ = processed;
    if (size_changed) {
        if (floating_active_) {
            CancelFloatingLayer();
        }
        if (selection_rect_) {
            ClearSelection();
        }
        has_last_paint_point_ = false;
    }
    RebuildDisplayImages();
    update();
}

void TextureCanvasWidget::Clear() {
    if (paint_session_.IsActive()) {
        paint_session_.Finish();
    }
    CancelFloatingLayer();
    ClearSelection();
    has_last_paint_point_ = false;
    has_clone_source_ = false;
    original_rgba_ = {};
    processed_rgba_ = {};
    original_qimg_ = {};
    processed_qimg_ = {};
    update();
}

QImage TextureCanvasWidget::ApplyChannelFilter(const textures::RgbaImage& src) const {
    if (!src.Valid()) {
        return {};
    }
    if (channel_view_ == TextureChannelView::Rgba) {
        return RgbaToQImage(src);
    }

    QImage out(static_cast<int>(src.width), static_cast<int>(src.height), QImage::Format_RGBA8888);
    for (std::uint32_t y = 0; y < src.height; ++y) {
        std::uint8_t* dst = out.scanLine(static_cast<int>(y));
        const std::uint8_t* row = src.pixels.data() + static_cast<std::size_t>(y) * src.width * 4U;
        for (std::uint32_t x = 0; x < src.width; ++x) {
            const std::uint8_t r = row[x * 4U + 0];
            const std::uint8_t g = row[x * 4U + 1];
            const std::uint8_t b = row[x * 4U + 2];
            const std::uint8_t a = row[x * 4U + 3];
            std::uint8_t* d = dst + x * 4U;
            switch (channel_view_) {
            case TextureChannelView::RgbOpaque:
                d[0] = r; d[1] = g; d[2] = b; d[3] = 255;
                break;
            case TextureChannelView::Red:
                d[0] = r; d[1] = r; d[2] = r; d[3] = 255;
                break;
            case TextureChannelView::Green:
                d[0] = g; d[1] = g; d[2] = g; d[3] = 255;
                break;
            case TextureChannelView::Blue:
                d[0] = b; d[1] = b; d[2] = b; d[3] = 255;
                break;
            case TextureChannelView::Alpha:
                d[0] = a; d[1] = a; d[2] = a; d[3] = 255;
                break;
            case TextureChannelView::Rgba:
            default:
                d[0] = r; d[1] = g; d[2] = b; d[3] = a;
                break;
            }
        }
    }
    return out;
}

void TextureCanvasWidget::RebuildDisplayImages() {
    processed_qimg_ = ApplyChannelFilter(processed_rgba_);
    original_qimg_ = ApplyChannelFilter(original_rgba_);
    if (floating_active_ && floating_image_.Valid()) {
        floating_qimg_ = ApplyChannelFilter(floating_image_);
    } else {
        floating_qimg_ = {};
    }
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

void TextureCanvasWidget::SetNearestDisplay(bool nearest) {
    if (nearest_display_ == nearest) return;
    nearest_display_ = nearest;
    update();
}

void TextureCanvasWidget::SetChannelView(TextureChannelView view) {
    if (channel_view_ == view) return;
    channel_view_ = view;
    RebuildDisplayImages();
    update();
}

void TextureCanvasWidget::FitToView() {
    pan_offset_ = QPointF(0.0, 0.0);
    if (!processed_rgba_.Valid() || width() <= 32 || height() <= 32) {
        zoom_ = 1.0;
        update();
        return;
    }
    const double avail_w = static_cast<double>(width() - 36);
    const double avail_h = static_cast<double>(height() - 36);
    const double sx = avail_w / static_cast<double>(processed_rgba_.width);
    const double sy = avail_h / static_cast<double>(processed_rgba_.height);
    zoom_ = std::clamp(std::min(sx, sy), 0.1, 48.0);
    update();
}

void TextureCanvasWidget::ResetZoom100() {
    zoom_ = 1.0;
    pan_offset_ = QPointF(0.0, 0.0);
    update();
}

void TextureCanvasWidget::StartDragOut(const QString& suggested_stem) {
    if (!processed_rgba_.Valid()) {
        return;
    }
    const textures::RgbaImage out_img = CopyActiveRegion();
    if (!out_img.Valid()) {
        return;
    }

    const QString temp_dir = QDir::tempPath() + "/dequake_studio_drag";
    QDir().mkpath(temp_dir);
    QString clean = suggested_stem.isEmpty() ? QString("texture") : suggested_stem;
    clean.replace('/', '_');
    clean.replace('\\', '_');
    const QString temp_file = temp_dir + "/" + clean + ".png";

    try {
        textures::TextureAtlasPacker::SavePng(
            std::filesystem::path(temp_file.toStdU16String()), out_img);
    } catch (...) {
        return;
    }

    auto* mime = new QMimeData();
    mime->setUrls({ QUrl::fromLocalFile(temp_file) });
    mime->setImageData(RgbaToQImage(out_img));

    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->setPixmap(QPixmap::fromImage(
        RgbaToQImage(out_img).scaled(64, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    drag->exec(Qt::CopyAction);
}

void TextureCanvasWidget::SetUvOverlay(TextureUvOverlay overlay) {
    uv_overlay_ = std::move(overlay);
    update();
}

void TextureCanvasWidget::ClearUvOverlay() {
    uv_overlay_ = {};
    update();
}

void TextureCanvasWidget::SetShowUvMesh(bool show) {
    show_uv_mesh_ = show;
    update();
}

void TextureCanvasWidget::SetShowUvVertices(bool show) {
    show_uv_verts_ = show;
    update();
}

void TextureCanvasWidget::SetUvSubmeshFilter(int submesh_index) {
    uv_overlay_.active_submesh_filter = submesh_index;
    update();
}

void TextureCanvasWidget::SetUvOpacity(float opacity) {
    uv_opacity_ = std::clamp(opacity, 0.05f, 1.0f);
    update();
}

void TextureCanvasWidget::SetUvColor(const QColor& color) {
    if (color.isValid()) {
        uv_color_ = color;
        update();
    }
}

QImage TextureCanvasWidget::RenderUvGuideImage(int img_w, int img_h) const {
    if (uv_overlay_.Empty() || img_w <= 0 || img_h <= 0) {
        return {};
    }
    QImage guide(img_w, img_h, QImage::Format_RGBA8888);
    guide.fill(Qt::transparent);
    QPainter p(&guide);
    p.setRenderHint(QPainter::Antialiasing, true);
    DrawUvOverlay(p, QRectF(0.0, 0.0, static_cast<double>(img_w), static_cast<double>(img_h)));
    p.end();
    return guide;
}

void TextureCanvasWidget::SetTool(TextureCanvasTool tool) {
    if (tool_ == tool) {
        return;
    }
    if (paint_session_.IsActive()) {
        FinishActivePaintStroke();
    }
    if (floating_active_ && tool != TextureCanvasTool::SelectRect && tool != TextureCanvasTool::Pan) {
        CommitFloatingLayer();
    }
    tool_ = tool;
    if (IsPaintDrawingTool(tool_)) {
        brush_settings_.mode = ToolToPaintMode(tool_);
    }
    UpdateCursorShape();
    update();
}

void TextureCanvasWidget::SetBrushColor(const QColor& color) {
    if (color.isValid()) {
        brush_settings_.color = QColorToRgba(color);
        update();
    }
}

void TextureCanvasWidget::SetSecondaryColor(const QColor& color) {
    if (color.isValid()) {
        secondary_color_ = color;
    }
}

void TextureCanvasWidget::SetBrushRadius(int radius) {
    const int r = std::clamp(radius, 1, 64);
    brush_settings_.size = std::clamp(r * 2 - 1, 1, 128);
    update();
}

void TextureCanvasWidget::SetBrushSize(int size_px) {
    brush_settings_.size = std::clamp(size_px, 1, 128);
    update();
}

void TextureCanvasWidget::SetBrushHardness(float hardness) {
    brush_settings_.hardness = std::clamp(hardness, 0.0f, 1.0f);
    update();
}

void TextureCanvasWidget::SetBrushShape(textures::BrushShape shape) {
    brush_settings_.shape = shape;
    update();
}

void TextureCanvasWidget::SetBrushOpacity(float opacity) {
    brush_settings_.opacity = std::clamp(opacity, 0.01f, 1.0f);
}

void TextureCanvasWidget::SetBrushSpacing(float spacing) {
    brush_settings_.spacing = std::clamp(spacing, 0.05f, 2.0f);
}

void TextureCanvasWidget::SetFilterRadius(int radius_px) {
    brush_settings_.filter_radius = std::clamp(radius_px, 1, 3);
}

void TextureCanvasWidget::SetPixelPerfect(bool enabled) {
    brush_settings_.pixel_perfect = enabled;
}

void TextureCanvasWidget::SetLockAlpha(bool enabled) {
    brush_settings_.lock_alpha = enabled;
}

void TextureCanvasWidget::SetFillTolerance(int tolerance) {
    fill_tolerance_ = std::clamp(tolerance, 0, 255);
}

void TextureCanvasWidget::SetFillContiguous(bool contiguous) {
    fill_contiguous_ = contiguous;
}

void TextureCanvasWidget::SetSeamlessPaint(bool seamless) {
    brush_settings_.seamless_wrap = seamless;
    update();
}

void TextureCanvasWidget::SetSelectionRect(const textures::PixelRect& rect) {
    if (!processed_rgba_.Valid() || rect.Empty()) {
        ClearSelection();
        return;
    }
    const textures::PixelRect bounds{
        0, 0, static_cast<int>(processed_rgba_.width), static_cast<int>(processed_rgba_.height)
    };
    const textures::PixelRect clamped = bounds.Intersect(rect);
    if (clamped.Empty()) {
        ClearSelection();
        return;
    }
    selection_rect_ = clamped;
    UpdateAntsTimerState();
    emit selectionChanged(true, clamped.x, clamped.y, clamped.width, clamped.height);
    update();
}

void TextureCanvasWidget::SelectAll() {
    if (!processed_rgba_.Valid()) {
        return;
    }
    if (floating_active_) {
        CommitFloatingLayer();
    }
    SetSelectionRect(textures::PixelRect{
        0, 0, static_cast<int>(processed_rgba_.width), static_cast<int>(processed_rgba_.height)
    });
}

void TextureCanvasWidget::ClearSelection() {
    const bool had = HasSelection();
    selection_rect_.reset();
    dragging_selection_ = false;
    UpdateAntsTimerState();
    if (had) {
        emit selectionChanged(false, 0, 0, 0, 0);
    }
    update();
}

void TextureCanvasWidget::BeginFloatingPaste(const textures::RgbaImage& fragment) {
    if (!processed_rgba_.Valid() || !fragment.Valid()) {
        return;
    }
    if (paint_session_.IsActive()) {
        FinishActivePaintStroke();
    }
    if (floating_active_) {
        CommitFloatingLayer();
    }

    floating_image_ = fragment;
    floating_qimg_ = ApplyChannelFilter(floating_image_);
    floating_opacity_ = 1.0f;
    floating_lifted_from_canvas_ = false;
    floating_pre_lift_image_ = {};

    if (HasSelection()) {
        floating_x_ = selection_rect_->x;
        floating_y_ = selection_rect_->y;
    } else {
        floating_x_ = (static_cast<int>(processed_rgba_.width) - static_cast<int>(fragment.width)) / 2;
        floating_y_ = (static_cast<int>(processed_rgba_.height) - static_cast<int>(fragment.height)) / 2;
    }

    floating_active_ = true;
    dragging_floating_ = false;
    UpdateAntsTimerState();
    UpdateCursorShape();
    emit floatingLayerChanged(true);
    update();
}

bool TextureCanvasWidget::CommitFloatingLayer() {
    if (!floating_active_ || !floating_image_.Valid() || !processed_rgba_.Valid()) {
        return false;
    }

    const textures::RgbaImage before =
        floating_lifted_from_canvas_ && floating_pre_lift_image_.Valid()
            ? floating_pre_lift_image_
            : processed_rgba_;

    textures::PixelRect dirty{};
    textures::TexturePaintEngine::CompositeOverlay(
        processed_rgba_,
        floating_image_,
        floating_x_,
        floating_y_,
        floating_opacity_,
        brush_settings_.seamless_wrap,
        std::nullopt,
        &dirty);

    const bool was_lifted = floating_lifted_from_canvas_;
    const textures::PixelRect full_dirty{
        0, 0, static_cast<int>(processed_rgba_.width), static_cast<int>(processed_rgba_.height)
    };
    const textures::PixelRect commit_dirty = was_lifted ? full_dirty : dirty;

    floating_active_ = false;
    dragging_floating_ = false;
    floating_lifted_from_canvas_ = false;
    floating_pre_lift_image_ = {};
    floating_image_ = {};
    floating_qimg_ = {};

    RebuildDisplayImages();
    UpdateAntsTimerState();
    UpdateCursorShape();
    emit floatingLayerChanged(false);

    if (!commit_dirty.Empty()) {
        EmitCommittedChange(
            before,
            processed_rgba_,
            commit_dirty,
            was_lifted ? QStringLiteral("Move Selection") : QStringLiteral("Paste Fragment"));
    }
    update();
    return true;
}

void TextureCanvasWidget::CancelFloatingLayer() {
    if (!floating_active_) {
        return;
    }
    if (floating_lifted_from_canvas_ && floating_pre_lift_image_.Valid()) {
        processed_rgba_ = floating_pre_lift_image_;
    }
    floating_active_ = false;
    dragging_floating_ = false;
    floating_lifted_from_canvas_ = false;
    floating_pre_lift_image_ = {};
    floating_image_ = {};
    floating_qimg_ = {};

    RebuildDisplayImages();
    UpdateAntsTimerState();
    UpdateCursorShape();
    emit floatingLayerChanged(false);
    update();
}

void TextureCanvasWidget::NudgeFloatingLayer(int dx, int dy) {
    if (!floating_active_) {
        return;
    }
    floating_x_ += dx;
    floating_y_ += dy;
    update();
}

void TextureCanvasWidget::FlipFloatingHorizontal() {
    if (!floating_active_ || !floating_image_.Valid()) return;
    floating_image_ = textures::TextureProcessor::FlipHorizontal(floating_image_);
    floating_qimg_ = ApplyChannelFilter(floating_image_);
    update();
}

void TextureCanvasWidget::FlipFloatingVertical() {
    if (!floating_active_ || !floating_image_.Valid()) return;
    floating_image_ = textures::TextureProcessor::FlipVertical(floating_image_);
    floating_qimg_ = ApplyChannelFilter(floating_image_);
    update();
}

void TextureCanvasWidget::RotateFloating90CW() {
    if (!floating_active_ || !floating_image_.Valid()) return;
    const int cx = floating_x_ + static_cast<int>(floating_image_.width) / 2;
    const int cy = floating_y_ + static_cast<int>(floating_image_.height) / 2;
    floating_image_ = textures::TextureProcessor::Rotate90CW(floating_image_);
    floating_x_ = cx - static_cast<int>(floating_image_.width) / 2;
    floating_y_ = cy - static_cast<int>(floating_image_.height) / 2;
    floating_qimg_ = ApplyChannelFilter(floating_image_);
    update();
}

void TextureCanvasWidget::SetFloatingOpacity(float opacity) {
    floating_opacity_ = std::clamp(opacity, 0.05f, 1.0f);
    if (floating_active_) {
        update();
    }
}

textures::RgbaImage TextureCanvasWidget::CopyActiveRegion() const {
    if (HasFloatingLayer()) {
        return floating_image_;
    }
    if (HasSelection() && processed_rgba_.Valid()) {
        return textures::TexturePaintEngine::ExtractRect(processed_rgba_, *selection_rect_, false);
    }
    return processed_rgba_;
}

std::optional<textures::RgbaImage> TextureCanvasWidget::CutActiveRegion() {
    if (!processed_rgba_.Valid()) {
        return std::nullopt;
    }

    if (HasFloatingLayer()) {
        textures::RgbaImage cut = floating_image_;
        if (floating_lifted_from_canvas_ && floating_pre_lift_image_.Valid()) {
            const textures::RgbaImage before = floating_pre_lift_image_;
            const textures::PixelRect full{
                0, 0, static_cast<int>(processed_rgba_.width), static_cast<int>(processed_rgba_.height)
            };
            floating_active_ = false;
            dragging_floating_ = false;
            floating_lifted_from_canvas_ = false;
            floating_pre_lift_image_ = {};
            floating_image_ = {};
            floating_qimg_ = {};
            RebuildDisplayImages();
            UpdateAntsTimerState();
            UpdateCursorShape();
            emit floatingLayerChanged(false);
            EmitCommittedChange(before, processed_rgba_, full, QStringLiteral("Cut Selection"));
            update();
        } else {
            CancelFloatingLayer();
        }
        return cut;
    }

    if (HasSelection()) {
        textures::RgbaImage cut =
            textures::TexturePaintEngine::ExtractRect(processed_rgba_, *selection_rect_, false);
        const textures::RgbaImage before = processed_rgba_;
        textures::PixelRect dirty{};
        if (textures::TexturePaintEngine::ClearRect(
                processed_rgba_, *selection_rect_, textures::RgbaColor{ 0, 0, 0, 0 }, &dirty)) {
            RebuildDisplayImages();
            EmitCommittedChange(before, processed_rgba_, dirty, QStringLiteral("Cut Selection"));
            update();
        }
        return cut;
    }

    return processed_rgba_;
}

bool TextureCanvasWidget::DeleteActiveRegion() {
    if (!processed_rgba_.Valid()) {
        return false;
    }
    if (HasFloatingLayer()) {
        if (floating_lifted_from_canvas_ && floating_pre_lift_image_.Valid()) {
            const textures::RgbaImage before = floating_pre_lift_image_;
            const textures::PixelRect full{
                0, 0, static_cast<int>(processed_rgba_.width), static_cast<int>(processed_rgba_.height)
            };
            floating_active_ = false;
            dragging_floating_ = false;
            floating_lifted_from_canvas_ = false;
            floating_pre_lift_image_ = {};
            floating_image_ = {};
            floating_qimg_ = {};
            RebuildDisplayImages();
            UpdateAntsTimerState();
            UpdateCursorShape();
            emit floatingLayerChanged(false);
            EmitCommittedChange(before, processed_rgba_, full, QStringLiteral("Delete Selection"));
            update();
            return true;
        }
        CancelFloatingLayer();
        return true;
    }
    if (HasSelection()) {
        const textures::RgbaImage before = processed_rgba_;
        textures::PixelRect dirty{};
        if (textures::TexturePaintEngine::ClearRect(
                processed_rgba_, *selection_rect_, textures::RgbaColor{ 0, 0, 0, 0 }, &dirty)) {
            RebuildDisplayImages();
            EmitCommittedChange(before, processed_rgba_, dirty, QStringLiteral("Clear Selection"));
            update();
            return true;
        }
    }
    return false;
}

void TextureCanvasWidget::UpdateAntsTimerState() {
    if (!ants_timer_) return;
    const bool need = HasSelection() || HasFloatingLayer();
    if (need && !ants_timer_->isActive()) {
        ants_timer_->start();
    } else if (!need && ants_timer_->isActive()) {
        ants_timer_->stop();
    }
}

void TextureCanvasWidget::UpdateCursorShape() {
    if (panning_ || space_held_ || tool_ == TextureCanvasTool::Pan) {
        setCursor(panning_ ? Qt::ClosedHandCursor : Qt::OpenHandCursor);
        return;
    }
    if (floating_active_ && hover_inside_tex_ && IsInsideFloatingLayer(hover_tex_x_, hover_tex_y_)) {
        setCursor(dragging_floating_ ? Qt::ClosedHandCursor : Qt::SizeAllCursor);
        return;
    }
    if (tool_ == TextureCanvasTool::Eyedropper || rmb_picking_ ||
        (alt_held_ && tool_ != TextureCanvasTool::CloneStamp)) {
        setCursor(Qt::CrossCursor);
        return;
    }
    if (IsPaintDrawingTool(tool_) || tool_ == TextureCanvasTool::SelectRect ||
        tool_ == TextureCanvasTool::FillBucket) {
        setCursor(Qt::CrossCursor);
        return;
    }
    unsetCursor();
}

QRectF TextureCanvasWidget::ImageDisplayRect() const noexcept {
    if (!processed_rgba_.Valid()) {
        return {};
    }
    const double dw = static_cast<double>(processed_rgba_.width) * zoom_;
    const double dh = static_cast<double>(processed_rgba_.height) * zoom_;
    const double cx = static_cast<double>(width()) * 0.5 + pan_offset_.x();
    const double cy = static_cast<double>(height()) * 0.5 + pan_offset_.y();
    return QRectF(cx - dw * 0.5, cy - dh * 0.5, dw, dh);
}

QPointF TextureCanvasWidget::WidgetToTexF(const QPointF& wpos) const noexcept {
    const QRectF r = ImageDisplayRect();
    if (r.isEmpty() || zoom_ <= 1e-6) {
        return QPointF(-1.0, -1.0);
    }
    return QPointF((wpos.x() - r.left()) / zoom_, (wpos.y() - r.top()) / zoom_);
}

bool TextureCanvasWidget::WidgetToTexPixel(
    const QPointF& wpos,
    int& out_x,
    int& out_y,
    bool allow_outside) const noexcept {
    if (!processed_rgba_.Valid()) {
        return false;
    }
    const QPointF tf = WidgetToTexF(wpos);
    int px = static_cast<int>(std::floor(tf.x()));
    int py = static_cast<int>(std::floor(tf.y()));
    const int w = static_cast<int>(processed_rgba_.width);
    const int h = static_cast<int>(processed_rgba_.height);
    const bool inside = (px >= 0 && py >= 0 && px < w && py < h);
    if (!inside && !allow_outside) {
        if (tiling_preview_) {
            const QRectF r = ImageDisplayRect();
            const QRectF tile3(r.left() - r.width(), r.top() - r.height(), r.width() * 3.0, r.height() * 3.0);
            if (tile3.contains(wpos)) {
                out_x = textures::TexturePaintEngine::WrapCoord(px, w);
                out_y = textures::TexturePaintEngine::WrapCoord(py, h);
                return true;
            }
        }
        return false;
    }
    out_x = px;
    out_y = py;
    return true;
}

QPointF TextureCanvasWidget::TexToWidgetF(double tx, double ty) const noexcept {
    const QRectF r = ImageDisplayRect();
    return QPointF(r.left() + tx * zoom_, r.top() + ty * zoom_);
}

double TextureCanvasWidget::SplitLineWidgetX() const noexcept {
    const QRectF r = ImageDisplayRect();
    return r.left() + r.width() * split_ratio_;
}

bool TextureCanvasWidget::IsOverSplitHandle(const QPointF& wpos) const noexcept {
    if (!split_compare_ || !original_rgba_.Valid() || !processed_rgba_.Valid()) {
        return false;
    }
    const QRectF r = ImageDisplayRect();
    return wpos.y() >= r.top() - 12.0 && wpos.y() <= r.bottom() + 12.0 &&
           std::abs(wpos.x() - SplitLineWidgetX()) <= 9.0;
}

bool TextureCanvasWidget::IsInsideFloatingLayer(int px, int py) const noexcept {
    if (!HasFloatingLayer() || !processed_rgba_.Valid()) {
        return false;
    }
    const int fw = static_cast<int>(floating_image_.width);
    const int fh = static_cast<int>(floating_image_.height);
    if (px >= floating_x_ && py >= floating_y_ && px < floating_x_ + fw && py < floating_y_ + fh) {
        return true;
    }
    if (brush_settings_.seamless_wrap) {
        const int dw = static_cast<int>(processed_rgba_.width);
        const int dh = static_cast<int>(processed_rgba_.height);
        const int rel_x = textures::TexturePaintEngine::WrapCoord(px - floating_x_, dw);
        const int rel_y = textures::TexturePaintEngine::WrapCoord(py - floating_y_, dh);
        return rel_x < fw && rel_y < fh;
    }
    return false;
}

void TextureCanvasWidget::EmitCursorInfoAt(const QPointF& wpos) {
    if (!processed_rgba_.Valid()) {
        hover_inside_tex_ = false;
        emit cursorInfoChanged(-1, -1, QColor(), 0.0f, 0.0f, false);
        return;
    }

    int px = 0;
    int py = 0;
    if (!WidgetToTexPixel(wpos, px, py, false)) {
        hover_inside_tex_ = false;
        emit cursorInfoChanged(-1, -1, QColor(), 0.0f, 0.0f, false);
        return;
    }

    hover_inside_tex_ = true;
    hover_tex_x_ = px;
    hover_tex_y_ = py;

    const auto c = textures::TexturePaintEngine::SamplePixel(processed_rgba_, px, py, false);
    const float u = (static_cast<float>(px) + 0.5f) / static_cast<float>(processed_rgba_.width);
    const float v = (static_cast<float>(py) + 0.5f) / static_cast<float>(processed_rgba_.height);
    emit cursorInfoChanged(px, py, RgbaToQColor(c), u, v, true);
}

void TextureCanvasWidget::PickColorAt(const QPointF& wpos) {
    int px = 0;
    int py = 0;
    if (!WidgetToTexPixel(wpos, px, py, false)) {
        return;
    }
    const auto c = textures::TexturePaintEngine::SamplePixel(processed_rgba_, px, py, false);
    brush_settings_.color = c;
    emit colorPicked(RgbaToQColor(c));
    update();
}

void TextureCanvasWidget::EmitCommittedChange(
    const textures::RgbaImage& before,
    const textures::RgbaImage& after,
    const textures::PixelRect& dirty_rect,
    const QString& label) {
    emit paintCommitted(before, after, dirty_rect, label);
    emit paintStrokeFinished(after, label);
}

void TextureCanvasWidget::BeginPaintAt(int px, int py, bool shift_line) {
    if (!processed_rgba_.Valid()) {
        return;
    }
    if (floating_active_) {
        CommitFloatingLayer();
    }

    brush_settings_.mode = ToolToPaintMode(tool_);
    brush_settings_.grunge_seed = static_cast<std::uint32_t>((px * 73856093) ^ (py * 19349663) ^ 0x51A7U);

    if (tool_ == TextureCanvasTool::CloneStamp && !has_clone_source_) {
        clone_src_x_ = px;
        clone_src_y_ = py;
        has_clone_source_ = true;
    }

    active_stroke_label_ = PaintToolActionLabel(tool_);

    const bool do_line = shift_line && has_last_paint_point_;
    const int sx = do_line ? last_paint_x_ : px;
    const int sy = do_line ? last_paint_y_ : py;

    if (!paint_session_.Begin(
            processed_rgba_,
            brush_settings_,
            sx,
            sy,
            selection_rect_,
            clone_src_x_,
            clone_src_y_)) {
        return;
    }

    if (do_line) {
        paint_session_.DrawLineTo(processed_rgba_, px, py);
        active_stroke_label_ += QStringLiteral(" Line");
    }

    last_paint_x_ = px;
    last_paint_y_ = py;
    has_last_paint_point_ = true;

    RebuildDisplayImages();
    update();
}

void TextureCanvasWidget::FinishActivePaintStroke() {
    if (!paint_session_.IsActive()) {
        return;
    }
    const textures::RgbaImage before = paint_session_.BaseImage();
    const textures::PixelRect dirty = paint_session_.Finish();
    if (!dirty.Empty()) {
        EmitCommittedChange(before, processed_rgba_, dirty, active_stroke_label_);
    }
}

void TextureCanvasWidget::LiftSelectionIntoFloating(bool keep_original_copy, int grab_x, int grab_y) {
    if (!HasSelection() || !processed_rgba_.Valid()) {
        return;
    }
    const textures::PixelRect sel = *selection_rect_;
    floating_image_ = textures::TexturePaintEngine::ExtractRect(processed_rgba_, sel, false);
    if (!floating_image_.Valid()) {
        return;
    }

    floating_x_ = sel.x;
    floating_y_ = sel.y;
    floating_opacity_ = 1.0f;
    floating_grab_dx_ = grab_x - floating_x_;
    floating_grab_dy_ = grab_y - floating_y_;
    floating_pre_lift_image_ = processed_rgba_;
    floating_lifted_from_canvas_ = !keep_original_copy;

    if (!keep_original_copy) {
        textures::TexturePaintEngine::ClearRect(
            processed_rgba_, sel, textures::RgbaColor{ 0, 0, 0, 0 });
    }

    floating_active_ = true;
    dragging_floating_ = true;
    ClearSelection();
    RebuildDisplayImages();
    UpdateAntsTimerState();
    UpdateCursorShape();
    emit floatingLayerChanged(true);
    update();
}

void TextureCanvasWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    update();
}

void TextureCanvasWidget::wheelEvent(QWheelEvent* event) {
    if (!processed_rgba_.Valid()) {
        return;
    }
    const QPointF cursor_pos = event->position();
    const QPointF before_tex = WidgetToTexF(cursor_pos);

    const double steps = static_cast<double>(event->angleDelta().y()) / 120.0;
    const double factor = std::pow(1.18, steps);
    zoom_ = std::clamp(zoom_ * factor, 0.1, 64.0);

    // Зум строго вокруг позиции курсора
    const double cx = static_cast<double>(width()) * 0.5;
    const double cy = static_cast<double>(height()) * 0.5;
    const double dw = static_cast<double>(processed_rgba_.width) * zoom_;
    const double dh = static_cast<double>(processed_rgba_.height) * zoom_;
    pan_offset_.setX(cursor_pos.x() - before_tex.x() * zoom_ - cx + dw * 0.5);
    pan_offset_.setY(cursor_pos.y() - before_tex.y() * zoom_ - cy + dh * 0.5);

    EmitCursorInfoAt(cursor_pos);
    update();
    event->accept();
}

void TextureCanvasWidget::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);
    last_mouse_pos_ = event->position();
    hover_widget_pos_ = event->position();
    hover_inside_widget_ = true;

    if (event->button() == Qt::RightButton) {
        if (processed_rgba_.Valid()) {
            rmb_picking_ = true;
            PickColorAt(event->position());
            UpdateCursorShape();
        }
        event->accept();
        return;
    }

    // Шторку Before / After можно перетаскивать ЛКМ даже при активном инструменте Pan
    if (event->button() == Qt::LeftButton && processed_rgba_.Valid() &&
        !space_held_ && IsOverSplitHandle(event->position())) {
        dragging_split_ = true;
        setCursor(Qt::SplitHCursor);
        event->accept();
        return;
    }

    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && (space_held_ || tool_ == TextureCanvasTool::Pan))) {
        panning_ = true;
        UpdateCursorShape();
        event->accept();
        return;
    }

    if (event->button() != Qt::LeftButton || !processed_rgba_.Valid()) {
        return;
    }

    int px = 0;
    int py = 0;
    const bool has_px = WidgetToTexPixel(event->position(), px, py, false);

    // Alt + ЛКМ: источник для CloneStamp либо быстрая пипетка для остальных кистей
    if (event->modifiers().testFlag(Qt::AltModifier)) {
        if (has_px) {
            if (tool_ == TextureCanvasTool::CloneStamp) {
                clone_src_x_ = px;
                clone_src_y_ = py;
                has_clone_source_ = true;
                update();
            } else {
                PickColorAt(event->position());
            }
        }
        event->accept();
        return;
    }

    if (tool_ == TextureCanvasTool::Eyedropper) {
        PickColorAt(event->position());
        event->accept();
        return;
    }

    // Работа с активным плавающим фрагментом (перетаскивание или фиксация при клике снаружи)
    if (HasFloatingLayer()) {
        int raw_x = 0;
        int raw_y = 0;
        WidgetToTexPixel(event->position(), raw_x, raw_y, true);
        if (IsInsideFloatingLayer(raw_x, raw_y)) {
            dragging_floating_ = true;
            floating_grab_dx_ = raw_x - floating_x_;
            floating_grab_dy_ = raw_y - floating_y_;
            UpdateCursorShape();
            event->accept();
            return;
        }
        CommitFloatingLayer();
        if (tool_ == TextureCanvasTool::SelectRect) {
            event->accept();
            return;
        }
    }

    if (tool_ == TextureCanvasTool::SelectRect) {
        int raw_x = 0;
        int raw_y = 0;
        WidgetToTexPixel(event->position(), raw_x, raw_y, true);
        if (HasSelection() && selection_rect_->Contains(raw_x, raw_y)) {
            const bool copy_lift = event->modifiers().testFlag(Qt::ControlModifier);
            LiftSelectionIntoFloating(copy_lift, raw_x, raw_y);
            event->accept();
            return;
        }
        const int w = static_cast<int>(processed_rgba_.width);
        const int h = static_cast<int>(processed_rgba_.height);
        sel_anchor_x_ = std::clamp(raw_x, 0, w - 1);
        sel_anchor_y_ = std::clamp(raw_y, 0, h - 1);
        dragging_selection_ = true;
        SetSelectionRect(textures::PixelRect{ sel_anchor_x_, sel_anchor_y_, 1, 1 });
        event->accept();
        return;
    }

    if (tool_ == TextureCanvasTool::FillBucket) {
        if (has_px) {
            const textures::RgbaImage before = processed_rgba_;
            textures::PixelRect dirty{};
            const bool contiguous = fill_contiguous_ && !event->modifiers().testFlag(Qt::ShiftModifier);
            if (textures::TexturePaintEngine::FloodFill(
                    processed_rgba_,
                    px,
                    py,
                    brush_settings_.color,
                    fill_tolerance_,
                    brush_settings_.seamless_wrap,
                    contiguous,
                    selection_rect_,
                    &dirty)) {
                RebuildDisplayImages();
                EmitCommittedChange(
                    before,
                    processed_rgba_,
                    dirty,
                    contiguous ? QStringLiteral("Fill Bucket") : QStringLiteral("Global Color Fill"));
                update();
            }
        }
        event->accept();
        return;
    }

    if (IsPaintDrawingTool(tool_)) {
        int draw_x = px;
        int draw_y = py;
        if (!has_px) {
            WidgetToTexPixel(event->position(), draw_x, draw_y, true);
        }
        BeginPaintAt(draw_x, draw_y, event->modifiers().testFlag(Qt::ShiftModifier));
        event->accept();
    }
}

void TextureCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    const QPointF cur = event->position();
    const QPointF delta = cur - last_mouse_pos_;
    last_mouse_pos_ = cur;
    hover_widget_pos_ = cur;
    hover_inside_widget_ = true;

    EmitCursorInfoAt(cur);

    if (rmb_picking_) {
        PickColorAt(cur);
        event->accept();
        return;
    }

    if (panning_) {
        pan_offset_ += delta;
        update();
        event->accept();
        return;
    }

    if (dragging_split_) {
        const QRectF r = ImageDisplayRect();
        if (r.width() > 1.0) {
            split_ratio_ = std::clamp((cur.x() - r.left()) / r.width(), 0.04, 0.96);
            update();
        }
        event->accept();
        return;
    }

    if (dragging_floating_ && HasFloatingLayer()) {
        int raw_x = 0;
        int raw_y = 0;
        WidgetToTexPixel(cur, raw_x, raw_y, true);
        floating_x_ = raw_x - floating_grab_dx_;
        floating_y_ = raw_y - floating_grab_dy_;
        update();
        event->accept();
        return;
    }

    if (dragging_selection_ && processed_rgba_.Valid()) {
        int raw_x = 0;
        int raw_y = 0;
        WidgetToTexPixel(cur, raw_x, raw_y, true);
        const int w = static_cast<int>(processed_rgba_.width);
        const int h = static_cast<int>(processed_rgba_.height);
        int cx = std::clamp(raw_x, 0, w - 1);
        int cy = std::clamp(raw_y, 0, h - 1);

        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            const int dx = cx - sel_anchor_x_;
            const int dy = cy - sel_anchor_y_;
            const int side = std::max(std::abs(dx), std::abs(dy));
            cx = std::clamp(sel_anchor_x_ + (dx >= 0 ? side : -side), 0, w - 1);
            cy = std::clamp(sel_anchor_y_ + (dy >= 0 ? side : -side), 0, h - 1);
        }

        const int x0 = std::min(sel_anchor_x_, cx);
        const int y0 = std::min(sel_anchor_y_, cy);
        const int x1 = std::max(sel_anchor_x_, cx);
        const int y1 = std::max(sel_anchor_y_, cy);
        SetSelectionRect(textures::PixelRect{ x0, y0, x1 - x0 + 1, y1 - y0 + 1 });
        event->accept();
        return;
    }

    if (paint_session_.IsActive()) {
        int raw_x = 0;
        int raw_y = 0;
        WidgetToTexPixel(cur, raw_x, raw_y, true);
        const textures::PixelRect step_dirty = paint_session_.MoveTo(processed_rgba_, raw_x, raw_y);
        last_paint_x_ = raw_x;
        last_paint_y_ = raw_y;
        if (!step_dirty.Empty()) {
            RebuildDisplayImages();
        }
        update();
        event->accept();
        return;
    }

    if (!space_held_ && IsOverSplitHandle(cur)) {
        setCursor(Qt::SplitHCursor);
    } else {
        UpdateCursorShape();
    }

    if (IsPaintDrawingTool(tool_) || tool_ == TextureCanvasTool::Eyedropper || alt_held_) {
        update();
    }
}

void TextureCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::RightButton && rmb_picking_) {
        rmb_picking_ = false;
        UpdateCursorShape();
        update();
        event->accept();
        return;
    }

    if (panning_ && (event->button() == Qt::MiddleButton || event->button() == Qt::LeftButton)) {
        panning_ = false;
        UpdateCursorShape();
        event->accept();
        return;
    }

    if (dragging_split_ && event->button() == Qt::LeftButton) {
        dragging_split_ = false;
        UpdateCursorShape();
        event->accept();
        return;
    }

    if (dragging_floating_ && event->button() == Qt::LeftButton) {
        dragging_floating_ = false;
        UpdateCursorShape();
        event->accept();
        return;
    }

    if (dragging_selection_ && event->button() == Qt::LeftButton) {
        dragging_selection_ = false;
        event->accept();
        return;
    }

    if (paint_session_.IsActive() && event->button() == Qt::LeftButton) {
        FinishActivePaintStroke();
        event->accept();
        return;
    }
}

void TextureCanvasWidget::leaveEvent(QEvent* event) {
    hover_inside_widget_ = false;
    hover_inside_tex_ = false;
    emit cursorInfoChanged(-1, -1, QColor(), 0.0f, 0.0f, false);
    update();
    QWidget::leaveEvent(event);
}

void TextureCanvasWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        space_held_ = true;
        UpdateCursorShape();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Shift) {
        shift_held_ = true;
        update();
    } else if (event->key() == Qt::Key_Alt) {
        alt_held_ = true;
        UpdateCursorShape();
        update();
    }

    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (HasFloatingLayer()) {
            CommitFloatingLayer();
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Escape) {
        if (paint_session_.IsActive()) {
            paint_session_.Cancel(processed_rgba_);
            RebuildDisplayImages();
            update();
            event->accept();
            return;
        }
        if (HasFloatingLayer()) {
            CancelFloatingLayer();
            event->accept();
            return;
        }
        if (HasSelection()) {
            ClearSelection();
            event->accept();
            return;
        }
    }

    if (HasFloatingLayer()) {
        const int step = event->modifiers().testFlag(Qt::ShiftModifier) ? 8 : 1;
        if (event->key() == Qt::Key_Left)  { NudgeFloatingLayer(-step, 0); event->accept(); return; }
        if (event->key() == Qt::Key_Right) { NudgeFloatingLayer(step, 0);  event->accept(); return; }
        if (event->key() == Qt::Key_Up)    { NudgeFloatingLayer(0, -step); event->accept(); return; }
        if (event->key() == Qt::Key_Down)  { NudgeFloatingLayer(0, step);  event->accept(); return; }
    }

    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        if (HasFloatingLayer() || HasSelection()) {
            DeleteActiveRegion();
            event->accept();
            return;
        }
    }

    if (event->matches(QKeySequence::SelectAll)) {
        SelectAll();
        event->accept();
        return;
    }

    if (event->modifiers().testFlag(Qt::ControlModifier) && event->key() == Qt::Key_D) {
        if (HasFloatingLayer()) {
            CommitFloatingLayer();
        }
        ClearSelection();
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_F && event->modifiers() == Qt::NoModifier) {
        FitToView();
        event->accept();
        return;
    }

    QWidget::keyPressEvent(event);
}

void TextureCanvasWidget::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        space_held_ = false;
        UpdateCursorShape();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Shift) {
        shift_held_ = false;
        update();
    } else if (event->key() == Qt::Key_Alt) {
        alt_held_ = false;
        UpdateCursorShape();
        update();
    }
    QWidget::keyReleaseEvent(event);
}

void TextureCanvasWidget::dragEnterEvent(QDragEnterEvent* event) {
    const QMimeData* md = event->mimeData();
    if (md && (md->hasUrls() || md->hasImage())) {
        event->acceptProposedAction();
    }
}

void TextureCanvasWidget::dropEvent(QDropEvent* event) {
    const QMimeData* md = event->mimeData();
    if (!md) return;

    const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);
    if (md->hasUrls()) {
        for (const QUrl& url : md->urls()) {
            if (url.isLocalFile()) {
                emit fileDropped(url.toLocalFile(), shift);
                event->acceptProposedAction();
                return;
            }
        }
    }
    if (md->hasImage()) {
        const QImage img = qvariant_cast<QImage>(md->imageData());
        if (!img.isNull()) {
            emit imageDropped(img, QStringLiteral("Dropped Image"));
            event->acceptProposedAction();
        }
    }
}

void TextureCanvasWidget::DrawCheckerboard(QPainter& p, const QRectF& rect) const {
    if (rect.isEmpty()) {
        return;
    }
    const int tile = 10;
    p.save();
    p.setClipRect(rect, p.hasClipping() ? Qt::IntersectClip : Qt::ReplaceClip);
    const int x0 = static_cast<int>(std::floor(rect.left()));
    const int y0 = static_cast<int>(std::floor(rect.top()));
    const int x1 = static_cast<int>(std::ceil(rect.right()));
    const int y1 = static_cast<int>(std::ceil(rect.bottom()));

    p.fillRect(rect, QColor(42, 46, 54));
    const QColor light(62, 68, 78);
    for (int y = y0; y < y1; y += tile) {
        const int row = (y - y0) / tile;
        for (int x = x0; x < x1; x += tile) {
            const int col = (x - x0) / tile;
            if (((row + col) & 1) == 0) {
                p.fillRect(QRect(x, y, tile, tile), light);
            }
        }
    }
    p.restore();
}

void TextureCanvasWidget::DrawPixelGrid(QPainter& p, const QRectF& img_rect) const {
    if (!processed_rgba_.Valid() || zoom_ < 12.0) {
        return;
    }
    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    const int alpha = std::clamp(static_cast<int>((zoom_ - 10.0) * 5.0), 18, 56);
    p.setPen(QPen(QColor(255, 255, 255, alpha), 1.0));

    const int w = static_cast<int>(processed_rgba_.width);
    const int h = static_cast<int>(processed_rgba_.height);
    for (int x = 1; x < w; ++x) {
        const double wx = img_rect.left() + static_cast<double>(x) * zoom_;
        if (wx >= 0.0 && wx <= static_cast<double>(width())) {
            p.drawLine(QPointF(wx, img_rect.top()), QPointF(wx, img_rect.bottom()));
        }
    }
    for (int y = 1; y < h; ++y) {
        const double wy = img_rect.top() + static_cast<double>(y) * zoom_;
        if (wy >= 0.0 && wy <= static_cast<double>(height())) {
            p.drawLine(QPointF(img_rect.left(), wy), QPointF(img_rect.right(), wy));
        }
    }
    p.restore();
}

void TextureCanvasWidget::DrawUvOverlay(QPainter& p, const QRectF& img_rect) const {
    if (uv_overlay_.Empty() || (!show_uv_mesh_ && !show_uv_verts_)) {
        return;
    }

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor line_col = uv_color_;
    line_col.setAlphaF(uv_opacity_);
    QColor vert_col(255, 224, 96);
    vert_col.setAlphaF(std::min(1.0f, uv_opacity_ + 0.15f));

    const int filter = uv_overlay_.active_submesh_filter;
    for (int s = 0; s < static_cast<int>(uv_overlay_.submeshes.size()); ++s) {
        if (filter >= 0 && s != filter) {
            continue;
        }
        const auto& sub = uv_overlay_.submeshes[static_cast<std::size_t>(s)];
        if (sub.uvs.empty()) continue;

        auto map_uv = [&](float u, float v) -> QPointF {
            return QPointF(
                img_rect.left() + static_cast<double>(u) * img_rect.width(),
                img_rect.top() + static_cast<double>(v) * img_rect.height());
        };

        if (show_uv_mesh_ && sub.indices.size() >= 3U) {
            p.setPen(QPen(line_col, 1.0));
            for (std::size_t i = 0; i + 2U < sub.indices.size(); i += 3U) {
                const std::uint32_t i0 = sub.indices[i + 0U];
                const std::uint32_t i1 = sub.indices[i + 1U];
                const std::uint32_t i2 = sub.indices[i + 2U];
                if (i0 >= sub.uvs.size() || i1 >= sub.uvs.size() || i2 >= sub.uvs.size()) continue;
                const QPointF p0 = map_uv(sub.uvs[i0].first, sub.uvs[i0].second);
                const QPointF p1 = map_uv(sub.uvs[i1].first, sub.uvs[i1].second);
                const QPointF p2 = map_uv(sub.uvs[i2].first, sub.uvs[i2].second);
                p.drawLine(p0, p1);
                p.drawLine(p1, p2);
                p.drawLine(p2, p0);
            }
        }

        if (show_uv_verts_) {
            p.setPen(Qt::NoPen);
            p.setBrush(vert_col);
            const double vr = (sub.uvs.size() > 1500U) ? 1.5 : 2.3;
            for (const auto& [u, v] : sub.uvs) {
                const QPointF pt = map_uv(u, v);
                p.drawEllipse(pt, vr, vr);
            }
        }
    }
    p.restore();
}

void TextureCanvasWidget::DrawFloatingLayer(QPainter& p, const QRectF& img_rect) const {
    if (!HasFloatingLayer() || floating_qimg_.isNull() || !processed_rgba_.Valid()) {
        return;
    }

    p.save();
    p.setClipRect(img_rect, p.hasClipping() ? Qt::IntersectClip : Qt::ReplaceClip);
    p.setOpacity(floating_opacity_);
    p.setRenderHint(QPainter::SmoothPixmapTransform, !nearest_display_);

    const double dw = static_cast<double>(processed_rgba_.width);
    const double dh = static_cast<double>(processed_rgba_.height);
    const double fw = static_cast<double>(floating_image_.width);
    const double fh = static_cast<double>(floating_image_.height);

    const int ox_min = brush_settings_.seamless_wrap ? -1 : 0;
    const int ox_max = brush_settings_.seamless_wrap ? 1 : 0;
    const int oy_min = brush_settings_.seamless_wrap ? -1 : 0;
    const int oy_max = brush_settings_.seamless_wrap ? 1 : 0;

    for (int oy = oy_min; oy <= oy_max; ++oy) {
        for (int ox = ox_min; ox <= ox_max; ++ox) {
            const double tx = static_cast<double>(floating_x_) + static_cast<double>(ox) * dw;
            const double ty = static_cast<double>(floating_y_) + static_cast<double>(oy) * dh;
            const QRectF dst(
                img_rect.left() + tx * zoom_,
                img_rect.top() + ty * zoom_,
                fw * zoom_,
                fh * zoom_);
            if (dst.intersects(img_rect)) {
                p.drawImage(dst, floating_qimg_);
            }
        }
    }
    p.restore();

    const QRectF main_rect(
        img_rect.left() + static_cast<double>(floating_x_) * zoom_,
        img_rect.top() + static_cast<double>(floating_y_) * zoom_,
        fw * zoom_,
        fh * zoom_);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(QColor(15, 23, 42), 2.0));
    p.drawRect(main_rect);
    QPen dash(QColor(56, 224, 210), 1.5, Qt::CustomDashLine);
    dash.setDashPattern({ 4.0, 4.0 });
    dash.setDashOffset(static_cast<qreal>(ants_phase_));
    p.setPen(dash);
    p.drawRect(main_rect);
    p.restore();
}

void TextureCanvasWidget::DrawSelectionAnts(QPainter& p, const QRectF& img_rect) const {
    if (!HasSelection()) {
        return;
    }
    const auto& s = *selection_rect_;
    const QRectF sr(
        img_rect.left() + static_cast<double>(s.x) * zoom_,
        img_rect.top() + static_cast<double>(s.y) * zoom_,
        static_cast<double>(s.width) * zoom_,
        static_cast<double>(s.height) * zoom_);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(QColor(15, 23, 42), 1.0));
    p.drawRect(sr);

    QPen ants(QColor(255, 255, 255), 1.0, Qt::CustomDashLine);
    ants.setDashPattern({ 4.0, 4.0 });
    ants.setDashOffset(static_cast<qreal>(ants_phase_));
    p.setPen(ants);
    p.drawRect(sr);
    p.restore();
}

void TextureCanvasWidget::DrawBrushCursor(QPainter& p) const {
    if (!hover_inside_widget_ || !processed_rgba_.Valid() || panning_ || space_held_ || rmb_picking_) {
        return;
    }

    // Линия-предпросмотр для Shift + ЛКМ
    if (shift_held_ && has_last_paint_point_ && IsPaintDrawingTool(tool_) && hover_inside_tex_) {
        const QPointF p0 = TexToWidgetF(static_cast<double>(last_paint_x_) + 0.5,
                                        static_cast<double>(last_paint_y_) + 0.5);
        const QPointF p1 = TexToWidgetF(static_cast<double>(hover_tex_x_) + 0.5,
                                        static_cast<double>(hover_tex_y_) + 0.5);
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(15, 23, 42, 200), 2.5));
        p.drawLine(p0, p1);
        p.setPen(QPen(QColor(251, 191, 36, 235), 1.2, Qt::DashLine));
        p.drawLine(p0, p1);
        p.restore();
    }

    // Маркер источника Clone Stamp
    if (tool_ == TextureCanvasTool::CloneStamp && has_clone_source_) {
        const QPointF sp = TexToWidgetF(static_cast<double>(clone_src_x_) + 0.5,
                                        static_cast<double>(clone_src_y_) + 0.5);
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(15, 23, 42), 3.0));
        p.drawEllipse(sp, 6.0, 6.0);
        p.drawLine(sp - QPointF(9.0, 0.0), sp + QPointF(9.0, 0.0));
        p.drawLine(sp - QPointF(0.0, 9.0), sp + QPointF(0.0, 9.0));
        p.setPen(QPen(QColor(56, 224, 210), 1.4));
        p.drawEllipse(sp, 6.0, 6.0);
        p.drawLine(sp - QPointF(9.0, 0.0), sp + QPointF(9.0, 0.0));
        p.drawLine(sp - QPointF(0.0, 9.0), sp + QPointF(0.0, 9.0));
        p.restore();
    }

    if (!IsPaintDrawingTool(tool_) || alt_held_) {
        return;
    }

    int px = 0;
    int py = 0;
    WidgetToTexPixel(hover_widget_pos_, px, py, true);

    const int sz = std::max(1, brush_settings_.size);
    const bool even = (sz % 2 == 0);
    const double cx_tex = even ? static_cast<double>(px) : (static_cast<double>(px) + 0.5);
    const double cy_tex = even ? static_cast<double>(py) : (static_cast<double>(py) + 0.5);
    const QPointF center = TexToWidgetF(cx_tex, cy_tex);
    const double diam = static_cast<double>(sz) * zoom_;
    const QRectF box(center.x() - diam * 0.5, center.y() - diam * 0.5, diam, diam);

    p.save();
    const bool draw_square = (sz == 1) || (brush_settings_.shape == textures::BrushShape::Square);
    p.setRenderHint(QPainter::Antialiasing, !draw_square);
    if (draw_square) {
        p.setPen(QPen(QColor(0, 0, 0, 210), 2.2));
        p.drawRect(box);
        p.setPen(QPen(QColor(255, 255, 255, 235), 1.0));
        p.drawRect(box);
    } else {
        p.setPen(QPen(QColor(0, 0, 0, 210), 2.2));
        p.drawEllipse(box);
        p.setPen(QPen(QColor(255, 255, 255, 235), 1.0));
        p.drawEllipse(box);
    }
    p.restore();
}

void TextureCanvasWidget::DrawEyedropperLoupe(QPainter& p) const {
    const bool active_pick =
        rmb_picking_ ||
        tool_ == TextureCanvasTool::Eyedropper ||
        (alt_held_ && tool_ != TextureCanvasTool::CloneStamp && IsPaintDrawingTool(tool_));

    if (!active_pick || !hover_inside_tex_ || !processed_rgba_.Valid()) {
        return;
    }

    constexpr int kRadius = 3;
    constexpr int kCells = kRadius * 2 + 1;
    constexpr int kCellPx = 12;
    constexpr int kGridPx = kCells * kCellPx;
    constexpr int kFooterH = 24;
    constexpr int kBoxW = std::max(kGridPx + 10, 112);
    constexpr int kBoxH = kGridPx + kFooterH + 8;

    int bx = static_cast<int>(hover_widget_pos_.x()) + 18;
    int by = static_cast<int>(hover_widget_pos_.y()) - kBoxH - 14;
    if (bx + kBoxW > width() - 6) bx = static_cast<int>(hover_widget_pos_.x()) - kBoxW - 18;
    if (by < 6) by = static_cast<int>(hover_widget_pos_.y()) + 20;

    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.fillRect(QRect(bx, by, kBoxW, kBoxH), QColor(15, 23, 42, 238));
    p.setPen(QPen(QColor(148, 163, 184), 1.0));
    p.drawRect(QRect(bx, by, kBoxW - 1, kBoxH - 1));

    const int gx0 = bx + (kBoxW - kGridPx) / 2;
    const int gy0 = by + 4;
    for (int dy = -kRadius; dy <= kRadius; ++dy) {
        for (int dx = -kRadius; dx <= kRadius; ++dx) {
            const auto c = textures::TexturePaintEngine::SamplePixel(
                processed_rgba_, hover_tex_x_ + dx, hover_tex_y_ + dy, brush_settings_.seamless_wrap);
            const QRect cell(gx0 + (dx + kRadius) * kCellPx, gy0 + (dy + kRadius) * kCellPx, kCellPx, kCellPx);
            p.fillRect(cell, QColor(45, 50, 58));
            p.fillRect(cell, RgbaToQColor(c));
        }
    }

    const QRect center_cell(gx0 + kRadius * kCellPx, gy0 + kRadius * kCellPx, kCellPx, kCellPx);
    p.setPen(QPen(QColor(0, 0, 0), 2.0));
    p.drawRect(center_cell);
    p.setPen(QPen(QColor(255, 255, 255), 1.0));
    p.drawRect(center_cell);

    const auto center_rgba =
        textures::TexturePaintEngine::SamplePixel(processed_rgba_, hover_tex_x_, hover_tex_y_, false);
    const QColor qcol = RgbaToQColor(center_rgba);
    const QRect swatch(bx + 6, gy0 + kGridPx + 5, 16, 14);
    p.fillRect(swatch, qcol);
    p.setPen(QColor(226, 232, 240));
    p.drawRect(swatch);

    QFont f = font();
    f.setPointSize(8);
    f.setBold(true);
    p.setFont(f);
    p.drawText(
        QRect(bx + 26, gy0 + kGridPx + 3, kBoxW - 30, 18),
        Qt::AlignVCenter | Qt::AlignLeft,
        qcol.name().toUpper());
    p.restore();
}

void TextureCanvasWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(18, 22, 30));

    if (!processed_rgba_.Valid() || processed_qimg_.isNull()) {
        p.setPen(QColor(130, 144, 164));
        p.drawText(
            rect(),
            Qt::AlignCenter,
            "Select a texture on the left, open from Model Studio / Map Viewer,\n"
            "paste from clipboard (Ctrl+V), or drag & drop an image file here");
        return;
    }

    const QRectF img_rect = ImageDisplayRect();
    p.setRenderHint(QPainter::SmoothPixmapTransform, !nearest_display_);

    if (tiling_preview_) {
        const QRectF full_3x3(
            img_rect.left() - img_rect.width(),
            img_rect.top() - img_rect.height(),
            img_rect.width() * 3.0,
            img_rect.height() * 3.0);
        DrawCheckerboard(p, full_3x3);
        for (int ty = -1; ty <= 1; ++ty) {
            for (int tx = -1; tx <= 1; ++tx) {
                const QRectF r(
                    img_rect.left() + static_cast<double>(tx) * img_rect.width(),
                    img_rect.top() + static_cast<double>(ty) * img_rect.height(),
                    img_rect.width(),
                    img_rect.height());
                p.drawImage(r, processed_qimg_);
            }
        }
        p.setPen(QPen(QColor(56, 189, 248, 175), 1.0, Qt::DashLine));
        p.drawRect(img_rect);
    } else {
        DrawCheckerboard(p, img_rect);
        p.drawImage(img_rect, processed_qimg_);
    }

    // Режим сравнения До / После (шторка)
    if (split_compare_ && !original_qimg_.isNull()) {
        const double sx = SplitLineWidgetX();
        const QRectF left_clip(
            img_rect.left(),
            img_rect.top(),
            std::max(0.0, sx - img_rect.left()),
            img_rect.height());
        p.save();
        p.setClipRect(left_clip);
        DrawCheckerboard(p, left_clip);
        p.drawImage(img_rect, original_qimg_);
        p.restore();

        p.save();
        p.setPen(QPen(QColor(251, 191, 36), 2.0));
        p.drawLine(QPointF(sx, img_rect.top()), QPointF(sx, img_rect.bottom()));
        p.setBrush(QColor(251, 191, 36));
        p.drawEllipse(QPointF(sx, img_rect.center().y()), 5.0, 5.0);

        p.setPen(QColor(248, 250, 252));
        p.fillRect(QRectF(img_rect.left() + 6, img_rect.top() + 6, 56, 18), QColor(15, 23, 42, 190));
        p.drawText(QRectF(img_rect.left() + 6, img_rect.top() + 6, 56, 18), Qt::AlignCenter, "Before");
        p.fillRect(QRectF(img_rect.right() - 62, img_rect.top() + 6, 56, 18), QColor(15, 23, 42, 190));
        p.drawText(QRectF(img_rect.right() - 62, img_rect.top() + 6, 56, 18), Qt::AlignCenter, "After");
        p.restore();
    }

    // Контур базового холста
    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(QColor(74, 85, 104), 1.0));
    p.drawRect(img_rect);
    p.restore();

    DrawFloatingLayer(p, img_rect);
    DrawPixelGrid(p, img_rect);
    DrawUvOverlay(p, img_rect);
    DrawSelectionAnts(p, img_rect);
    DrawBrushCursor(p);
    DrawEyedropperLoupe(p);

    if (HasFloatingLayer()) {
        p.save();
        const QString msg = QStringLiteral("Floating paste: Drag / Arrows (Shift=8px) | Enter: Commit | Esc: Cancel");
        const int bw = std::min(width() - 20, p.fontMetrics().horizontalAdvance(msg) + 18);
        const QRect banner(10, height() - 28, std::max(120, bw), 22);
        p.fillRect(banner, QColor(15, 23, 42, 220));
        p.setPen(QColor(56, 224, 210));
        p.drawText(banner.adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, msg);
        p.restore();
    }
}

} // namespace dequake::app

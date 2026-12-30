#include "textures/TextureUndoHistory.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace dequake::textures {

namespace {

PixelRect ComputeTightDiffRect(
    const RgbaImage& a,
    const RgbaImage& b,
    const PixelRect& search_rect) noexcept {
    if (!a.Valid() || !b.Valid() || a.width != b.width || a.height != b.height) {
        return {};
    }

    const PixelRect bounds{ 0, 0, static_cast<int>(a.width), static_cast<int>(a.height) };
    const PixelRect clamped = bounds.Intersect(search_rect);
    if (clamped.Empty()) {
        return {};
    }

    int min_x = clamped.Right();
    int min_y = clamped.Bottom();
    int max_x = clamped.x - 1;
    int max_y = clamped.y - 1;

    const std::size_t stride = static_cast<std::size_t>(a.width) * 4U;
    for (int y = clamped.y; y < clamped.Bottom(); ++y) {
        const std::uint8_t* row_a = a.pixels.data() + static_cast<std::size_t>(y) * stride;
        const std::uint8_t* row_b = b.pixels.data() + static_cast<std::size_t>(y) * stride;
        const std::size_t start_off = static_cast<std::size_t>(clamped.x) * 4U;
        const std::size_t span_bytes = static_cast<std::size_t>(clamped.width) * 4U;

        if (std::memcmp(row_a + start_off, row_b + start_off, span_bytes) == 0) {
            continue;
        }

        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;

        for (int x = clamped.x; x < clamped.Right(); ++x) {
            const std::size_t off = static_cast<std::size_t>(x) * 4U;
            if (std::memcmp(row_a + off, row_b + off, 4U) != 0) {
                if (x < min_x) min_x = x;
                break;
            }
        }
        for (int x = clamped.Right() - 1; x >= clamped.x; --x) {
            const std::size_t off = static_cast<std::size_t>(x) * 4U;
            if (std::memcmp(row_a + off, row_b + off, 4U) != 0) {
                if (x > max_x) max_x = x;
                break;
            }
        }
    }

    if (max_x < min_x || max_y < min_y) {
        return {};
    }
    return PixelRect{ min_x, min_y, max_x - min_x + 1, max_y - min_y + 1 };
}

std::vector<std::uint8_t> PackRectPixels(const RgbaImage& img, const PixelRect& rect) {
    std::vector<std::uint8_t> out;
    if (!img.Valid() || rect.Empty()) {
        return out;
    }
    const std::size_t row_bytes = static_cast<std::size_t>(rect.width) * 4U;
    const std::size_t img_stride = static_cast<std::size_t>(img.width) * 4U;
    out.resize(row_bytes * static_cast<std::size_t>(rect.height));

    for (int ly = 0; ly < rect.height; ++ly) {
        const std::size_t src_off =
            static_cast<std::size_t>(rect.y + ly) * img_stride + static_cast<std::size_t>(rect.x) * 4U;
        std::memcpy(
            out.data() + static_cast<std::size_t>(ly) * row_bytes,
            img.pixels.data() + src_off,
            row_bytes);
    }
    return out;
}

bool ApplyPackedRectPixels(
    RgbaImage& img,
    const PixelRect& rect,
    const std::vector<std::uint8_t>& packed) noexcept {
    if (rect.Empty()) {
        return true;
    }
    if (!img.Valid() || rect.x < 0 || rect.y < 0 ||
        rect.Right() > static_cast<int>(img.width) ||
        rect.Bottom() > static_cast<int>(img.height)) {
        return false;
    }

    const std::size_t row_bytes = static_cast<std::size_t>(rect.width) * 4U;
    const std::size_t expected_bytes = row_bytes * static_cast<std::size_t>(rect.height);
    if (packed.size() != expected_bytes) {
        return false;
    }

    const std::size_t img_stride = static_cast<std::size_t>(img.width) * 4U;
    for (int ly = 0; ly < rect.height; ++ly) {
        const std::size_t dst_off =
            static_cast<std::size_t>(rect.y + ly) * img_stride + static_cast<std::size_t>(rect.x) * 4U;
        std::memcpy(
            img.pixels.data() + dst_off,
            packed.data() + static_cast<std::size_t>(ly) * row_bytes,
            row_bytes);
    }
    return true;
}

} // namespace

TextureUndoHistory::TextureUndoHistory(std::size_t max_steps, std::size_t max_memory_bytes)
    : max_steps_(std::max<std::size_t>(1U, max_steps)),
      max_memory_bytes_(std::max<std::size_t>(1024U * 1024U, max_memory_bytes)) {
}

void TextureUndoHistory::SetLimits(std::size_t max_steps, std::size_t max_memory_bytes) {
    max_steps_ = std::max<std::size_t>(1U, max_steps);
    max_memory_bytes_ = std::max<std::size_t>(1024U * 1024U, max_memory_bytes);
    EnforceLimits();
}

void TextureUndoHistory::Clear() noexcept {
    undo_stack_.clear();
    redo_stack_.clear();
    total_memory_bytes_ = 0;
}

std::string_view TextureUndoHistory::NextUndoLabel() const noexcept {
    return undo_stack_.empty() ? std::string_view{} : std::string_view(undo_stack_.back().label);
}

std::string_view TextureUndoHistory::NextRedoLabel() const noexcept {
    return redo_stack_.empty() ? std::string_view{} : std::string_view(redo_stack_.back().label);
}

void TextureUndoHistory::ClearRedoStack() noexcept {
    for (const auto& e : redo_stack_) {
        total_memory_bytes_ = (total_memory_bytes_ >= e.memory_bytes)
            ? (total_memory_bytes_ - e.memory_bytes)
            : 0U;
    }
    redo_stack_.clear();
}

void TextureUndoHistory::EnforceLimits() noexcept {
    while (undo_stack_.size() > max_steps_ ||
           (undo_stack_.size() > 1U && total_memory_bytes_ > max_memory_bytes_)) {
        const std::size_t bytes = undo_stack_.front().memory_bytes;
        total_memory_bytes_ = (total_memory_bytes_ >= bytes) ? (total_memory_bytes_ - bytes) : 0U;
        undo_stack_.pop_front();
    }
}

void TextureUndoHistory::CommitEntry(Entry entry) {
    ClearRedoStack();
    total_memory_bytes_ += entry.memory_bytes;
    undo_stack_.push_back(std::move(entry));
    EnforceLimits();
}

bool TextureUndoHistory::PushPatch(
    std::string label,
    const RgbaImage& before_image,
    const RgbaImage& after_image,
    const PixelRect& dirty_rect,
    const TextureFilterParams& before_filters,
    const TextureFilterParams& after_filters,
    bool force_record_if_pixels_equal) {
    if (!before_image.Valid() || !after_image.Valid()) {
        return false;
    }

    if (before_image.width != after_image.width || before_image.height != after_image.height) {
        return PushFull(std::move(label), before_image, after_image, before_filters, after_filters);
    }

    const PixelRect tight = ComputeTightDiffRect(before_image, after_image, dirty_rect);
    if (tight.Empty() && !force_record_if_pixels_equal) {
        return false;
    }

    Entry entry;
    entry.kind = EntryKind::RectPatch;
    entry.label = std::move(label);
    entry.rect = tight;
    if (!tight.Empty()) {
        entry.before_pixels = PackRectPixels(before_image, tight);
        entry.after_pixels = PackRectPixels(after_image, tight);
    }
    entry.before_filters = before_filters;
    entry.after_filters = after_filters;
    entry.memory_bytes = entry.before_pixels.size() + entry.after_pixels.size();

    CommitEntry(std::move(entry));
    return true;
}

bool TextureUndoHistory::PushFull(
    std::string label,
    const RgbaImage& before_image,
    const RgbaImage& after_image,
    const TextureFilterParams& before_filters,
    const TextureFilterParams& after_filters) {
    if (!before_image.Valid() || !after_image.Valid()) {
        return false;
    }

    // Если размеры не изменились, сохраняем компактный дифф вместо двух полных копий
    if (before_image.width == after_image.width && before_image.height == after_image.height) {
        const PixelRect full{
            0, 0,
            static_cast<int>(before_image.width),
            static_cast<int>(before_image.height)
        };
        return PushPatch(
            std::move(label),
            before_image,
            after_image,
            full,
            before_filters,
            after_filters,
            true);
    }

    Entry entry;
    entry.kind = EntryKind::FullSnapshot;
    entry.label = std::move(label);
    entry.before_image = before_image;
    entry.after_image = after_image;
    entry.before_filters = before_filters;
    entry.after_filters = after_filters;
    entry.memory_bytes = entry.before_image.pixels.size() + entry.after_image.pixels.size();

    CommitEntry(std::move(entry));
    return true;
}

bool TextureUndoHistory::Undo(
    RgbaImage& in_out_image,
    TextureFilterParams* in_out_filters,
    std::string* out_label) {
    if (undo_stack_.empty()) {
        return false;
    }

    Entry entry = std::move(undo_stack_.back());
    undo_stack_.pop_back();

    bool ok = true;
    if (entry.kind == EntryKind::FullSnapshot) {
        in_out_image = entry.before_image;
    } else {
        ok = ApplyPackedRectPixels(in_out_image, entry.rect, entry.before_pixels);
    }

    if (!ok) {
        undo_stack_.push_back(std::move(entry));
        return false;
    }

    if (in_out_filters) {
        *in_out_filters = entry.before_filters;
    }
    if (out_label) {
        *out_label = entry.label;
    }

    redo_stack_.push_back(std::move(entry));
    return true;
}

bool TextureUndoHistory::Redo(
    RgbaImage& in_out_image,
    TextureFilterParams* in_out_filters,
    std::string* out_label) {
    if (redo_stack_.empty()) {
        return false;
    }

    Entry entry = std::move(redo_stack_.back());
    redo_stack_.pop_back();

    bool ok = true;
    if (entry.kind == EntryKind::FullSnapshot) {
        in_out_image = entry.after_image;
    } else {
        ok = ApplyPackedRectPixels(in_out_image, entry.rect, entry.after_pixels);
    }

    if (!ok) {
        redo_stack_.push_back(std::move(entry));
        return false;
    }

    if (in_out_filters) {
        *in_out_filters = entry.after_filters;
    }
    if (out_label) {
        *out_label = entry.label;
    }

    undo_stack_.push_back(std::move(entry));
    return true;
}

} // namespace dequake::textures
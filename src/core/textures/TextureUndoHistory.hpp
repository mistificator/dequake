#pragma once

#include "textures/ImageData.hpp"
#include "textures/TexturePaintEngine.hpp"
#include "textures/TextureProcessor.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::textures {

// Компактная история Undo/Redo для Texture Studio:
// хранит только изменённый прямоугольник пикселей (RectPatch) при одинаковом размере холста
// и полный снимок (FullSnapshot) при ресайзе, повороте на 90° или импорте.
class TextureUndoHistory {
public:
    static constexpr std::size_t kDefaultMaxSteps = 100U;
    static constexpr std::size_t kDefaultMaxMemoryBytes = 128U * 1024U * 1024U;

    explicit TextureUndoHistory(
        std::size_t max_steps = kDefaultMaxSteps,
        std::size_t max_memory_bytes = kDefaultMaxMemoryBytes);

    void SetLimits(std::size_t max_steps, std::size_t max_memory_bytes);
    void Clear() noexcept;

    // Записывает локальное изменение в пределах dirty_rect (автоматически сужает до реально изменённых пикселей;
    // при изменении размеров изображения автоматически переключается на FullSnapshot).
    bool PushPatch(
        std::string label,
        const RgbaImage& before_image,
        const RgbaImage& after_image,
        const PixelRect& dirty_rect,
        const TextureFilterParams& before_filters = {},
        const TextureFilterParams& after_filters = {},
        bool force_record_if_pixels_equal = false);

    // Записывает произвольное изменение (ресайз, поворот, импорт, сброс/запекание фильтров).
    // Если размеры не изменились, автоматически выделяет компактный RectPatch.
    bool PushFull(
        std::string label,
        const RgbaImage& before_image,
        const RgbaImage& after_image,
        const TextureFilterParams& before_filters = {},
        const TextureFilterParams& after_filters = {});

    bool Undo(
        RgbaImage& in_out_image,
        TextureFilterParams* in_out_filters = nullptr,
        std::string* out_label = nullptr);

    bool Redo(
        RgbaImage& in_out_image,
        TextureFilterParams* in_out_filters = nullptr,
        std::string* out_label = nullptr);

    bool CanUndo() const noexcept { return !undo_stack_.empty(); }
    bool CanRedo() const noexcept { return !redo_stack_.empty(); }
    std::size_t UndoCount() const noexcept { return undo_stack_.size(); }
    std::size_t RedoCount() const noexcept { return redo_stack_.size(); }
    std::size_t EstimatedMemoryBytes() const noexcept { return total_memory_bytes_; }

    std::string_view NextUndoLabel() const noexcept;
    std::string_view NextRedoLabel() const noexcept;

private:
    enum class EntryKind : std::uint8_t {
        RectPatch = 0,
        FullSnapshot = 1
    };

    struct Entry {
        EntryKind kind = EntryKind::RectPatch;
        std::string label;
        PixelRect rect{};
        std::vector<std::uint8_t> before_pixels;
        std::vector<std::uint8_t> after_pixels;
        RgbaImage before_image;
        RgbaImage after_image;
        TextureFilterParams before_filters{};
        TextureFilterParams after_filters{};
        std::size_t memory_bytes = 0;
    };

    void CommitEntry(Entry entry);
    void ClearRedoStack() noexcept;
    void EnforceLimits() noexcept;

    std::size_t max_steps_ = kDefaultMaxSteps;
    std::size_t max_memory_bytes_ = kDefaultMaxMemoryBytes;
    std::size_t total_memory_bytes_ = 0;
    std::deque<Entry> undo_stack_;
    std::deque<Entry> redo_stack_;
};

} // namespace dequake::textures
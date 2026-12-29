#pragma once

#include "textures/ImageData.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dequake::textures {

// Потокобезопасный in-memory слой несохранённых текстур из Texture Studio.
// Имеет высший приоритет в TextureLoader, позволяя мгновенно видеть правки
// на 3D-моделях (Model Studio) и геометрии уровня (Map Viewer) без записи на диск.
class LiveTextureOverlay {
public:
    static LiveTextureOverlay& Global();

    // Нормализует ключ текстуры (lowercase, прямые слэши, снятие известного расширения файла)
    static std::string CanonicalKey(std::string_view raw_key);

    // Сохраняет или обновляет живую текстуру (опционально с алиасами, напр. короткое Q2-имя + полный VFS-путь)
    std::uint64_t Set(
        std::string_view key,
        RgbaImage image,
        const std::vector<std::string>& alias_keys = {});

    // Удаляет живую правку (и связанные алиасы), возвращая оригинальную текстуру из VFS
    bool Remove(std::string_view key);

    void Clear();

    // Ищет живую текстуру с автоматическим подбором форм ключа (с/без textures/, с/без mount-префикса)
    std::shared_ptr<const RgbaImage> Find(std::string_view key) const;

    bool Contains(std::string_view key) const;
    bool Empty() const noexcept;
    std::uint64_t Revision() const noexcept { return revision_.load(std::memory_order_acquire); }
    std::vector<std::string> ListPrimaryKeys() const;

private:
    struct Entry {
        std::string primary_key;
        std::shared_ptr<const RgbaImage> image;
        std::vector<std::string> all_keys;
    };

    std::shared_ptr<const RgbaImage> FindExactLocked(const std::string& canonical) const;

    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<const RgbaImage>> by_key_;
    std::unordered_map<std::string, Entry> primaries_;
    std::atomic<std::uint64_t> revision_{ 0 };
};

} // namespace dequake::textures
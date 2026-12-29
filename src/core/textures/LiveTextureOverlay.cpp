#include "textures/LiveTextureOverlay.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <array>

namespace dequake::textures {

namespace {

std::string StripKnownImageExt(std::string s) {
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

std::vector<std::string> ExpandLookupKeys(const std::string& canonical) {
    std::vector<std::string> keys;
    if (canonical.empty()) {
        return keys;
    }

    auto push_unique = [&](std::string k) {
        if (!k.empty() && std::find(keys.begin(), keys.end(), k) == keys.end()) {
            keys.push_back(std::move(k));
        }
    };

    push_unique(canonical);

    if (canonical.starts_with("textures/")) {
        push_unique(canonical.substr(9U));
    } else {
        push_unique("textures/" + canonical);
    }

    // Если путь содержит mount-префикс (напр. "q2_remaster/textures/e1u1/wall1" или "q2_remaster/players/male/grunt")
    static constexpr std::array<std::string_view, 4> kMarkers = {
        "/textures/", "/players/", "/models/", "/pics/"
    };
    for (const auto marker : kMarkers) {
        const std::size_t pos = canonical.find(marker);
        if (pos != std::string::npos) {
            const std::string rel = canonical.substr(pos + 1U);
            push_unique(rel);
            if (rel.starts_with("textures/")) {
                push_unique(rel.substr(9U));
            }
        }
    }

    return keys;
}

} // namespace

LiveTextureOverlay& LiveTextureOverlay::Global() {
    static LiveTextureOverlay instance;
    return instance;
}

std::string LiveTextureOverlay::CanonicalKey(std::string_view raw_key) {
    std::string norm = util::ToLowerAscii(util::NormalizeVirtualPath(raw_key));
    return StripKnownImageExt(std::move(norm));
}

std::uint64_t LiveTextureOverlay::Set(
    std::string_view key,
    RgbaImage image,
    const std::vector<std::string>& alias_keys) {
    const std::string primary = CanonicalKey(key);
    if (primary.empty() || !image.Valid()) {
        return Revision();
    }

    auto shared_img = std::make_shared<const RgbaImage>(std::move(image));

    std::unique_lock lock(mutex_);

    if (const auto old_it = primaries_.find(primary); old_it != primaries_.end()) {
        for (const auto& k : old_it->second.all_keys) {
            by_key_.erase(k);
        }
        primaries_.erase(old_it);
    }

    Entry entry;
    entry.primary_key = primary;
    entry.image = shared_img;

    auto register_key = [&](const std::string& k) {
        if (k.empty()) return;
        if (std::find(entry.all_keys.begin(), entry.all_keys.end(), k) == entry.all_keys.end()) {
            entry.all_keys.push_back(k);
        }
        by_key_[k] = shared_img;
    };

    for (const auto& k : ExpandLookupKeys(primary)) {
        register_key(k);
    }
    for (const auto& alias : alias_keys) {
        for (const auto& k : ExpandLookupKeys(CanonicalKey(alias))) {
            register_key(k);
        }
    }

    primaries_.emplace(primary, std::move(entry));
    return revision_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
}

bool LiveTextureOverlay::Remove(std::string_view key) {
    const std::string canonical = CanonicalKey(key);
    if (canonical.empty()) {
        return false;
    }

    std::unique_lock lock(mutex_);

    std::string target_primary;
    if (primaries_.contains(canonical)) {
        target_primary = canonical;
    } else {
        for (const auto& [pk, entry] : primaries_) {
            if (std::find(entry.all_keys.begin(), entry.all_keys.end(), canonical) != entry.all_keys.end()) {
                target_primary = pk;
                break;
            }
        }
    }

    if (target_primary.empty()) {
        return false;
    }

    const auto it = primaries_.find(target_primary);
    for (const auto& k : it->second.all_keys) {
        by_key_.erase(k);
    }
    primaries_.erase(it);
    revision_.fetch_add(1U, std::memory_order_acq_rel);
    return true;
}

void LiveTextureOverlay::Clear() {
    std::unique_lock lock(mutex_);
    if (primaries_.empty() && by_key_.empty()) {
        return;
    }
    primaries_.clear();
    by_key_.clear();
    revision_.fetch_add(1U, std::memory_order_acq_rel);
}

std::shared_ptr<const RgbaImage> LiveTextureOverlay::FindExactLocked(const std::string& canonical) const {
    if (const auto it = by_key_.find(canonical); it != by_key_.end()) {
        return it->second;
    }
    return nullptr;
}

std::shared_ptr<const RgbaImage> LiveTextureOverlay::Find(std::string_view key) const {
    const std::string canonical = CanonicalKey(key);
    if (canonical.empty()) {
        return nullptr;
    }

    std::shared_lock lock(mutex_);
    if (by_key_.empty()) {
        return nullptr;
    }

    if (auto hit = FindExactLocked(canonical)) {
        return hit;
    }

    for (const auto& cand : ExpandLookupKeys(canonical)) {
        if (auto hit = FindExactLocked(cand)) {
            return hit;
        }
    }
    return nullptr;
}

bool LiveTextureOverlay::Contains(std::string_view key) const {
    return Find(key) != nullptr;
}

bool LiveTextureOverlay::Empty() const noexcept {
    std::shared_lock lock(mutex_);
    return primaries_.empty();
}

std::vector<std::string> LiveTextureOverlay::ListPrimaryKeys() const {
    std::shared_lock lock(mutex_);
    std::vector<std::string> out;
    out.reserve(primaries_.size());
    for (const auto& [pk, _] : primaries_) {
        out.push_back(pk);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace dequake::textures
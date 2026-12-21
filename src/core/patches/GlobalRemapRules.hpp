#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::patches {

enum class RemapAction : std::uint8_t {
    Replace = 0, // Заменить класс и/или применить свойства (включая disposition)
    Delete       // Удалить все экземпляры данного classname на карте
};

enum class NpcDisposition : std::uint8_t {
    Default = 0, // Стандартное поведение движка (ключ dequake_disposition не пишется)
    Hostile,     // Явно враждебный к игроку
    Passive,     // Неагрессивный NPC (не атакует никого, не идёт в total_monsters)
    Neutral,     // Мирный, пока игрок его не атакует
    Friendly     // Союзник игрока (атакует враждебных монстров)
};

std::string_view RemapActionName(RemapAction action) noexcept;
RemapAction ParseRemapAction(std::string_view raw) noexcept;

std::string_view NpcDispositionName(NpcDisposition disposition) noexcept;
NpcDisposition ParseNpcDisposition(std::string_view raw) noexcept;

struct RemapRule {
    bool enabled = true;
    std::string from_classname;
    RemapAction action = RemapAction::Replace;
    std::string to_classname; // Пусто при Replace -> оставить исходный classname (менять только свойства/disposition)
    NpcDisposition disposition = NpcDisposition::Default;
    std::map<std::string, std::string> set_properties;
    std::vector<std::string> remove_properties;
    std::vector<std::string> only_maps;    // Если не пусто — действует только на перечисленных картах (stem, напр. "base1")
    std::vector<std::string> exclude_maps; // Карты-исключения
    std::string note;

    bool MatchesMap(std::string_view map_stem) const noexcept;
};

class GlobalRemapRules {
public:
    static constexpr int kSchemaVersion = 1;

    static GlobalRemapRules LoadFromFile(const std::filesystem::path& file_path);
    void SaveToFile(const std::filesystem::path& file_path) const;

    const std::vector<RemapRule>& Rules() const noexcept { return rules_; }
    std::vector<RemapRule>& Rules() noexcept { return rules_; }

    // Ищет первое включённое правило для (classname, map_stem) без учёта регистра
    const RemapRule* FindRule(std::string_view classname, std::string_view map_stem = {}) const noexcept;

    bool HasActiveRules() const noexcept;
    void Clear() noexcept { rules_.clear(); }

private:
    std::vector<RemapRule> rules_;
};

} // namespace dequake::patches
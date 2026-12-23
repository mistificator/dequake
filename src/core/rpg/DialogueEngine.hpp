#pragma once

#include "rpg/DialogueTypes.hpp"
#include "rpg/RpgStateStore.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::rpg {

struct DialogueSession {
    bool active = false;
    std::int32_t npc_edict_num = 0;
    std::string npc_id;
    DialogueAsset asset;
    std::string current_node_id;
    int selected_choice = 0;

    const DialogueNode* CurrentNode() const noexcept;
    std::vector<std::size_t> VisibleChoiceIndices(const RpgStateStore& store) const;
};

class DialogueEngine {
public:
    static constexpr std::size_t kMaxSafeLayoutBytes = 980U;

    // Ищет dialogues/<id>.dlg.json (или .json) по каталогам search_dirs
    static std::filesystem::path FindDialogueFile(
        std::string_view dialogue_id,
        const std::vector<std::filesystem::path>& search_dirs);

    static std::optional<DialogueAsset> LoadFromFile(
        const std::filesystem::path& file_path,
        std::string_view fallback_id = {});

    // Открывает диалог в сессии, выбирает стартовый узел и выполняет его on_enter действия
    static bool OpenSession(
        DialogueSession& session,
        std::string_view dialogue_id,
        std::string_view start_node_override,
        std::int32_t npc_edict_num,
        std::string_view npc_id,
        const std::vector<std::filesystem::path>& search_dirs,
        RpgStateStore& store,
        DialogueExecutionEffects& out_effects);

    // Сдвигает выделение варианта ответа (delta = -1 / +1)
    static bool MoveSelection(
        DialogueSession& session,
        int delta,
        const RpgStateStore& store);

    // Выбирает вариант ответа (visible_choice_idx < 0 -> текущий выделенный),
    // выполняет actions и переходит к следующему узлу (или закрывает диалог)
    static bool Choose(
        DialogueSession& session,
        int visible_choice_idx,
        RpgStateStore& store,
        DialogueExecutionEffects& out_effects);

    static void CloseSession(DialogueSession& session) noexcept;

    // Генерирует валидную строку Quake II SVC_LAYOUT (работает в Remaster, Q2RTX, Yamagi и Q2PRO)
    static std::string BuildQuake2Layout(
        const DialogueSession& session,
        const RpgStateStore& store);

private:
    static void ExecuteActions(
        const std::vector<DialogueAction>& actions,
        const DialogueSession& session,
        RpgStateStore& store,
        DialogueExecutionEffects& out_effects);

    static std::string SanitizeLayoutText(std::string_view raw, std::size_t max_chars);
    static std::vector<std::string> WrapText(
        std::string_view text,
        std::size_t first_lines_width,
        std::size_t first_lines_count,
        std::size_t normal_width,
        std::size_t max_lines);
};

} // namespace dequake::rpg
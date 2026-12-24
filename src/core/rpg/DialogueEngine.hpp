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
    bool has_wide_panel = true;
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
    static constexpr std::size_t kDialogueLineWidth = 38U;
    static constexpr std::size_t kDialogueMaxLines = 4U;

    static std::string_view ActionTypeName(DialogueActionType type) noexcept;

    // Ищет dialogues/<id>.dlg.json (или .json) по каталогам search_dirs
    static std::filesystem::path FindDialogueFile(
        std::string_view dialogue_id,
        const std::vector<std::filesystem::path>& search_dirs);

    static std::optional<DialogueAsset> ParseFromJsonText(
        std::string_view json_text,
        std::string_view fallback_id = {});

    static std::optional<DialogueAsset> LoadFromFile(
        const std::filesystem::path& file_path,
        std::string_view fallback_id = {});

    static std::string SerializeToJson(
        const DialogueAsset& asset,
        int indent = 2);

    static bool SaveToFile(
        const std::filesystem::path& file_path,
        const DialogueAsset& asset);

    // Проверяет граф диалога (наличие start_node, битые ссылки next, недостижимые узлы)
    static std::vector<std::string> ValidateAsset(const DialogueAsset& asset);

    // Возвращает отображаемое имя (speaker) с учётом текущего узла диалога (для HUD-подсказки)
    static std::string ResolveSpeakerName(
        std::string_view dialogue_id,
        std::string_view start_node_override,
        std::string_view npc_id,
        const std::vector<std::filesystem::path>& search_dirs,
        const RpgStateStore& store);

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

    // Открывает сессию из уже загруженного/редактируемого DialogueAsset (для Playtest в Студии)
    static bool OpenSessionFromAsset(
        DialogueSession& session,
        DialogueAsset asset,
        std::string_view start_node_override,
        std::int32_t npc_edict_num,
        std::string_view npc_id,
        RpgStateStore& store,
        DialogueExecutionEffects& out_effects);

    // Сдвигает выделение варианта ответа (delta = -1 / +1)
    static bool MoveSelection(
        DialogueSession& session,
        int delta,
        const RpgStateStore& store);

    // Выбирает вариант ответа (visible_choice_idx < 0 -> текущий выделенный)
    static bool Choose(
        DialogueSession& session,
        int visible_choice_idx,
        RpgStateStore& store,
        DialogueExecutionEffects& out_effects);

    static void CloseSession(DialogueSession& session) noexcept;

    // Генерирует валидную строку Quake II SVC_LAYOUT (полноширинная нижняя RPG-панель + портрет сверху слева)
    static std::string BuildQuake2Layout(
        const DialogueSession& session,
        const RpgStateStore& store);

    // Утилита переноса текста по правилам нижней RPG-панели Quake II
    static std::vector<std::string> WrapTextForQuake2(
        std::string_view text,
        bool has_portrait = false);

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

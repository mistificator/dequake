#pragma once

#include "rpg/RpgStateStore.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace dequake::rpg {

// 3-шаговый модальный мастер создания героя при старте кампании (SVC_LAYOUT):
// Шаг 0: Пол (Male / Female)
// Шаг 1: Внешний вид / скин модели игрока (players/male/* или players/female/*)
// Шаг 2: Позывной / имя (из списка или текущий ник игрока из Quake II)
class HeroCreatorUi {
public:
    static constexpr std::size_t kMaxSafeLayoutBytes = 980U;

    enum class Step : int {
        Gender = 0,
        Skin   = 1,
        Name   = 2
    };

    void Open(std::string_view fallback_client_name, const RpgHeroProfile& current_profile);
    void Close() noexcept;
    bool IsOpen() const noexcept { return active_; }

    // Перемещение курсора вверх/вниз (delta = -1 / +1)
    bool MoveSelection(int delta) noexcept;

    // Выбор пункта (option_idx < 0 -> текущий выделенный).
    // Возвращает true, если мастер завершён и профиль записан в store.
    bool ConfirmOption(int option_idx, RpgStateStore& store);

    // Возврат на предыдущий шаг (или закрытие с текущими значениями)
    bool GoBack() noexcept;

    // Быстрое закрытие с применением значений по умолчанию (если игрок нажал Tab)
    void AcceptDefaults(RpgStateStore& store);

    std::string BuildQuake2Layout(int bg_kind = 1) const;

private:
    int CurrentOptionCount() const noexcept;
    std::string EffectiveClientName() const;

    bool active_ = false;
    Step step_ = Step::Gender;
    int selected_ = 0;

    RpgHeroGender chosen_gender_ = RpgHeroGender::Male;
    std::string chosen_skin_ = "male/grunt";
    std::string client_nick_ = "Bitterman";
};

} // namespace dequake::rpg
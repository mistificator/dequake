#include "rpg/HeroCreatorUi.hpp"
#include "util/StringUtil.hpp"

#include <array>

namespace dequake::rpg {

namespace {

struct SkinPreset {
    const char* label;
    const char* skin_path;
};

constexpr std::array<SkinPreset, 6> kMaleSkins = {{
    { "Grunt (Standard Marine)", "male/grunt" },
    { "Major (Veteran)",         "male/major" },
    { "Viper (Spec-Ops)",        "male/viper" },
    { "NightOps (Stealth)",      "male/nightops" },
    { "Recon (Scout)",           "male/recon" },
    { "Flak (Heavy)",            "male/flak" }
}};

constexpr std::array<SkinPreset, 6> kFemaleSkins = {{
    { "Athena (Standard Marine)", "female/athena" },
    { "Cobalt (Tactical)",        "female/cobalt" },
    { "Lotus (Spec-Ops)",         "female/lotus" },
    { "Voodoo (Scout)",           "female/voodoo" },
    { "Venus (Officer)",          "female/venus" },
    { "Brianna (Veteran)",        "female/brianna" }
}};

constexpr std::array<const char*, 6> kMaleNames = {
    "Bitterman", "Kane", "Carter", "Reyes", "Mercer", "Cole"
};

constexpr std::array<const char*, 6> kFemaleNames = {
    "Kira", "Nova", "Vega", "Reyes", "Sloane", "Valerie"
};

bool IsPlaceholderName(std::string_view raw) noexcept {
    const std::string_view t = util::TrimAscii(raw);
    return t.empty() ||
           t.starts_with("##") ||
           util::EqualsIgnoreCase(t, "player") ||
           util::EqualsIgnoreCase(t, "badinfo");
}

} // namespace

void HeroCreatorUi::Open(std::string_view fallback_client_name, const RpgHeroProfile& current_profile) {
    active_ = true;
    step_ = Step::Gender;
    selected_ = (current_profile.gender == RpgHeroGender::Female) ? 1 : 0;
    chosen_gender_ = current_profile.gender;
    chosen_skin_ = current_profile.model_skin.empty()
                       ? (chosen_gender_ == RpgHeroGender::Female ? "female/athena" : "male/grunt")
                       : current_profile.model_skin;

    if (!IsPlaceholderName(fallback_client_name)) {
        client_nick_ = util::SanitizeLayoutText(util::TrimAscii(fallback_client_name), 24U);
    } else if (!IsPlaceholderName(current_profile.name)) {
        client_nick_ = util::SanitizeLayoutText(current_profile.name, 24U);
    } else {
        client_nick_ = (chosen_gender_ == RpgHeroGender::Female) ? "Kira" : "Bitterman";
    }
}

void HeroCreatorUi::Close() noexcept {
    active_ = false;
    step_ = Step::Gender;
    selected_ = 0;
}

int HeroCreatorUi::CurrentOptionCount() const noexcept {
    switch (step_) {
    case Step::Gender: return 2;
    case Step::Skin:   return static_cast<int>(kMaleSkins.size()) + 1;
    case Step::Name:   return static_cast<int>(kMaleNames.size()) + 2;
    default:           return 1;
    }
}

std::string HeroCreatorUi::EffectiveClientName() const {
    if (!IsPlaceholderName(client_nick_)) {
        return client_nick_;
    }
    return (chosen_gender_ == RpgHeroGender::Female) ? "Kira" : "Bitterman";
}

bool HeroCreatorUi::MoveSelection(int delta) noexcept {
    if (!active_) return false;
    const int cnt = CurrentOptionCount();
    if (cnt <= 1) {
        selected_ = 0;
        return false;
    }
    selected_ = ((selected_ + delta) % cnt + cnt) % cnt;
    return true;
}

bool HeroCreatorUi::GoBack() noexcept {
    if (!active_) return false;
    if (step_ == Step::Name) {
        step_ = Step::Skin;
        selected_ = 0;
        return true;
    }
    if (step_ == Step::Skin) {
        step_ = Step::Gender;
        selected_ = (chosen_gender_ == RpgHeroGender::Female) ? 1 : 0;
        return true;
    }
    return false;
}

void HeroCreatorUi::AcceptDefaults(RpgStateStore& store) {
    if (!active_) return;
    store.SetHeroProfile(chosen_gender_, EffectiveClientName(), chosen_skin_, true);
    Close();
}

bool HeroCreatorUi::ConfirmOption(int option_idx, RpgStateStore& store) {
    if (!active_) return false;
    const int cnt = CurrentOptionCount();
    const int pick = (option_idx < 0) ? selected_ : option_idx;
    if (pick < 0 || pick >= cnt) {
        return false;
    }

    if (step_ == Step::Gender) {
        chosen_gender_ = (pick == 1) ? RpgHeroGender::Female : RpgHeroGender::Male;
        chosen_skin_ = (chosen_gender_ == RpgHeroGender::Female) ? kFemaleSkins[0].skin_path : kMaleSkins[0].skin_path;
        step_ = Step::Skin;
        selected_ = 0;
        return false;
    }

    if (step_ == Step::Skin) {
        const auto& skins = (chosen_gender_ == RpgHeroGender::Female) ? kFemaleSkins : kMaleSkins;
        if (pick == static_cast<int>(skins.size())) {
            GoBack();
            return false;
        }
        chosen_skin_ = skins[static_cast<std::size_t>(pick)].skin_path;
        step_ = Step::Name;
        selected_ = 0;
        return false;
    }

    const auto& names = (chosen_gender_ == RpgHeroGender::Female) ? kFemaleNames : kMaleNames;
    const int nick_idx = static_cast<int>(names.size());
    const int back_idx = nick_idx + 1;
    if (pick == back_idx) {
        GoBack();
        return false;
    }

    const std::string final_name = (pick == nick_idx)
                                       ? EffectiveClientName()
                                       : std::string(names[static_cast<std::size_t>(pick)]);

    store.SetHeroProfile(chosen_gender_, final_name, chosen_skin_, true);
    Close();
    return true;
}

std::string HeroCreatorUi::BuildQuake2Layout(int bg_kind) const {
    if (!active_) return {};

    std::string out;
    out.reserve(kMaxSafeLayoutBytes);

    if (bg_kind == 2) {
        out += "xv 0 yv 0 picn dequake/journal_bg ";
    } else if (bg_kind == 1) {
        out += "xv 0 yv 12 picn dequake/dlg_panel xv 0 yv 110 picn dequake/dlg_panel ";
    } else {
        out += "xv 32 yv 8 picn inventory ";
    }

    const int left_x = (bg_kind == 0) ? 44 : 16;
    const std::size_t max_chars = (bg_kind == 0) ? 30U : 36U;

    auto append_line = [&](int x, int y, const std::string& text, bool green) {
        const std::string cmd =
            "xv " + std::to_string(x) + " yv " + std::to_string(y) +
            (green ? " string2 \"" : " string \"") +
            util::SanitizeLayoutText(text, max_chars) + "\" ";
        if (out.size() + cmd.size() + 48U < kMaxSafeLayoutBytes) {
            out += cmd;
        }
    };

    const int step_num = static_cast<int>(step_) + 1;
    append_line(left_x, 20, "HERO PROFILE  [Step " + std::to_string(step_num) + " / 3]", true);

    int y = 40;
    auto draw_opt = [&](int idx, const std::string& label) {
        const bool sel = (idx == selected_);
        const std::string prefix = (sel ? ">" : " ") + std::to_string(idx + 1) + ". ";
        append_line(left_x + 2, y, prefix + label, sel);
        y += 12;
    };

    if (step_ == Step::Gender) {
        append_line(left_x, y, "Select your character gender:", false);
        y += 16;
        draw_opt(0, "Male Marine");
        draw_opt(1, "Female Marine");
    } else if (step_ == Step::Skin) {
        const char* g_lbl = (chosen_gender_ == RpgHeroGender::Female) ? "Female" : "Male";
        append_line(left_x, y, std::string("Select appearance (") + g_lbl + "):", false);
        y += 16;
        const auto& skins = (chosen_gender_ == RpgHeroGender::Female) ? kFemaleSkins : kMaleSkins;
        for (int i = 0; i < static_cast<int>(skins.size()); ++i) {
            draw_opt(i, skins[static_cast<std::size_t>(i)].label);
        }
        draw_opt(static_cast<int>(skins.size()), "[Back]");
    } else {
        append_line(left_x, y, "Select callsign for companions:", false);
        y += 16;
        const auto& names = (chosen_gender_ == RpgHeroGender::Female) ? kFemaleNames : kMaleNames;
        for (int i = 0; i < static_cast<int>(names.size()); ++i) {
            draw_opt(i, names[static_cast<std::size_t>(i)]);
        }
        draw_opt(static_cast<int>(names.size()), "Keep Name (" + EffectiveClientName() + ")");
        draw_opt(static_cast<int>(names.size()) + 1, "[Back]");
    }

    const int f1_y = (bg_kind == 0) ? 174 : 190;
    const int f2_y = (bg_kind == 0) ? 186 : 202;
    append_line(left_x, f1_y, "1-8/W-S/Wheel:Pick Enter/E:OK", true);
    append_line(left_x, f2_y, "F1 / Tab: Cancel", false);
    return out;
}

} // namespace dequake::rpg

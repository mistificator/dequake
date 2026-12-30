#include "models/ActorBakeRecipe.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace dequake::models {

namespace {

std::string SanitizeActorSlug(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_underscore = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_underscore = false;
        } else if (!out.empty() && !prev_underscore) {
            out.push_back('_');
            prev_underscore = true;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out;
}

std::vector<std::string> ReadNormalizedDirList(const nlohmann::json& obj, const char* key) {
    std::vector<std::string> out;
    if (!obj.contains(key) || !obj[key].is_array()) {
        return out;
    }
    std::unordered_set<std::string> seen;
    for (const auto& item : obj[key]) {
        if (!item.is_string()) {
            continue;
        }
        std::string dir = util::EnsureTrailingSlash(util::NormalizeVirtualPath(item.get<std::string>()));
        if (!dir.empty() && seen.insert(util::ToLowerAscii(dir)).second) {
            out.push_back(std::move(dir));
        }
    }
    return out;
}

bool ContainsAny(std::string_view text, std::initializer_list<std::string_view> tokens) noexcept {
    for (const auto t : tokens) {
        if (text.find(t) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

int ScoreClipNameForSlot(ActorAnimSlot slot, std::string_view raw_name) {
    const std::string name = util::ToLowerAscii(raw_name);
    if (name.empty() || name == "all_frames") {
        return -1000;
    }

    const bool is_q2_crouch =
        name == "crstnd" || name == "crwalk" || name == "crattak" ||
        name == "crpain" || name == "crdeath";
    const bool is_crouch_or_special = is_q2_crouch || ContainsAny(name, {
                                                                            "crouch", "cr_", "_cr", "kneel", "duck", "cover", "low", "squat",
                                                                            "crawl", "lean", "prone", "swim", "climb", "ladder", "pray",
                                                                            "chair", "sit", "sleep", "table", "talk", "salute", "smoke", "cine",
                                                                            "injured", "wound"
                                                                        });
    const bool is_death = ContainsAny(name, { "death", "dead", "die" });
    const bool is_pain  = ContainsAny(name, { "pain", "flinch", "hit" });

    int score = 0;
    switch (slot) {
    case ActorAnimSlot::Stand:
        if (is_death || is_pain) return -500;
        if (name == "alert_idle" || name == "stand" || name == "idle" || name == "legs_idle") score += 120;
        else if (name == "relaxed_idle" || name == "stand_idle" || name == "idle_stand") score += 110;
        else if (ContainsAny(name, { "idle", "stand" })) score += 80;
        else return -100;
        if (ContainsAny(name, { "alert", "combat", "rifle", "2h" })) score += 15;
        if (ContainsAny(name, { "walk", "run", "attack", "fire", "reload", "turn" })) score -= 60;
        if (is_crouch_or_special) score -= 50;
        return score;

    case ActorAnimSlot::Walk:
        if (is_death || is_pain) return -500;
        if (name == "alert_walk" || name == "alert_walk_no_reload" || name == "walk" || name == "legs_walk") score += 120;
        else if (name == "relaxed_walk" || name == "walk_forward") score += 110;
        else if (ContainsAny(name, { "walk", "patrol" })) score += 80;
        else return -100;
        if (ContainsAny(name, { "back", "strafe", "left", "right", "limp" })) score -= 45;
        if (ContainsAny(name, { "alert", "forward", "2h", "rifle" })) score += 12;
        if (is_crouch_or_special) score -= 50;
        return score;

    case ActorAnimSlot::Run:
        if (is_death || is_pain) return -500;
        if (name == "alert_run" || name == "run" || name == "legs_run") score += 120;
        else if (name == "run_forward" || name == "sprint") score += 110;
        else if (ContainsAny(name, { "run", "sprint", "charge" })) score += 80;
        else return -100;
        if (ContainsAny(name, { "back", "strafe", "left", "right" })) score -= 45;
        if (ContainsAny(name, { "alert", "forward", "2h", "rifle" })) score += 12;
        if (is_crouch_or_special) score -= 50;
        return score;

    case ActorAnimSlot::Attack:
        if (is_death || is_pain) return -500;
        if (name == "alert_attack" || name == "attack" || name == "attak" || name == "fire") score += 120;
        else if (ContainsAny(name, { "attack", "attak", "fire", "shoot" })) score += 85;
        else return -100;
        if (ContainsAny(name, { "rifle", "2h", "mg", "stand", "alert" })) score += 15;
        if (ContainsAny(name, { "melee", "kick", "knife", "grenade", "throw" })) score -= 35;
        if (is_crouch_or_special) score -= 50;
        return score;

    case ActorAnimSlot::Pain1:
    case ActorAnimSlot::Pain2:
        if (is_death) return -500;
        if (!is_pain) return -100;
        score += 90;
        if (slot == ActorAnimSlot::Pain1) {
            if (ContainsAny(name, { "pain1", "chest", "torso", "stand" })) score += 25;
        } else {
            if (ContainsAny(name, { "pain2", "head", "arm", "gut", "shoulder" })) score += 25;
        }
        if (is_crouch_or_special) score -= 40;
        return score;

    case ActorAnimSlot::Death1:
    case ActorAnimSlot::Death2:
        if (!is_death) return -100;
        score += 90;
        if (ContainsAny(name, { "dead" }) && !ContainsAny(name, { "death" })) score -= 40;
        if (slot == ActorAnimSlot::Death1) {
            if (ContainsAny(name, { "death1", "chest", "forward", "stand", "front" })) score += 25;
        } else {
            if (ContainsAny(name, { "death2", "head", "back", "fall", "death3" })) score += 25;
        }
        if (is_crouch_or_special) score -= 30;
        return score;

    case ActorAnimSlot::Count:
    default:
        return -1000;
    }
}

std::string FindExactClipName(const ModelAsset& asset, std::initializer_list<std::string_view> names) {
    for (const auto target : names) {
        for (const auto& c : asset.animations) {
            if (util::EqualsIgnoreCase(c.name, target)) {
                return c.name;
            }
        }
    }
    return {};
}

std::string PickBestLoadedClip(
    const ModelAsset& asset,
    ActorAnimSlot slot,
    const std::unordered_set<std::string>& avoid_lower = {}) {
    std::string best_name;
    int best_score = 0;

    for (const auto& c : asset.animations) {
        int s = ScoreClipNameForSlot(slot, c.name);
        if (s <= 0) {
            continue;
        }
        if (avoid_lower.contains(util::ToLowerAscii(c.name))) {
            s -= 15;
        }
        if (s > best_score) {
            best_score = s;
            best_name = c.name;
        }
    }
    return best_name;
}

double ComputeClipDurationSec(const AnimationClip& clip) noexcept {
    const double tps = (clip.ticks_per_second > 1e-4) ? clip.ticks_per_second : 20.0;
    if (clip.kind == AnimationKind::VertexMorph) {
        return static_cast<double>(clip.frame_count) / tps;
    }
    if (clip.duration_ticks > 1e-4) {
        return clip.duration_ticks / tps;
    }
    return static_cast<double>(clip.frame_count) / tps;
}

int MaxAutoFramesForSlot(ActorAnimSlot slot) noexcept {
    switch (slot) {
    case ActorAnimSlot::Stand:  return 32;
    case ActorAnimSlot::Walk:   return 16;
    case ActorAnimSlot::Run:    return 14;
    case ActorAnimSlot::Attack: return 14;
    case ActorAnimSlot::Pain1:
    case ActorAnimSlot::Pain2:  return 8;
    case ActorAnimSlot::Death1:
    case ActorAnimSlot::Death2: return 20;
    case ActorAnimSlot::Count:
    default:                    return 12;
    }
}

void CalibrateMappingTiming(
    ActorAnimSlot slot,
    const ModelAsset& primary,
    const ModelAsset* upper,
    BakedSlotMapping& mapping) noexcept {
    if (mapping.primary_clip.empty()) {
        return;
    }

    const AnimationClip* clip = nullptr;
    for (const auto& c : primary.animations) {
        if (util::EqualsIgnoreCase(c.name, mapping.primary_clip)) {
            clip = &c;
            break;
        }
    }
    if (!clip) {
        return;
    }

    if (slot == ActorAnimSlot::Attack && upper && !mapping.upper_clip.empty()) {
        for (const auto& c : upper->animations) {
            if (util::EqualsIgnoreCase(c.name, mapping.upper_clip)) {
                clip = &c;
                break;
            }
        }
    }

    const double dur_sec = ComputeClipDurationSec(*clip);
    if (dur_sec <= 0.05) {
        mapping.target_frames = 1;
        mapping.fps = 10;
        return;
    }

    const int max_f = MaxAutoFramesForSlot(slot);
    const int ideal_at_10fps = std::max(2, static_cast<int>(std::lround(dur_sec * 10.0)));
    mapping.target_frames = std::clamp(ideal_at_10fps, 2, max_f);

    const int real_fps = static_cast<int>(std::lround(static_cast<double>(mapping.target_frames) / dur_sec));
    mapping.fps = std::clamp(real_fps, 2, 15);

    if (slot == ActorAnimSlot::Attack) {
        mapping.fire_frame = std::clamp(mapping.target_frames / 3, 0, std::max(0, mapping.target_frames - 1));
    }
}

glm::vec3 ReadVec3(const nlohmann::json& arr, const glm::vec3& fallback) {
    if (!arr.is_array() || arr.size() < 3) {
        return fallback;
    }
    return glm::vec3(arr[0].get<float>(), arr[1].get<float>(), arr[2].get<float>());
}

} // namespace

std::string_view ActorAnimSlotKey(ActorAnimSlot slot) noexcept {
    switch (slot) {
    case ActorAnimSlot::Stand:  return "stand";
    case ActorAnimSlot::Walk:   return "walk";
    case ActorAnimSlot::Run:    return "run";
    case ActorAnimSlot::Attack: return "attack";
    case ActorAnimSlot::Pain1:  return "pain1";
    case ActorAnimSlot::Pain2:  return "pain2";
    case ActorAnimSlot::Death1: return "death1";
    case ActorAnimSlot::Death2: return "death2";
    case ActorAnimSlot::Count:
    default:                    return "unknown";
    }
}

std::string_view ActorAnimSlotLabel(ActorAnimSlot slot) noexcept {
    switch (slot) {
    case ActorAnimSlot::Stand:  return "Stand";
    case ActorAnimSlot::Walk:   return "Walk";
    case ActorAnimSlot::Run:    return "Run";
    case ActorAnimSlot::Attack: return "Attack";
    case ActorAnimSlot::Pain1:  return "Pain 1";
    case ActorAnimSlot::Pain2:  return "Pain 2";
    case ActorAnimSlot::Death1: return "Death 1";
    case ActorAnimSlot::Death2: return "Death 2";
    case ActorAnimSlot::Count:
    default:                    return "Unknown";
    }
}

int DefaultFrameCountForSlot(ActorAnimSlot slot) noexcept {
    switch (slot) {
    case ActorAnimSlot::Stand:  return 16;
    case ActorAnimSlot::Walk:   return 10;
    case ActorAnimSlot::Run:    return 8;
    case ActorAnimSlot::Attack: return 8;
    case ActorAnimSlot::Pain1:  return 4;
    case ActorAnimSlot::Pain2:  return 4;
    case ActorAnimSlot::Death1: return 12;
    case ActorAnimSlot::Death2: return 12;
    case ActorAnimSlot::Count:
    default:                    return 8;
    }
}

bool DefaultLoopForSlot(ActorAnimSlot slot) noexcept {
    return slot == ActorAnimSlot::Stand ||
           slot == ActorAnimSlot::Walk ||
           slot == ActorAnimSlot::Run ||
           slot == ActorAnimSlot::Attack;
}

std::string_view ActorWeaponExportModeName(ActorWeaponExportMode mode) noexcept {
    switch (mode) {
    case ActorWeaponExportMode::BakeIntoBody:  return "bake_into_body";
    case ActorWeaponExportMode::SeparateVWeap: return "separate_vweap";
    case ActorWeaponExportMode::None:          return "none";
    default:                                   return "bake_into_body";
    }
}

ActorWeaponExportMode ParseActorWeaponExportMode(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "separate_vweap" || lower == "separate" || lower == "vweap") {
        return ActorWeaponExportMode::SeparateVWeap;
    }
    if (lower == "none" || lower == "unarmed") {
        return ActorWeaponExportMode::None;
    }
    return ActorWeaponExportMode::BakeIntoBody;
}

std::string_view ActorSkinFormatName(ActorSkinFormat fmt) noexcept {
    return (fmt == ActorSkinFormat::TgaRle) ? "tga_rle" : "png";
}

ActorSkinFormat ParseActorSkinFormat(std::string_view raw) noexcept {
    const std::string lower = util::ToLowerTrimmed(raw);
    if (lower == "tga" || lower == "tga_rle" || lower == "tga24") {
        return ActorSkinFormat::TgaRle;
    }
    return ActorSkinFormat::Png;
}

ActorBakeRecipe::ActorBakeRecipe() {
    for (std::size_t i = 0; i < kActorAnimSlotCount; ++i) {
        const auto slot = static_cast<ActorAnimSlot>(i);
        anims[i].target_frames = DefaultFrameCountForSlot(slot);
        anims[i].fps = 10;
        anims[i].loop = DefaultLoopForSlot(slot);
        anims[i].fire_frame = (slot == ActorAnimSlot::Attack) ? 2 : -1;
    }
}

std::string ActorBakeRecipe::SuggestActorId(std::string_view primary_virtual_path) {
    const std::string norm = util::NormalizeVirtualPath(primary_virtual_path);
    if (norm.empty()) {
        return "custom_actor";
    }

    std::string source_tag;
    const std::size_t first_slash = norm.find('/');
    if (first_slash != std::string::npos) {
        const std::string_view head = std::string_view(norm).substr(0, first_slash);
        if (head == "q3" || head == "q4" || head == "rtcw") {
            source_tag = std::string(head);
        }
    }

    const std::string stem = util::FileStem(norm);
    std::string base_name = stem;

    if (stem == "lower" || stem == "upper" || stem == "body" || stem == "tris" || stem == "model") {
        const std::string dir = util::ParentDir(norm);
        if (dir.size() >= 2U) {
            const std::string_view trimmed(dir.data(), dir.size() - 1U);
            const std::string_view folder = util::FileName(trimmed);
            if (!folder.empty()) {
                base_name = std::string(folder);
            }
        }
    }

    const std::string slug = SanitizeActorSlug(base_name);
    if (slug.empty()) {
        return source_tag.empty() ? "custom_actor" : (source_tag + "_actor");
    }
    if (!source_tag.empty() && !slug.starts_with(source_tag + "_")) {
        return source_tag + "_" + slug;
    }
    return slug;
}

Q2CalibrationEstimate ActorBakeRecipe::EstimateQ2Calibration(
    const glm::vec3& assembled_min,
    const glm::vec3& assembled_max,
    float studio_floor_z) noexcept {
    Q2CalibrationEstimate est;
    const float height = assembled_max.z - assembled_min.z;
    if (height > 1.0f && std::isfinite(height)) {
        est.scale = std::clamp(kQ2TargetActorHeight / height, 0.05f, 10.0f);
        est.scale = std::round(est.scale * 1000.0f) / 1000.0f;
        est.z_offset = studio_floor_z - assembled_min.z * est.scale;
        est.z_offset = std::round(est.z_offset * 10.0f) / 10.0f;
    }
    return est;
}

void ActorBakeRecipe::AutoFillAnimations(const ModelAsset& primary, const ModelAsset* upper) {
    for (std::size_t i = 0; i < kActorAnimSlotCount; ++i) {
        const auto slot = static_cast<ActorAnimSlot>(i);
        anims[i].primary_clip.clear();
        anims[i].upper_clip.clear();
        anims[i].target_frames = DefaultFrameCountForSlot(slot);
        anims[i].fps = 10;
        anims[i].loop = DefaultLoopForSlot(slot);
        anims[i].fire_frame = (slot == ActorAnimSlot::Attack) ? 2 : -1;
    }

    const bool is_q3_dual = (primary.format == ModelFormat::Md3 && upper != nullptr &&
                             !FindExactClipName(primary, { "LEGS_IDLE", "LEGS_WALK", "LEGS_RUN" }).empty());
    if (is_q3_dual) {
        const std::string legs_idle  = FindExactClipName(primary, { "LEGS_IDLE", "LEGS_TURN" });
        const std::string legs_walk  = FindExactClipName(primary, { "LEGS_WALK", "LEGS_RUN" });
        const std::string legs_run   = FindExactClipName(primary, { "LEGS_RUN", "LEGS_WALK" });
        const std::string legs_pain1 = FindExactClipName(primary, { "LEGS_LAND", "LEGS_BACK", "LEGS_IDLE" });
        const std::string legs_pain2 = FindExactClipName(primary, { "LEGS_LANDB", "LEGS_BACK", "LEGS_IDLE" });
        const std::string death1     = FindExactClipName(primary, { "BOTH_DEATH1", "BOTH_DEATH2", "BOTH_DEATH3" });
        const std::string death2     = FindExactClipName(primary, { "BOTH_DEATH2", "BOTH_DEATH3", "BOTH_DEATH1" });

        const std::string torso_stand  = FindExactClipName(*upper, { "TORSO_STAND", "TORSO_STAND2" });
        const std::string torso_attack = FindExactClipName(*upper, { "TORSO_ATTACK", "TORSO_ATTACK2" });
        const std::string torso_pain1  = FindExactClipName(*upper, { "TORSO_DROP", "TORSO_GESTURE", "TORSO_STAND" });
        const std::string torso_pain2  = FindExactClipName(*upper, { "TORSO_RAISE", "TORSO_GESTURE", "TORSO_STAND" });
        const std::string u_death1     = FindExactClipName(*upper, { "BOTH_DEATH1", "BOTH_DEATH2", "BOTH_DEATH3" });
        const std::string u_death2     = FindExactClipName(*upper, { "BOTH_DEATH2", "BOTH_DEATH3", "BOTH_DEATH1" });

        anims[static_cast<std::size_t>(ActorAnimSlot::Stand)]  = { legs_idle,  torso_stand,  10, 10, -1, true  };
        anims[static_cast<std::size_t>(ActorAnimSlot::Walk)]   = { legs_walk,  torso_stand,   8, 10, -1, true  };
        anims[static_cast<std::size_t>(ActorAnimSlot::Run)]    = { legs_run,   torso_stand,   8, 10, -1, true  };
        anims[static_cast<std::size_t>(ActorAnimSlot::Attack)] = { legs_idle,  torso_attack,  6, 10,  1, true  };
        anims[static_cast<std::size_t>(ActorAnimSlot::Pain1)]  = { legs_pain1, torso_pain1,   4, 10, -1, false };
        anims[static_cast<std::size_t>(ActorAnimSlot::Pain2)]  = { legs_pain2, torso_pain2,   4, 10, -1, false };
        anims[static_cast<std::size_t>(ActorAnimSlot::Death1)] = { death1,     u_death1,     10, 10, -1, false };
        anims[static_cast<std::size_t>(ActorAnimSlot::Death2)] = { death2,     u_death2,     10, 10, -1, false };
    } else {
        std::unordered_set<std::string> used_pain;
        std::unordered_set<std::string> used_death;

        auto assign_slot = [&](ActorAnimSlot slot, std::unordered_set<std::string>* avoid_set = nullptr) {
            const std::string chosen = avoid_set
                                           ? PickBestLoadedClip(primary, slot, *avoid_set)
                                           : PickBestLoadedClip(primary, slot);
            if (!chosen.empty()) {
                anims[static_cast<std::size_t>(slot)].primary_clip = chosen;
                if (avoid_set) {
                    avoid_set->insert(util::ToLowerAscii(chosen));
                }
            }
        };

        assign_slot(ActorAnimSlot::Stand);
        assign_slot(ActorAnimSlot::Walk);
        assign_slot(ActorAnimSlot::Run);
        assign_slot(ActorAnimSlot::Attack);
        assign_slot(ActorAnimSlot::Pain1, &used_pain);
        assign_slot(ActorAnimSlot::Pain2, &used_pain);
        assign_slot(ActorAnimSlot::Death1, &used_death);
        assign_slot(ActorAnimSlot::Death2, &used_death);

        auto& stand  = anims[static_cast<std::size_t>(ActorAnimSlot::Stand)];
        auto& walk   = anims[static_cast<std::size_t>(ActorAnimSlot::Walk)];
        auto& run    = anims[static_cast<std::size_t>(ActorAnimSlot::Run)];
        auto& attack = anims[static_cast<std::size_t>(ActorAnimSlot::Attack)];
        auto& pain1  = anims[static_cast<std::size_t>(ActorAnimSlot::Pain1)];
        auto& pain2  = anims[static_cast<std::size_t>(ActorAnimSlot::Pain2)];
        auto& death1 = anims[static_cast<std::size_t>(ActorAnimSlot::Death1)];
        auto& death2 = anims[static_cast<std::size_t>(ActorAnimSlot::Death2)];

        if (stand.primary_clip.empty() && !primary.animations.empty() &&
            !util::EqualsIgnoreCase(primary.animations.front().name, "all_frames")) {
            stand.primary_clip = primary.animations.front().name;
        }
        if (walk.primary_clip.empty())   walk.primary_clip   = !run.primary_clip.empty() ? run.primary_clip : stand.primary_clip;
        if (run.primary_clip.empty())    run.primary_clip    = walk.primary_clip;
        if (attack.primary_clip.empty()) attack.primary_clip = stand.primary_clip;
        if (pain2.primary_clip.empty())  pain2.primary_clip  = pain1.primary_clip;
        if (death2.primary_clip.empty()) death2.primary_clip = death1.primary_clip;
    }

    for (std::size_t i = 0; i < kActorAnimSlotCount; ++i) {
        CalibrateMappingTiming(static_cast<ActorAnimSlot>(i), primary, upper, anims[i]);
    }
}

std::string ActorBakeRecipe::PickBestExternalMd5Anim(
    ActorAnimSlot slot,
    const std::vector<std::string>& md5anim_paths,
    const std::vector<std::string>& avoid_paths) {
    std::unordered_set<std::string> avoid;
    for (const auto& p : avoid_paths) {
        avoid.insert(util::NormalizeVirtualPath(p));
    }

    std::string best_path;
    int best_score = 0;

    for (const auto& p : md5anim_paths) {
        const std::string stem = util::FileStem(p);
        int score = ScoreClipNameForSlot(slot, stem);
        if (score <= 0) {
            continue;
        }
        if (avoid.contains(util::NormalizeVirtualPath(p))) {
            score -= 20;
        }
        if (score > best_score) {
            best_score = score;
            best_path = p;
        }
    }
    return best_path;
}

int ActorBakeRecipe::TotalBakedFrames() const noexcept {
    int total = 0;
    for (const auto& a : anims) {
        if (!a.primary_clip.empty() && a.target_frames > 0) {
            total += a.target_frames;
        }
    }
    return total;
}

ActorBakeRecipe ActorBakeRecipe::LoadFromFile(const std::filesystem::path& file_path) {
    std::ifstream in(file_path);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open actor bake recipe: " + file_path.string());
    }

    nlohmann::json root;
    in >> root;

    ActorBakeRecipe r;
    r.actor_id = root.value("actor_id", std::string{});
    r.display_name = root.value("display_name", std::string{});

    if (root.contains("slots") && root["slots"].is_object()) {
        const auto& sl = root["slots"];
        r.primary_path      = sl.value("primary", std::string{});
        r.upper_path        = sl.value("upper", std::string{});
        r.head_path         = sl.value("head", std::string{});
        r.weapon_path       = sl.value("weapon", std::string{});
        r.primary_skin_path = sl.value("primary_skin", std::string{});
        r.upper_skin_path   = sl.value("upper_skin", std::string{});
        r.head_skin_path    = sl.value("head_skin", std::string{});
        r.weapon_skin_path  = sl.value("weapon_skin", std::string{});
        r.head_joint        = sl.value("head_joint", std::string{});
        r.weapon_joint      = sl.value("weapon_joint", std::string{});
        if (sl.contains("head_offset"))   r.head_offset   = ReadVec3(sl["head_offset"], r.head_offset);
        if (sl.contains("weapon_offset")) r.weapon_offset = ReadVec3(sl["weapon_offset"], r.weapon_offset);
    }

    r.extra_skin_dirs   = ReadNormalizedDirList(root, "extra_skin_dirs");
    r.extra_weapon_dirs = ReadNormalizedDirList(root, "extra_weapon_dirs");

    if (root.contains("skin_variants") && root["skin_variants"].is_array()) {
        for (const auto& item : root["skin_variants"]) {
            if (!item.is_object()) continue;
            ActorSkinVariant var;
            var.name              = item.value("name", std::string{});
            var.primary_skin_path = item.value("primary_skin", std::string{});
            var.upper_skin_path   = item.value("upper_skin", std::string{});
            var.head_skin_path    = item.value("head_skin", std::string{});
            var.weapon_skin_path  = item.value("weapon_skin", std::string{});
            if (item.contains("tint_rgb")) {
                var.tint_rgb = glm::clamp(ReadVec3(item["tint_rgb"], var.tint_rgb), glm::vec3(0.0f), glm::vec3(2.0f));
            }
            var.saturation = std::clamp(item.value("saturation", 1.0f), 0.0f, 2.0f);
            if (var.name.empty()) {
                var.name = "skin_" + std::to_string(r.skin_variants.size() + 1U);
            }
            r.skin_variants.push_back(std::move(var));
        }
    }

    if (root.contains("calibration") && root["calibration"].is_object()) {
        const auto& cal = root["calibration"];
        r.scale          = cal.value("scale", 1.0f);
        r.z_offset       = cal.value("z_offset", 0.0f);
        r.yaw_offset_deg = cal.value("yaw_offset_deg", 0.0f);
        r.studio_floor_z = cal.value("studio_floor_z", -24.0f);
    }

    if (root.contains("export") && root["export"].is_object()) {
        const auto& exp = root["export"];
        r.weapon_mode  = ParseActorWeaponExportMode(exp.value("weapon_mode", std::string("bake_into_body")));
        r.skin_format  = ParseActorSkinFormat(exp.value("skin_format", std::string("png")));
        r.atlas_size   = std::clamp(exp.value("atlas_size", 1024), 256, 4096);
        r.max_vertices = std::clamp(exp.value("max_vertices", kMd2MaxVertices), 256, kMd2MaxVertices);
    }
    r.export_md5 = root.value("export_md5", true);
    r.tessellation_level = std::clamp(root.value("tessellation_level", 0), 0, 2);

    if (root.contains("animations") && root["animations"].is_object()) {
        const auto& anims_obj = root["animations"];
        for (std::size_t i = 0; i < kActorAnimSlotCount; ++i) {
            const auto slot = static_cast<ActorAnimSlot>(i);
            const std::string key(ActorAnimSlotKey(slot));
            if (!anims_obj.contains(key) || !anims_obj[key].is_object()) {
                continue;
            }
            const auto& item = anims_obj[key];
            auto& dst = r.anims[i];
            dst.primary_clip  = item.value("primary_clip", std::string{});
            dst.upper_clip    = item.value("upper_clip", std::string{});
            dst.target_frames = std::clamp(item.value("target_frames", DefaultFrameCountForSlot(slot)), 0, 64);
            dst.fps           = std::clamp(item.value("fps", 10), 1, 30);
            dst.fire_frame    = item.value("fire_frame", (slot == ActorAnimSlot::Attack) ? 2 : -1);
            dst.loop          = item.value("loop", DefaultLoopForSlot(slot));
        }
    }

    return r;
}

void ActorBakeRecipe::SaveToFile(const std::filesystem::path& file_path) const {
    if (file_path.has_parent_path()) {
        std::filesystem::create_directories(file_path.parent_path());
    }

    nlohmann::json root;
    root["schema_version"] = kSchemaVersion;
    root["actor_id"] = actor_id;
    root["display_name"] = display_name;

    root["slots"] = {
        { "primary",       primary_path },
        { "upper",         upper_path },
        { "head",          head_path },
        { "weapon",        weapon_path },
        { "primary_skin",  primary_skin_path },
        { "upper_skin",    upper_skin_path },
        { "head_skin",     head_skin_path },
        { "weapon_skin",   weapon_skin_path },
        { "head_joint",    head_joint },
        { "head_offset",   { head_offset.x, head_offset.y, head_offset.z } },
        { "weapon_joint",  weapon_joint },
        { "weapon_offset", { weapon_offset.x, weapon_offset.y, weapon_offset.z } }
    };

    if (!extra_skin_dirs.empty()) {
        root["extra_skin_dirs"] = extra_skin_dirs;
    }
    if (!extra_weapon_dirs.empty()) {
        root["extra_weapon_dirs"] = extra_weapon_dirs;
    }

    if (!skin_variants.empty()) {
        nlohmann::json sv_arr = nlohmann::json::array();
        for (const auto& v : skin_variants) {
            sv_arr.push_back({
                { "name",         v.name },
                { "primary_skin", v.primary_skin_path },
                { "upper_skin",   v.upper_skin_path },
                { "head_skin",    v.head_skin_path },
                { "weapon_skin",  v.weapon_skin_path },
                { "tint_rgb",     { v.tint_rgb.x, v.tint_rgb.y, v.tint_rgb.z } },
                { "saturation",   v.saturation }
            });
        }
        root["skin_variants"] = std::move(sv_arr);
    }

    root["calibration"] = {
        { "scale",          scale },
        { "z_offset",       z_offset },
        { "yaw_offset_deg", yaw_offset_deg },
        { "studio_floor_z", studio_floor_z }
    };

    root["export"] = {
        { "weapon_mode",  std::string(ActorWeaponExportModeName(weapon_mode)) },
        { "skin_format",  std::string(ActorSkinFormatName(skin_format)) },
        { "atlas_size",   atlas_size },
        { "max_vertices", max_vertices }
    };
    root["export_md5"] = export_md5;
    root["tessellation_level"] = tessellation_level;

    nlohmann::json anims_obj = nlohmann::json::object();
    for (std::size_t i = 0; i < kActorAnimSlotCount; ++i) {
        const auto slot = static_cast<ActorAnimSlot>(i);
        const auto& a = anims[i];
        anims_obj[std::string(ActorAnimSlotKey(slot))] = {
            { "primary_clip",  a.primary_clip },
            { "upper_clip",    a.upper_clip },
            { "target_frames", a.target_frames },
            { "fps",           a.fps },
            { "fire_frame",    a.fire_frame },
            { "loop",          a.loop }
        };
    }
    root["animations"] = std::move(anims_obj);

    std::ofstream out(file_path);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to write actor bake recipe: " + file_path.string());
    }
    out << root.dump(2) << "\n";
}

} // namespace dequake::models

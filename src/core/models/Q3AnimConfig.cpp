#include "models/Q3AnimConfig.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <locale>
#include <sstream>

namespace dequake::models {

namespace {

// Канонический порядок анимаций Quake III Arena + Team Arena (bg_public.h)
constexpr std::array<std::string_view, 31> kQ3AnimNames = {
    "BOTH_DEATH1",
    "BOTH_DEAD1",
    "BOTH_DEATH2",
    "BOTH_DEAD2",
    "BOTH_DEATH3",
    "BOTH_DEAD3",

    "TORSO_GESTURE",     // 6
    "TORSO_ATTACK",      // 7
    "TORSO_ATTACK2",     // 8
    "TORSO_DROP",        // 9
    "TORSO_RAISE",       // 10
    "TORSO_STAND",       // 11
    "TORSO_STAND2",      // 12

    "LEGS_WALKCR",       // 13
    "LEGS_WALK",         // 14
    "LEGS_RUN",          // 15
    "LEGS_BACK",         // 16
    "LEGS_SWIM",         // 17
    "LEGS_JUMP",         // 18
    "LEGS_LAND",         // 19
    "LEGS_JUMPB",        // 20
    "LEGS_LANDB",        // 21
    "LEGS_IDLE",         // 22
    "LEGS_IDLECR",       // 23
    "LEGS_TURN",         // 24

    "TORSO_GETFLAG",     // 25 (Team Arena)
    "TORSO_GUARDBASE",   // 26
    "TORSO_PATROL",      // 27
    "TORSO_FOLLOWME",    // 28
    "TORSO_AFFIRMATIVE", // 29
    "TORSO_NEGATIVE"     // 30
};

constexpr std::size_t kIdxBothEnd      = 6;
constexpr std::size_t kIdxTorsoGesture = 6;
constexpr std::size_t kIdxLegsWalkCr   = 13;
constexpr std::size_t kIdxTorsoGetFlag = 25;

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::transform(sv.begin(), sv.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

} // namespace

Q3ModelPart Q3AnimConfig::DetectPartFromPath(std::string_view md3_virtual_path) noexcept {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(md3_virtual_path);
    const std::size_t slash = norm.rfind('/');
    const std::string_view file = (slash == std::string::npos)
        ? std::string_view(norm)
        : std::string_view(norm).substr(slash + 1);

    if (file == "lower.md3" || file.starts_with("lower_")) return Q3ModelPart::Lower;
    if (file == "upper.md3" || file.starts_with("upper_")) return Q3ModelPart::Upper;
    if (file == "head.md3"  || file.starts_with("head_"))  return Q3ModelPart::Head;
    return Q3ModelPart::Other;
}

Q3AnimConfig Q3AnimConfig::Parse(std::string_view text, std::string source_virtual_path) {
    Q3AnimConfig cfg;
    cfg.source_virtual_path = std::move(source_virtual_path);

    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::size_t len = (nl == std::string_view::npos) ? (text.size() - pos) : (nl - pos);
        std::string_view line = text.substr(pos, len);

        if (const std::size_t comment = line.find("//"); comment != std::string_view::npos) {
            line = line.substr(0, comment);
        }
        line = TrimAscii(line);

        if (!line.empty()) {
            std::istringstream iss{ std::string(line) };
            iss.imbue(std::locale::classic());

            std::string first_tok;
            if (iss >> first_tok) {
                const std::string key = ToLowerAscii(first_tok);
                if (key == "sex") {
                    iss >> cfg.sex;
                } else if (key == "footsteps") {
                    iss >> cfg.footsteps;
                } else if (key == "headoffset") {
                    iss >> cfg.head_offset.x >> cfg.head_offset.y >> cfg.head_offset.z;
                } else if (std::isdigit(static_cast<unsigned char>(first_tok[0]))) {
                    std::istringstream row_ss{ std::string(line) };
                    row_ss.imbue(std::locale::classic());

                    int first_frame = 0;
                    int num_frames = 0;
                    int looping_frames = 0;
                    int fps = 20;
                    if (row_ss >> first_frame >> num_frames >> looping_frames >> fps) {
                        const std::size_t idx = cfg.entries.size();
                        Q3AnimEntry entry;
                        entry.name = (idx < kQ3AnimNames.size())
                            ? std::string(kQ3AnimNames[idx])
                            : ("ANIM_" + std::to_string(idx));
                        entry.first_frame = first_frame;
                        entry.num_frames = num_frames;
                        entry.looping_frames = looping_frames;
                        entry.fps = (fps > 0) ? fps : 20;
                        cfg.entries.push_back(std::move(entry));
                    }
                }
            }
        }

        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }

    // В Quake III номера кадров LEGS_* в animation.cfg идут со смещением после кадров TORSO_*,
    // тогда как внутри lower.md3 кадры TORSO_* отсутствуют (см. CG_ParseAnimationFile в ioquake3)
    if (cfg.entries.size() > kIdxLegsWalkCr) {
        const int skip = cfg.entries[kIdxLegsWalkCr].first_frame - cfg.entries[kIdxTorsoGesture].first_frame;
        if (skip > 0) {
            const std::size_t legs_end = std::min(cfg.entries.size(), kIdxTorsoGetFlag);
            for (std::size_t i = kIdxLegsWalkCr; i < legs_end; ++i) {
                cfg.entries[i].first_frame -= skip;
            }
        }
    }

    return cfg;
}

std::optional<Q3AnimConfig> Q3AnimConfig::LoadForModel(
    const vfs::VirtualFileSystem& vfs,
    std::string_view md3_virtual_path) {
    const std::string norm = vfs::VirtualFileSystem::NormalizePath(md3_virtual_path);
    const std::size_t slash = norm.rfind('/');
    const std::string cfg_path = (slash == std::string::npos)
        ? std::string("animation.cfg")
        : (norm.substr(0, slash + 1) + "animation.cfg");

    const auto text = vfs.ReadText(cfg_path);
    if (!text) {
        return std::nullopt;
    }
    return Parse(*text, cfg_path);
}

std::vector<AnimationClip> Q3AnimConfig::BuildClipsForPart(
    Q3ModelPart part,
    std::size_t total_frames) const {
    std::vector<AnimationClip> clips;
    if (total_frames == 0 || (part != Q3ModelPart::Lower && part != Q3ModelPart::Upper)) {
        return clips;
    }

    auto belongs_to_part = [part](std::size_t idx) noexcept -> bool {
        if (idx < kIdxBothEnd) {
            return true; // BOTH_* есть и в lower.md3, и в upper.md3
        }
        if (part == Q3ModelPart::Lower) {
            return idx >= kIdxLegsWalkCr && idx < kIdxTorsoGetFlag;
        }
        // Upper: TORSO_* (6..12) и Team Arena TORSO_* (25..30)
        return (idx >= kIdxTorsoGesture && idx < kIdxLegsWalkCr) || idx >= kIdxTorsoGetFlag;
    };

    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (!belongs_to_part(i)) {
            continue;
        }
        const auto& e = entries[i];
        if (e.first_frame < 0 || e.num_frames <= 0) {
            continue;
        }
        const auto first = static_cast<std::size_t>(e.first_frame);
        if (first >= total_frames) {
            continue;
        }

        const auto count = static_cast<std::uint32_t>(
            std::min<std::size_t>(static_cast<std::size_t>(e.num_frames), total_frames - first));
        const auto loop = std::min<std::uint32_t>(
            static_cast<std::uint32_t>(std::max(0, e.looping_frames)), count);

        AnimationClip clip;
        clip.name = e.name;
        clip.kind = AnimationKind::VertexMorph;
        clip.start_frame = static_cast<std::uint32_t>(first);
        clip.frame_count = count;
        clip.looping_frames = loop;
        clip.ticks_per_second = static_cast<double>(e.fps);
        clip.duration_ticks = static_cast<double>(count);
        clips.push_back(std::move(clip));
    }

    return clips;
}

} // namespace dequake::models
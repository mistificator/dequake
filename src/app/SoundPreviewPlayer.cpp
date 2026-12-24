#include "SoundPreviewPlayer.hpp"
#include "util/PathUtil.hpp"
#include "util/StringUtil.hpp"

#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace dequake::app {

namespace {

std::uint16_t ReadU16LE(const std::byte* p) noexcept {
    std::uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

std::uint32_t ReadU32LE(const std::byte* p) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

} // namespace

SoundPreviewPlayer::~SoundPreviewPlayer() {
    Stop();
}

std::optional<WavFormatInfo> SoundPreviewPlayer::InspectWav(std::span<const std::byte> data) noexcept {
    if (data.size() < 44U) {
        return std::nullopt;
    }
    if (std::memcmp(data.data(), "RIFF", 4) != 0 ||
        std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        return std::nullopt;
    }

    WavFormatInfo info;
    bool has_fmt = false;
    bool has_data = false;
    std::uint32_t byte_rate = 0;

    std::size_t ofs = 12U;
    while (ofs + 8U <= data.size()) {
        const char* id = reinterpret_cast<const char*>(data.data() + ofs);
        const std::uint32_t chunk_size = ReadU32LE(data.data() + ofs + 4U);
        ofs += 8U;
        if (ofs + chunk_size > data.size()) {
            break;
        }

        if (std::memcmp(id, "fmt ", 4) == 0 && chunk_size >= 16U) {
            info.audio_format = ReadU16LE(data.data() + ofs);
            info.channels = ReadU16LE(data.data() + ofs + 2U);
            info.sample_rate = ReadU32LE(data.data() + ofs + 4U);
            byte_rate = ReadU32LE(data.data() + ofs + 8U);
            info.bits_per_sample = ReadU16LE(data.data() + ofs + 14U);
            has_fmt = true;
        } else if (std::memcmp(id, "data", 4) == 0) {
            info.data_bytes = chunk_size;
            has_data = true;
        }

        ofs += chunk_size + (chunk_size & 1U);
        if (has_fmt && has_data) {
            break;
        }
    }

    if (!has_fmt) {
        return std::nullopt;
    }
    if (byte_rate == 0 && info.sample_rate > 0 && info.channels > 0 && info.bits_per_sample > 0) {
        byte_rate = info.sample_rate * info.channels * (info.bits_per_sample / 8U);
    }
    if (byte_rate > 0 && info.data_bytes > 0) {
        info.duration_sec = static_cast<double>(info.data_bytes) / static_cast<double>(byte_rate);
    }
    return info;
}

std::string SoundPreviewPlayer::ResolveSoundInVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view sound_path_or_vpath) {
    const std::string norm = util::NormalizeVirtualPath(sound_path_or_vpath);
    if (norm.empty()) {
        return {};
    }
    if (vfs.Exists(norm)) {
        return norm;
    }

    const std::string with_sound = norm.starts_with("sound/") ? norm : ("sound/" + norm);
    if (vfs.Exists(with_sound)) {
        return with_sound;
    }

    // Ищем с любым префиксом смонтированного источника (q2classic/, q3/, rtcw/, q4/)
    const std::string suffix = "/" + with_sound;
    for (const auto ext : { std::string_view(".wav"), std::string_view(".ogg") }) {
        for (const auto& entry : vfs.FindByExtension(ext)) {
            if (entry.virtual_path == with_sound || entry.virtual_path.ends_with(suffix)) {
                return entry.virtual_path;
            }
        }
    }
    return {};
}

bool SoundPreviewPlayer::PlayFromVfs(
    const vfs::VirtualFileSystem& vfs,
    std::string_view sound_path_or_vpath,
    std::string* out_error) {
    const std::string resolved = ResolveSoundInVfs(vfs, sound_path_or_vpath);
    if (resolved.empty()) {
        if (out_error) {
            *out_error = "Sound not found in VFS: " + std::string(sound_path_or_vpath);
        }
        return false;
    }

    const std::string lower = util::ToLowerAscii(resolved);
    if (!lower.ends_with(".wav")) {
        if (out_error) {
            *out_error = "Built-in preview supports .wav files (Quake II native format); selected: " + resolved;
        }
        return false;
    }

    auto bytes = vfs.ReadBytes(resolved);
    if (!bytes || bytes->empty()) {
        if (out_error) {
            *out_error = "Failed to read sound bytes from VFS: " + resolved;
        }
        return false;
    }

    last_played_path_ = resolved;
    return PlayWavBytes(std::move(*bytes), out_error);
}

bool SoundPreviewPlayer::PlayWavBytes(std::vector<std::byte> wav_bytes, std::string* out_error) {
    Stop();
    if (wav_bytes.size() < 44U) {
        if (out_error) *out_error = "Invalid or truncated WAV buffer.";
        return false;
    }

    active_buffer_ = std::move(wav_bytes);

#ifdef _WIN32
    const BOOL ok = ::PlaySoundA(
        reinterpret_cast<LPCSTR>(active_buffer_.data()),
        nullptr,
        SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    if (!ok) {
        active_buffer_.clear();
        if (out_error) {
            *out_error = "Windows PlaySound failed (unsupported WAV codec or no audio device).";
        }
        return false;
    }
    return true;
#else
    if (out_error) {
        *out_error = "In-memory WAV preview is currently implemented for Windows.";
    }
    return false;
#endif
}

void SoundPreviewPlayer::Stop() noexcept {
#ifdef _WIN32
    ::PlaySoundA(nullptr, nullptr, 0);
#endif
    active_buffer_.clear();
}

} // namespace dequake::app
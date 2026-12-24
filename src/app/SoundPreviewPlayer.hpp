#pragma once

#include "vfs/VirtualFileSystem.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dequake::app {

struct WavFormatInfo {
    std::uint16_t audio_format = 0; // 1 = PCM
    std::uint16_t channels = 0;
    std::uint32_t sample_rate = 0;
    std::uint16_t bits_per_sample = 0;
    std::uint32_t data_bytes = 0;
    double duration_sec = 0.0;
};

class SoundPreviewPlayer {
public:
    SoundPreviewPlayer() = default;
    ~SoundPreviewPlayer();

    SoundPreviewPlayer(const SoundPreviewPlayer&) = delete;
    SoundPreviewPlayer& operator=(const SoundPreviewPlayer&) = delete;

    // Разбирает RIFF/WAVE-заголовок без декодирования аудиоданных
    static std::optional<WavFormatInfo> InspectWav(std::span<const std::byte> data) noexcept;

    // Ищет звук по игровому пути ("misc/talk1.wav" -> "sound/misc/talk1.wav" или прямому VFS-пути)
    static std::string ResolveSoundInVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view sound_path_or_vpath);

    // Воспроизводит .wav напрямую из памяти VFS; при ошибке заполняет out_error
    bool PlayFromVfs(
        const vfs::VirtualFileSystem& vfs,
        std::string_view sound_path_or_vpath,
        std::string* out_error = nullptr);

    bool PlayWavBytes(std::vector<std::byte> wav_bytes, std::string* out_error = nullptr);
    void Stop() noexcept;

    const std::string& LastPlayedPath() const noexcept { return last_played_path_; }

private:
    std::vector<std::byte> active_buffer_;
    std::string last_played_path_;
};

} // namespace dequake::app
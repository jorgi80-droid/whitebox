#pragma once

// Pure, platform-independent audio I/O decisions, split out of the
// WASAPI backend and config so they can be unit-tested without a
// Windows SDK or a real device (WB-013/WB-015).

#include <cstdint>
#include <string_view>

#include "core/audio_format.h"

namespace wb {

// Stable device identity: FNV-1a 64 over the UTF-16 code units of the
// OS device id string. Unlike std::hash, the result is identical
// across builds, compilers, and runs, so a saved device choice
// survives an update. Never returns 0 (0 means "no device").
inline constexpr uint64_t stable_audio_device_id(std::u16string_view device_id) {
  uint64_t hash = 14695981039346656037ull;
  for (char16_t unit : device_id) {
    hash ^= (uint64_t)(unit & 0xFFu);
    hash *= 1099511628211ull;
    hash ^= (uint64_t)(unit >> 8u);
    hash *= 1099511628211ull;
  }
  return hash == 0 ? 1 : hash;
}

// What a WAVEFORMATEXTENSIBLE actually describes. The SubFormat GUID
// alone cannot distinguish I16/I24/I24_X8/I32 (all PCM), so the
// container and valid bit depths decide.
struct WaveFormatDesc {
  bool is_float = false;
  bool is_pcm = false;
  uint16_t bits_per_sample = 0;        // container size
  uint16_t valid_bits_per_sample = 0;  // 0 means "same as container"
  uint16_t channels = 0;
  uint32_t sample_rate = 0;
};

inline constexpr AudioFormat audio_format_from_wave_desc(const WaveFormatDesc& desc) {
  uint16_t valid = desc.valid_bits_per_sample == 0 ? desc.bits_per_sample : desc.valid_bits_per_sample;
  if (desc.is_float) {
    return desc.bits_per_sample == 32 ? AudioFormat::F32 : AudioFormat::Unknown;
  }
  if (!desc.is_pcm)
    return AudioFormat::Unknown;
  if (desc.bits_per_sample == 16 && valid == 16)
    return AudioFormat::I16;
  if (desc.bits_per_sample == 24 && valid == 24)
    return AudioFormat::I24;
  if (desc.bits_per_sample == 32 && valid == 24)
    return AudioFormat::I24_X8;
  if (desc.bits_per_sample == 32 && valid == 32)
    return AudioFormat::I32;
  return AudioFormat::Unknown;
}

// Channel mask for the first `channels` speakers. 0 channels or more
// than a 32-bit mask can describe yields 0 (invalid).
inline constexpr uint32_t channel_mask_for_count(uint32_t channels) {
  if (channels == 0 || channels > 32)
    return 0;
  if (channels == 32)
    return 0xFFFFFFFFu;
  return (1u << channels) - 1u;
}

// Round a buffer size UP to the device alignment (never down: below
// the device minimum the stream fails to start). Alignment 0 or 1
// means "no constraint" and must never divide by zero.
inline constexpr uint32_t align_buffer_size_up(uint32_t size, uint32_t alignment) {
  if (alignment <= 1)
    return size;
  uint32_t rem = size % alignment;
  if (rem == 0)
    return size;
  return size + (alignment - rem);
}

// Next selectable buffer size above `current`, always aligned.
inline constexpr uint32_t next_buffer_size(uint32_t current, uint32_t alignment) {
  if (alignment <= 1)
    return current + 1;
  return align_buffer_size_up(current + 1, alignment);
}

inline constexpr bool is_supported_sample_rate_value(uint32_t value) {
  return value == 44100 || value == 48000 || value == 88200 || value == 96000 || value == 176400 || value == 192000;
}

// Settings persistence names for the formats the UI can select.
inline constexpr const char* audio_format_settings_name(AudioFormat format) {
  switch (format) {
    case AudioFormat::I16: return "i16";
    case AudioFormat::I24: return "i24";
    case AudioFormat::I24_X8: return "i24_x8";
    case AudioFormat::I32: return "i32";
    case AudioFormat::F32: return "f32";
    default: return "unknown";
  }
}

inline constexpr AudioFormat audio_format_from_settings_name(std::string_view name) {
  if (name == "i16")
    return AudioFormat::I16;
  if (name == "i24")
    return AudioFormat::I24;
  if (name == "i24_x8")
    return AudioFormat::I24_X8;
  if (name == "i32")
    return AudioFormat::I32;
  if (name == "f32")
    return AudioFormat::F32;
  return AudioFormat::Unknown;
}

}  // namespace wb

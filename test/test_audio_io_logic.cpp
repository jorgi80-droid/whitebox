#include "catch_amalgamated.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

#include "core/audio_buffer.h"
#include "engine/audio_io_logic.h"

using namespace wb;

TEST_CASE("stable device id is deterministic and nonzero", "[audio_io]") {
  REQUIRE(stable_audio_device_id(u"{0.0.0.00000000}.{abc}") == stable_audio_device_id(u"{0.0.0.00000000}.{abc}"));
  REQUIRE(stable_audio_device_id(u"") != 0);
  REQUIRE(stable_audio_device_id(u"device-a") != stable_audio_device_id(u"device-b"));
  // FNV-1a over UTF-16 units: value pinned so a refactor cannot
  // silently change every saved device choice again.
  REQUIRE(stable_audio_device_id(u"a") == 0x89be207b544f1e4ull);
}

TEST_CASE("wave format detection uses container and valid bits", "[audio_io]") {
  // All of these share the PCM SubFormat GUID; only bit depths
  // distinguish them (the old GUID-only detection picked the last).
  REQUIRE(audio_format_from_wave_desc({ false, true, 16, 16, 2, 48000 }) == AudioFormat::I16);
  REQUIRE(audio_format_from_wave_desc({ false, true, 24, 24, 2, 48000 }) == AudioFormat::I24);
  REQUIRE(audio_format_from_wave_desc({ false, true, 32, 24, 2, 48000 }) == AudioFormat::I24_X8);
  REQUIRE(audio_format_from_wave_desc({ false, true, 32, 32, 2, 48000 }) == AudioFormat::I32);
  REQUIRE(audio_format_from_wave_desc({ false, true, 32, 0, 2, 48000 }) == AudioFormat::I32);
  REQUIRE(audio_format_from_wave_desc({ true, false, 32, 32, 2, 48000 }) == AudioFormat::F32);
  REQUIRE(audio_format_from_wave_desc({ true, false, 64, 64, 2, 48000 }) == AudioFormat::Unknown);
  REQUIRE(audio_format_from_wave_desc({ false, false, 16, 16, 2, 48000 }) == AudioFormat::Unknown);
  REQUIRE(audio_format_from_wave_desc({ false, true, 20, 20, 2, 48000 }) == AudioFormat::Unknown);
}

TEST_CASE("channel mask matches channel count", "[audio_io]") {
  REQUIRE(channel_mask_for_count(0) == 0);
  REQUIRE(channel_mask_for_count(1) == 0b1u);
  REQUIRE(channel_mask_for_count(2) == 0b11u);
  REQUIRE(channel_mask_for_count(8) == 0xFFu);
  REQUIRE(channel_mask_for_count(32) == 0xFFFFFFFFu);
  REQUIRE(channel_mask_for_count(33) == 0);
}

TEST_CASE("buffer alignment rounds up and never divides by zero", "[audio_io]") {
  REQUIRE(align_buffer_size_up(512, 0) == 512);
  REQUIRE(align_buffer_size_up(512, 1) == 512);
  REQUIRE(align_buffer_size_up(512, 32) == 512);
  REQUIRE(align_buffer_size_up(500, 32) == 512);
  REQUIRE(align_buffer_size_up(129, 32) == 160);
  REQUIRE(next_buffer_size(512, 32) == 544);
  REQUIRE(next_buffer_size(500, 32) == 512);
  REQUIRE(next_buffer_size(512, 0) == 513);
  // The selectable list is strictly increasing and always aligned.
  uint32_t size = align_buffer_size_up(100, 32);
  for (int i = 0; i < 20; i++) {
    REQUIRE(size % 32 == 0);
    uint32_t next = next_buffer_size(size, 32);
    REQUIRE(next > size);
    size = next;
  }
}

TEST_CASE("settings format names round-trip", "[audio_io]") {
  for (AudioFormat format :
       { AudioFormat::I16, AudioFormat::I24, AudioFormat::I24_X8, AudioFormat::I32, AudioFormat::F32 }) {
    REQUIRE(audio_format_from_settings_name(audio_format_settings_name(format)) == format);
  }
  REQUIRE(audio_format_from_settings_name("garbage") == AudioFormat::Unknown);
  REQUIRE(is_supported_sample_rate_value(48000));
  REQUIRE(!is_supported_sample_rate_value(22050));
}

TEST_CASE("non-float input formats deinterleave to float", "[audio_io]") {
  AudioBuffer<float> buffer(2, 2);

  int16_t i16[] = { 16384, -16384, 32767, -32768 };
  buffer.deinterleave_samples_from(i16, 0, 2, AudioFormat::I16);
  REQUIRE(buffer.get_read_pointer(0)[0] == Catch::Approx(0.5f));
  REQUIRE(buffer.get_read_pointer(1)[0] == Catch::Approx(-0.5f));
  REQUIRE(buffer.get_read_pointer(0)[1] == Catch::Approx(32767.0f / 32768.0f));
  REQUIRE(buffer.get_read_pointer(1)[1] == Catch::Approx(-1.0f));

  // 24-bit packed, stereo: +0.5, -1.0
  std::byte i24[] = { std::byte(0x00), std::byte(0x00), std::byte(0x40),
                      std::byte(0x00), std::byte(0x00), std::byte(0x80),
                      std::byte(0x00), std::byte(0x00), std::byte(0x00),
                      std::byte(0x00), std::byte(0x00), std::byte(0x00) };
  buffer.deinterleave_samples_from(i24, 0, 2, AudioFormat::I24);
  REQUIRE(buffer.get_read_pointer(0)[0] == Catch::Approx(0.5f));
  REQUIRE(buffer.get_read_pointer(1)[0] == Catch::Approx(-1.0f));

  // 24 valid bits left-justified in a 32-bit container.
  int32_t i24x8[] = { 0x40000000, (int32_t)0x80000000u, 0, 0 };
  buffer.deinterleave_samples_from(i24x8, 0, 2, AudioFormat::I24_X8);
  REQUIRE(buffer.get_read_pointer(0)[0] == Catch::Approx(0.5f));
  REQUIRE(buffer.get_read_pointer(1)[0] == Catch::Approx(-1.0f));

  int32_t i32[] = { 1073741824, -1073741824, 0, 0 };
  buffer.deinterleave_samples_from(i32, 0, 2, AudioFormat::I32);
  REQUIRE(buffer.get_read_pointer(0)[0] == Catch::Approx(0.5f));
  REQUIRE(buffer.get_read_pointer(1)[0] == Catch::Approx(-0.5f));

  // Unknown format is silence, not garbage or an assert.
  buffer.deinterleave_samples_from(i32, 0, 2, AudioFormat::Unknown);
  REQUIRE(buffer.get_read_pointer(0)[0] == 0.0f);
  REQUIRE(buffer.get_read_pointer(1)[0] == 0.0f);
}

TEST_CASE("24-bit interleave writes each channel at its own offset", "[audio_io]") {
  AudioBuffer<float> buffer(1, 2);
  buffer.set_sample(0, 0, 0.5f);
  buffer.set_sample(1, 0, -1.0f);
  std::byte out[6] = {};
  buffer.interleave_samples_to(out, 0, 1, AudioFormat::I24);
  REQUIRE(out[2] == std::byte(0x3F));   // left ~ +0.5
  REQUIRE(out[5] == std::byte(0x80));   // right -1.0, not overwritten
}

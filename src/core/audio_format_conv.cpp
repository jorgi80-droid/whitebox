#include "audio_format_conv.h"

namespace wb {

void convert_f32_to_interleaved_i16(
    int16_t* dst,
    const float* const* src,
    size_t src_offset,
    size_t num_samples,
    uint32_t num_channels) {
  static constexpr float min_val = -(float)std::numeric_limits<int16_t>::min();
  static constexpr float max_val = (float)std::numeric_limits<int16_t>::max();
  for (uint32_t c = 0; c < num_channels; c++) {
    const float* src_channel = src[c] + src_offset;
    for (size_t i = 0; i < num_samples; i++) {
      float src_sample = src_channel[i];
      dst[i * num_channels + c] = (int16_t)(src_sample > 0.0f ? src_sample * max_val : src_sample * min_val);
    }
  }
}

void convert_f32_to_interleaved_i24(
    std::byte* dst,
    const float* const* src,
    size_t src_offset,
    size_t num_samples,
    uint32_t num_channels) {
  static constexpr float min_val = 8388608.0f;
  static constexpr float max_val = 8388607.0f;
  for (uint32_t c = 0; c < num_channels; c++) {
    const float* src_channel = src[c] + src_offset;
    for (size_t j = 0; j < num_samples; j++) {
      float src_sample = src_channel[j];
      if (src_sample > 1.0f) src_sample = 1.0f;
      if (src_sample < -1.0f) src_sample = -1.0f;
      int32_t converted = src_sample > 0.0f ? (int32_t)(src_sample * max_val) : (int32_t)(src_sample * min_val);
      size_t i = (j * num_channels + c) * 3;
      dst[i + 0] = std::byte(converted);
      dst[i + 1] = std::byte(converted >> 8u);
      dst[i + 2] = std::byte(converted >> 16u);
    }
  }
}

void convert_f32_to_interleaved_i24_x8(
    int32_t* dst,
    const float* const* src,
    size_t src_offset,
    size_t num_samples,
    uint32_t num_channels) {
  static constexpr float min_val = 8388608.0f;
  static constexpr float max_val = 8388607.0f;
  for (uint32_t c = 0; c < num_channels; c++) {
    const float* src_channel = src[c] + src_offset;
    for (size_t i = 0; i < num_samples; i++) {
      float src_sample = src_channel[i];
      int32_t converted = src_sample > 0.0f ? (int32_t)(src_sample * max_val) : (int32_t)(src_sample * min_val);
      dst[i * num_channels + c] = (int32_t)((uint32_t)converted << 8u);  // left-justified in container
    }
  }
}

void convert_f32_to_interleaved_i32(
    int32_t* dst,
    const float* const* src,
    size_t src_offset,
    size_t num_samples,
    uint32_t num_channels) {
  static constexpr double min_val = -(double)std::numeric_limits<int32_t>::min();
  static constexpr double max_val = (double)std::numeric_limits<int32_t>::max();
  for (uint32_t c = 0; c < num_channels; c++) {
    const float* src_channel = src[c] + src_offset;
    for (size_t i = 0; i < num_samples; i++) {
      float src_sample = src_channel[i];
      dst[i * num_channels + c] = (int32_t)(src_sample > 0.0f ? (double)src_sample * max_val : (double)src_sample * min_val);
    }
  }
}

void convert_to_interleaved_f32(
    float* dst,
    const float* const* src,
    size_t src_offset,
    size_t num_samples,
    uint32_t num_channels) {
  for (uint32_t c = 0; c < num_channels; c++) {
    const float* src_channel = src[c] + src_offset;
    for (size_t i = 0; i < num_samples; i++) {
      dst[i * num_channels + c] = src_channel[i];
    }
  }
}

void convert_to_deinterleaved_f32(
    float* const* dst,
    const float* src,
    size_t dst_offset,
    size_t num_samples,
    uint32_t num_channels) {
  for (uint32_t c = 0; c < num_channels; c++) {
    float* dst_channel = dst[c] + dst_offset;
    for (size_t i = 0; i < num_samples; i++) {
      dst_channel[i] = src[i * num_channels + c];
    }
  }
}

void convert_interleaved_i16_to_deinterleaved_f32(
    float* const* dst, const int16_t* src, size_t dst_offset, size_t num_samples, uint32_t num_channels) {
  for (uint32_t c = 0; c < num_channels; c++)
    for (size_t i = 0; i < num_samples; i++)
      dst[c][dst_offset + i] = (float)src[i * num_channels + c] / 32768.0f;
}

void convert_interleaved_i24_to_deinterleaved_f32(
    float* const* dst, const std::byte* src, size_t dst_offset, size_t num_samples, uint32_t num_channels) {
  for (uint32_t c = 0; c < num_channels; c++) {
    for (size_t i = 0; i < num_samples; i++) {
      size_t j = (i * num_channels + c) * 3;
      int32_t v = (int32_t)(uint8_t)src[j] | ((int32_t)(uint8_t)src[j + 1] << 8) | ((int32_t)(uint8_t)src[j + 2] << 16);
      if (v & 0x800000) v |= (int32_t)0xFF000000u;
      dst[c][dst_offset + i] = (float)v / 8388608.0f;
    }
  }
}

void convert_interleaved_i24_x8_to_deinterleaved_f32(
    float* const* dst, const int32_t* src, size_t dst_offset, size_t num_samples, uint32_t num_channels) {
  // WAVEFORMATEXTENSIBLE valid bits are left-justified in the
  // container, so an arithmetic shift recovers the 24-bit value.
  for (uint32_t c = 0; c < num_channels; c++)
    for (size_t i = 0; i < num_samples; i++)
      dst[c][dst_offset + i] = (float)(src[i * num_channels + c] >> 8) / 8388608.0f;
}

void convert_interleaved_i32_to_deinterleaved_f32(
    float* const* dst, const int32_t* src, size_t dst_offset, size_t num_samples, uint32_t num_channels) {
  for (uint32_t c = 0; c < num_channels; c++)
    for (size_t i = 0; i < num_samples; i++)
      dst[c][dst_offset + i] = (float)((double)src[i * num_channels + c] / 2147483648.0);
}

}  // namespace wb

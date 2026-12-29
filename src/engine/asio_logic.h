#pragma once

// Pure, platform-independent ASIO host decisions, split out of the
// Windows backend so they can be unit-tested without a driver
// (WB-018). The numeric sample-type values and the driver registry
// layout are the public ASIO host ABI; no Steinberg SDK code or
// headers are used anywhere in Whitebox.

#include <cstdint>
#include <cstring>
#include <string_view>

namespace wb {

// ASIO sample type ids (host ABI values).
enum AsioSampleType : int32_t {
  AsioInt16LSB = 0,
  AsioInt24LSB = 1,
  AsioInt32LSB = 2,
  AsioFloat32LSB = 3,
  AsioFloat64LSB = 4,
  AsioInt32LSB16 = 5,
  AsioInt32LSB18 = 6,
  AsioInt32LSB20 = 7,
  AsioInt32LSB24 = 8,
  AsioInt16MSB = 16,
  AsioInt24MSB = 17,
  AsioInt32MSB = 18,
  AsioFloat32MSB = 19,
  AsioFloat64MSB = 20,
  AsioInt32MSB16 = 21,
  AsioInt32MSB18 = 22,
  AsioInt32MSB20 = 23,
  AsioInt32MSB24 = 24,
};

inline constexpr uint32_t asio_sample_type_size(int32_t type) {
  switch (type) {
    case AsioInt16LSB:
    case AsioInt16MSB: return 2;
    case AsioInt24LSB:
    case AsioInt24MSB: return 3;
    case AsioInt32LSB:
    case AsioInt32MSB:
    case AsioFloat32LSB:
    case AsioFloat32MSB:
    case AsioInt32LSB16:
    case AsioInt32LSB18:
    case AsioInt32LSB20:
    case AsioInt32LSB24:
    case AsioInt32MSB16:
    case AsioInt32MSB18:
    case AsioInt32MSB20:
    case AsioInt32MSB24: return 4;
    case AsioFloat64LSB:
    case AsioFloat64MSB: return 8;
    default: return 0;
  }
}

inline constexpr bool asio_sample_type_supported(int32_t type) {
  return asio_sample_type_size(type) != 0;
}

namespace asio_detail {
inline uint32_t load_u32(const uint8_t* p, bool msb) {
  if (msb)
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline void store_u32(uint8_t* p, uint32_t v, bool msb) {
  if (msb) {
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
  } else {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
  }
}
inline float clamp_unit(float v) {
  if (!(v == v))  // NaN must never reach the driver
    return 0.0f;
  return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
}
}  // namespace asio_detail

// One sample from a driver buffer (planar, non-interleaved) to float.
// Unsupported types read as silence, never as garbage.
inline float asio_sample_to_float(const void* src, int32_t type, uint32_t index) {
  uint32_t size = asio_sample_type_size(type);
  if (!src || size == 0)
    return 0.0f;
  const uint8_t* p = static_cast<const uint8_t*>(src) + (size_t)index * size;
  bool msb = type >= AsioInt16MSB;
  switch (type) {
    case AsioInt16LSB:
    case AsioInt16MSB: {
      uint32_t raw = msb ? (uint32_t(p[0]) << 8) | p[1] : uint32_t(p[0]) | (uint32_t(p[1]) << 8);
      return float(int16_t(raw)) * (1.0f / 32768.0f);
    }
    case AsioInt24LSB:
    case AsioInt24MSB: {
      uint32_t raw = msb ? (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]
                         : uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16);
      int32_t value = int32_t(raw << 8) >> 8;  // sign-extend 24 bits
      return float(value) * (1.0f / 8388608.0f);
    }
    case AsioFloat32LSB:
    case AsioFloat32MSB: {
      uint32_t raw = asio_detail::load_u32(p, msb);
      float value;
      std::memcpy(&value, &raw, sizeof(value));
      return asio_detail::clamp_unit(value);
    }
    case AsioFloat64LSB:
    case AsioFloat64MSB: {
      uint64_t raw = 0;
      for (int i = 0; i < 8; i++)
        raw |= uint64_t(p[msb ? 7 - i : i]) << (8 * i);
      double value;
      std::memcpy(&value, &raw, sizeof(value));
      return asio_detail::clamp_unit(float(value));
    }
    default: {
      // Int32 containers, including the 16/18/20/24-valid-bit
      // variants, carry left-justified data.
      int32_t value = int32_t(asio_detail::load_u32(p, msb));
      return float(double(value) * (1.0 / 2147483648.0));
    }
  }
}

inline void asio_float_to_sample(void* dst, int32_t type, uint32_t index, float sample) {
  uint32_t size = asio_sample_type_size(type);
  if (!dst || size == 0)
    return;
  uint8_t* p = static_cast<uint8_t*>(dst) + (size_t)index * size;
  bool msb = type >= AsioInt16MSB;
  float v = asio_detail::clamp_unit(sample);
  switch (type) {
    case AsioInt16LSB:
    case AsioInt16MSB: {
      int32_t value = int32_t(v * 32767.0f);
      uint32_t raw = uint32_t(uint16_t(value));
      p[0] = uint8_t(msb ? raw >> 8 : raw);
      p[1] = uint8_t(msb ? raw : raw >> 8);
      return;
    }
    case AsioInt24LSB:
    case AsioInt24MSB: {
      int32_t value = int32_t(v * 8388607.0f);
      uint32_t raw = uint32_t(value) & 0xFFFFFFu;
      if (msb) {
        p[0] = uint8_t(raw >> 16);
        p[1] = uint8_t(raw >> 8);
        p[2] = uint8_t(raw);
      } else {
        p[0] = uint8_t(raw);
        p[1] = uint8_t(raw >> 8);
        p[2] = uint8_t(raw >> 16);
      }
      return;
    }
    case AsioFloat32LSB:
    case AsioFloat32MSB: {
      uint32_t raw;
      std::memcpy(&raw, &v, sizeof(raw));
      asio_detail::store_u32(p, raw, msb);
      return;
    }
    case AsioFloat64LSB:
    case AsioFloat64MSB: {
      double d = double(v);
      uint64_t raw;
      std::memcpy(&raw, &d, sizeof(raw));
      for (int i = 0; i < 8; i++)
        p[msb ? 7 - i : i] = uint8_t(raw >> (8 * i));
      return;
    }
    default: {
      int64_t value = int64_t(double(v) * 2147483647.0);
      asio_detail::store_u32(p, uint32_t(int32_t(value)), msb);
      return;
    }
  }
}

// Buffer-size rules from getBufferSize: granularity -1 means powers
// of two only, 0 means the preferred size only, >0 means steps of
// that many frames between min and max.
inline constexpr bool asio_buffer_size_valid(
    uint32_t size, uint32_t min_size, uint32_t max_size, uint32_t preferred, int32_t granularity) {
  if (size == 0 || min_size == 0 || max_size < min_size)
    return false;
  if (size < min_size || size > max_size)
    return false;
  if (granularity == 0)
    return size == preferred;
  if (granularity < 0)
    return (size & (size - 1)) == 0;
  return ((size - min_size) % uint32_t(granularity)) == 0;
}

// Snap a user choice to a size the driver accepts, rounding UP so a
// stutter fix never silently shrinks the buffer below the request.
inline constexpr uint32_t asio_snap_buffer_size(
    uint32_t requested, uint32_t min_size, uint32_t max_size, uint32_t preferred, int32_t granularity) {
  if (min_size == 0 || max_size < min_size)
    return preferred != 0 ? preferred : requested;
  if (requested == 0)
    requested = preferred != 0 ? preferred : min_size;
  if (granularity == 0)
    return preferred >= min_size && preferred <= max_size ? preferred : min_size;
  uint32_t size = requested < min_size ? min_size : requested;
  if (granularity < 0) {
    uint32_t pow2 = 1;
    while (pow2 < size && pow2 < (1u << 30))
      pow2 <<= 1;
    size = pow2;
  } else if (granularity > 1) {
    uint32_t rem = (size - min_size) % uint32_t(granularity);
    if (rem != 0)
      size += uint32_t(granularity) - rem;
  }
  if (size > max_size) {
    // Largest valid size at or below max.
    size = max_size;
    if (granularity < 0) {
      uint32_t pow2 = 1;
      while ((pow2 << 1) <= size)
        pow2 <<= 1;
      size = pow2;
    } else if (granularity > 1) {
      size -= (size - min_size) % uint32_t(granularity);
    }
  }
  return size < min_size ? min_size : size;
}

// Registry CLSID strings look like {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}.
inline constexpr bool asio_clsid_string_valid(std::string_view s) {
  if (s.size() != 38 || s.front() != '{' || s.back() != '}')
    return false;
  for (size_t i = 1; i + 1 < s.size(); i++) {
    char c = s[i];
    bool dash = i == 9 || i == 14 || i == 19 || i == 24;
    if (dash) {
      if (c != '-')
        return false;
    } else {
      bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      if (!hex)
        return false;
    }
  }
  return true;
}

// Stable saved identity for a driver: FNV-1a over CLSID + name bytes,
// identical across builds (same rule as WASAPI device ids, WB-015).
inline constexpr uint64_t asio_driver_id(std::string_view name, std::string_view clsid) {
  uint64_t hash = 14695981039346656037ull;
  auto mix = [&hash](std::string_view text) {
    for (char c : text) {
      hash ^= uint64_t(uint8_t(c));
      hash *= 1099511628211ull;
    }
  };
  mix(clsid);
  hash ^= 0xFFu;
  hash *= 1099511628211ull;
  mix(name);
  return hash == 0 ? 1 : hash;
}

}  // namespace wb

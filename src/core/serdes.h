#pragma once

#include <msgpack.hpp>

#include <cmath>
#include <cstring>
#include <limits>

#include "fs.h"
#include "stream.h"

namespace wb {

template<typename Writer>
struct MsgpackWriter {
  msgpack::packer<Writer> pk_;

  MsgpackWriter(Writer& writer) : pk_(writer) {
  }

  template<typename T>
  inline void write_num(T value) {
    if constexpr (std::same_as<T, int8_t> || std::same_as<T, uint8_t>) {
      pk_.pack_int8(static_cast<int8_t>(value));
    } else if constexpr (std::same_as<T, int16_t> || std::same_as<T, uint16_t>) {
      pk_.pack_int16(static_cast<int16_t>(value));
    } else if constexpr (std::same_as<T, int32_t> || std::same_as<T, uint32_t>) {
      pk_.pack_int32(static_cast<int32_t>(value));
    } else if constexpr (std::same_as<T, int64_t> || std::same_as<T, uint64_t>) {
      pk_.pack_int64(static_cast<int64_t>(value));
    } else if constexpr (std::same_as<T, float>) {
      pk_.pack_float(static_cast<float>(value));
    } else if constexpr (std::same_as<T, double>) {
      pk_.pack_double(static_cast<double>(value));
    }
  }

  inline void write_str(std::string_view str) {
    pk_.pack_str(str.size());
    pk_.pack_str_body(str.data(), str.size());
  }

  inline void write_bool(bool b) {
    if (b) {
      pk_.pack_true();
    } else {
      pk_.pack_false();
    }
  }

  inline void write_map(uint32_t n) {
    pk_.pack_map(n);
  }

  inline void write_array(uint32_t n) {
    pk_.pack_array(n);
  }

  inline void write_kv_num(std::string_view key, auto value) {
    write_str(key);
    write_num(value);
  }

  inline void write_kv_str(std::string_view key, std::string_view value) {
    write_str(key);
    write_str(value);
  }

  inline void write_kv_bool(std::string_view key, bool b) {
    write_str(key);
    write_bool(b);
  }

  inline void write_kv_map(std::string_view key, uint32_t n) {
    write_str(key);
    write_map(n);
  }

  inline void write_kv_array(std::string_view key, uint32_t n) {
    write_str(key);
    write_array(n);
  }
};

struct MsgpackView {
  msgpack::object obj{};

  bool is_nil() const {
    return obj.type == msgpack::type::NIL;
  }

  bool is_num() const {
    // Explicit set: FLOAT32 (0x0a) sorts after FLOAT64 (0x04) in the
    // msgpack type enum, so a range check would exclude float32,
    // which is what the writer emits for velocity/gain.
    return obj.type == msgpack::type::POSITIVE_INTEGER ||
           obj.type == msgpack::type::NEGATIVE_INTEGER ||
           obj.type == msgpack::type::FLOAT32 ||
           obj.type == msgpack::type::FLOAT64;
  }

  bool is_str() const {
    return obj.type == msgpack::type::STR;
  }

  bool is_bool() const {
    return obj.type == msgpack::type::BOOLEAN;
  }

  bool is_map() const {
    return obj.type == msgpack::type::MAP;
  }

  bool is_array() const {
    return obj.type == msgpack::type::ARRAY;
  }

  // Safe numeric conversion for untrusted input: POSITIVE_INTEGER lives
  // in via.u64 and NEGATIVE_INTEGER in via.i64 (the old code had them
  // swapped, turning -5 into ~1.8e19 as double). Out-of-range and
  // non-finite values clamp to the target range instead of invoking
  // undefined behaviour in the cast.
  template<NumericalType T>
  T as_number(T default_value = T(0)) const {
    switch (obj.type) {
      case msgpack::type::BOOLEAN: return T(obj.via.boolean ? 1 : 0);
      case msgpack::type::POSITIVE_INTEGER: {
        uint64_t v = obj.via.u64;
        if constexpr (std::floating_point<T>) {
          return T(v);
        } else if constexpr (std::is_signed_v<T>) {
          constexpr uint64_t max_v = (uint64_t)std::numeric_limits<T>::max();
          return v > max_v ? std::numeric_limits<T>::max() : T(v);
        } else {
          constexpr uint64_t max_v = (uint64_t)std::numeric_limits<T>::max();
          return v > max_v ? std::numeric_limits<T>::max() : T(v);
        }
      }
      case msgpack::type::NEGATIVE_INTEGER: {
        int64_t v = obj.via.i64;
        if constexpr (std::floating_point<T>) {
          return T(v);
        } else if constexpr (std::is_signed_v<T>) {
          if (v < (int64_t)std::numeric_limits<T>::min())
            return std::numeric_limits<T>::min();
          if (v > (int64_t)std::numeric_limits<T>::max())
            return std::numeric_limits<T>::max();
          return T(v);
        } else {
          return v < 0 ? T(0) : T(v);
        }
      }
      case msgpack::type::FLOAT32:
      case msgpack::type::FLOAT64: {
        double v = obj.via.f64;
        if (!std::isfinite(v))
          return default_value;
        if constexpr (std::floating_point<T>) {
          return T(v);
        } else {
          double lo = (double)std::numeric_limits<T>::min();
          double hi = (double)std::numeric_limits<T>::max();
          if (v <= lo)
            return std::numeric_limits<T>::min();
          if (v >= hi)
            return std::numeric_limits<T>::max();
          return T(v);
        }
      }
      default: break;
    }
    return default_value;
  }

  std::string_view as_str(std::string_view default_value = "") const {
    if (is_str()) {
      return std::string_view(obj.via.str.ptr, obj.via.str.size);
    }
    return default_value;
  }

  bool as_bool(bool default_value = false) const {
    if (is_bool()) {
      return obj.via.boolean;
    }
    return default_value;
  }

  uint32_t array_size() const {
    if (is_array()) {
      return obj.via.array.size;
    }
    return 0;
  }

  // Untrusted input: wrong type or out-of-range index yields a nil
  // view, never an assert (gone in Release) or a union read.
  MsgpackView array_get(uint32_t n) const {
    if (!is_array() || n >= obj.via.array.size)
      return {};
    return { obj.via.array.ptr[n] };
  }

  MsgpackView map_find(std::string_view view) const {
    if (!is_map())
      return {};
    uint32_t count = obj.via.map.size;
    const msgpack::object_map& map = obj.via.map;
    for (uint32_t i = 0; i < count; i++) {
      const auto& key = map.ptr[i].key;
      if (key.type == msgpack::type::STR) {
        std::string_view key_str(key.via.str.ptr, key.via.str.size);
        if (key_str == view) {
          return { map.ptr[i].val };
        }
      }
    }
    return {};
  }

  operator bool() const {
    return !is_nil();
  }
};

struct MsgpackReader {
  Vector<std::byte> bytes_;
  msgpack::object_handle result_{};
  bool valid_ = false;

  // A project file is paths and notes; anything beyond this is treated
  // as corrupt instead of attempting a giant allocation.
  static constexpr size_t max_input_size = 256u * 1024u * 1024u;

  template<IOReader Reader>
  MsgpackReader(Reader& reader) {
    bytes_ = read_file_content(reader);
    parse();
  }

  MsgpackReader(const void* data, size_t size) {
    if (data && size > 0 && size <= max_input_size) {
      bytes_.resize((uint32_t)size);
      memcpy(bytes_.data(), data, size);
    }
    parse();
  }

  bool is_valid() const {
    return valid_;
  }

  MsgpackView get_view() const {
    if (!valid_)
      return {};
    return MsgpackView{ result_.get() };
  }

private:
  void parse() {
    valid_ = false;
    if (bytes_.empty() || bytes_.size() > max_input_size)
      return;
    try {
      size_t offset = 0;
      result_ = msgpack::unpack((const char*)bytes_.data(), bytes_.size(), offset);
      // Exactly one top-level object: trailing garbage is corruption.
      valid_ = (offset == bytes_.size());
    } catch (...) {
      result_ = msgpack::object_handle{};
      valid_ = false;
    }
  }
};

}  // namespace wb

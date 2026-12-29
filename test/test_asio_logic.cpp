#include "catch_amalgamated.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "engine/asio_logic.h"

using namespace wb;

static bool near(float a, float b) {
  return std::fabs(a - b) < 0.001f;
}

TEST_CASE("ASIO sample conversion round-trips common types", "[asio]") {
  const int32_t types[] = {
    AsioInt16LSB, AsioInt24LSB, AsioInt32LSB, AsioFloat32LSB, AsioFloat64LSB,
    AsioInt16MSB, AsioInt24MSB, AsioInt32MSB, AsioFloat32MSB, AsioFloat64MSB,
    AsioInt32LSB24, AsioInt32MSB24,
  };
  for (int32_t type : types) {
    std::vector<uint8_t> buffer(asio_sample_type_size(type) * 4, 0xAB);
    asio_float_to_sample(buffer.data(), type, 2, 0.5f);
    REQUIRE(near(asio_sample_to_float(buffer.data(), type, 2), 0.5f));
    asio_float_to_sample(buffer.data(), type, 1, -0.25f);
    REQUIRE(near(asio_sample_to_float(buffer.data(), type, 1), -0.25f));
    asio_float_to_sample(buffer.data(), type, 0, 0.0f);
    REQUIRE(asio_sample_to_float(buffer.data(), type, 0) == 0.0f);
  }
}

TEST_CASE("ASIO conversion clamps and rejects unknown types", "[asio]") {
  uint8_t buffer[8] = {};
  asio_float_to_sample(buffer, AsioFloat32LSB, 0, 4.0f);
  REQUIRE(asio_sample_to_float(buffer, AsioFloat32LSB, 0) == 1.0f);
  asio_float_to_sample(buffer, AsioInt16LSB, 0, -4.0f);
  REQUIRE(asio_sample_to_float(buffer, AsioInt16LSB, 0) < -0.99f);
  REQUIRE(asio_sample_type_size(999) == 0);
  REQUIRE(!asio_sample_type_supported(32));  // DSD: not converted
  REQUIRE(asio_sample_to_float(buffer, 999, 0) == 0.0f);
  REQUIRE(asio_sample_to_float(nullptr, AsioFloat32LSB, 0) == 0.0f);
}

TEST_CASE("ASIO MSB byte order is honoured", "[asio]") {
  uint8_t buffer[4] = { 0x40, 0x00, 0x00, 0x00 };  // int32 MSB = 0.5 full scale
  REQUIRE(near(asio_sample_to_float(buffer, AsioInt32MSB, 0), 0.5f));
  uint8_t out[4] = {};
  asio_float_to_sample(out, AsioInt32MSB, 0, 0.5f);
  REQUIRE(out[0] == 0x3F);  // 0x3FFFFFFF-ish, big-endian first byte
  uint8_t lsb[3] = { 0x00, 0x00, 0x40 };  // int24 LSB = 0.5
  REQUIRE(near(asio_sample_to_float(lsb, AsioInt24LSB, 0), 0.5f));
}

TEST_CASE("ASIO buffer size snapping follows driver rules", "[asio]") {
  // Granularity -1: powers of two, snap up.
  REQUIRE(asio_buffer_size_valid(256, 64, 4096, 256, -1));
  REQUIRE(!asio_buffer_size_valid(384, 64, 4096, 256, -1));
  REQUIRE(asio_snap_buffer_size(300, 64, 4096, 256, -1) == 512);
  REQUIRE(asio_snap_buffer_size(128, 64, 4096, 256, -1) == 128);
  REQUIRE(asio_snap_buffer_size(8192, 64, 4096, 256, -1) == 4096);
  REQUIRE(asio_snap_buffer_size(32, 64, 4096, 256, -1) == 64);
  // Granularity 0: preferred only.
  REQUIRE(asio_snap_buffer_size(512, 256, 256, 256, 0) == 256);
  REQUIRE(asio_buffer_size_valid(256, 256, 256, 256, 0));
  REQUIRE(!asio_buffer_size_valid(512, 256, 256, 256, 0));
  // Granularity step.
  REQUIRE(asio_snap_buffer_size(200, 64, 4096, 256, 64) == 256);
  REQUIRE(asio_snap_buffer_size(256, 64, 4096, 256, 64) == 256);
  REQUIRE(asio_buffer_size_valid(320, 64, 4096, 256, 64));
  // No request: preferred.
  REQUIRE(asio_snap_buffer_size(0, 64, 4096, 256, -1) == 256);
}

TEST_CASE("ASIO registry identity parsing", "[asio]") {
  REQUIRE(asio_clsid_string_valid("{12345678-1234-1234-1234-123456789ABC}"));
  REQUIRE(!asio_clsid_string_valid("12345678-1234-1234-1234-123456789ABC"));
  REQUIRE(!asio_clsid_string_valid("{12345678-1234-1234-1234-123456789AB}"));
  REQUIRE(!asio_clsid_string_valid("{ZZZZZZZZ-1234-1234-1234-123456789ABC}"));
  REQUIRE(!asio_clsid_string_valid(""));
  uint64_t a = asio_driver_id("Focusrite USB ASIO", "{12345678-1234-1234-1234-123456789ABC}");
  REQUIRE(a != 0);
  REQUIRE(a == asio_driver_id("Focusrite USB ASIO", "{12345678-1234-1234-1234-123456789ABC}"));
  REQUIRE(a != asio_driver_id("Other ASIO", "{12345678-1234-1234-1234-123456789ABC}"));
}

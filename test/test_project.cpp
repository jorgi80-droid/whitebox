#include "catch_amalgamated.hpp"

#include <cstring>
#include <string>

#include "core/serdes.h"
#include "engine/project_validate.h"
#include "plughost/plugin_info_codec.h"

using namespace wb;

namespace {

// Build a project file exactly in the shape write_project_file
// produces (format version 1), with knobs for the corrupt cases.
std::string make_project(
    uint32_t version = 1,
    uint32_t clip_type = 1,
    uint32_t asset_id = 0,
    bool with_wbpr = true,
    uint32_t sample_count = 1,
    uint32_t midi_count = 1) {
  msgpack::sbuffer buf;
  msgpack::packer<msgpack::sbuffer> pk(buf);
  pk.pack_map(1);
  pk.pack_str(4);
  pk.pack_str_body(with_wbpr ? "wbpr" : "xxxx", 4);
  pk.pack_map(5);
  pk.pack_str(7);
  pk.pack_str_body("version", 7);
  pk.pack_uint32(version);
  pk.pack_str(3);
  pk.pack_str_body("bpm", 3);
  pk.pack_double(130.0);
  pk.pack_str(12);
  pk.pack_str_body("sample_table", 12);
  pk.pack_array(sample_count);
  for (uint32_t i = 0; i < sample_count; i++) {
    pk.pack_str(9);
    pk.pack_str_body("kick.wav", 9);
  }
  pk.pack_str(10);
  pk.pack_str_body("midi_table", 10);
  pk.pack_array(midi_count);
  for (uint32_t i = 0; i < midi_count; i++) {
    pk.pack_map(1);
    pk.pack_str(5);
    pk.pack_str_body("notes", 5);
    pk.pack_array(1);
    pk.pack_array(5);
    pk.pack_double(0.0);
    pk.pack_double(1.0);
    pk.pack_int16(60);
    pk.pack_uint16(0);
    pk.pack_float(0.8f);
  }
  pk.pack_str(6);
  pk.pack_str_body("tracks", 6);
  pk.pack_array(1);
  pk.pack_map(2);
  pk.pack_str(4);
  pk.pack_str_body("name", 4);
  pk.pack_str(5);
  pk.pack_str_body("Track", 5);
  pk.pack_str(5);
  pk.pack_str_body("clips", 5);
  pk.pack_array(1);
  pk.pack_map(4);
  pk.pack_str(4);
  pk.pack_str_body("type", 4);
  pk.pack_uint32(clip_type);
  pk.pack_str(5);
  pk.pack_str_body("start", 5);
  pk.pack_double(0.0);
  pk.pack_str(3);
  pk.pack_str_body("end", 3);
  pk.pack_double(4.0);
  pk.pack_str(4);
  pk.pack_str_body("data", 4);
  pk.pack_map(1);
  pk.pack_str(8);
  pk.pack_str_body("asset_id", 8);
  pk.pack_uint32(asset_id);
  return std::string(buf.data(), buf.size());
}

ProjectValidateResult validate_bytes(const std::string& bytes) {
  MsgpackReader reader(bytes.data(), bytes.size());
  if (!reader.is_valid())
    return ProjectValidateResult::Invalid;
  return validate_project_view(reader.get_view());
}

std::string pack_note(double t0, double t1, int key, int flags, float velocity) {
  msgpack::sbuffer buf;
  msgpack::packer<msgpack::sbuffer> pk(buf);
  pk.pack_array(5);
  pk.pack_double(t0);
  pk.pack_double(t1);
  pk.pack_int32(key);
  pk.pack_int32(flags);
  pk.pack_float(velocity);
  return std::string(buf.data(), buf.size());
}

bool note_is_valid(const std::string& bytes, uint16_t* flags_out = nullptr) {
  MsgpackReader reader(bytes.data(), bytes.size());
  if (!reader.is_valid())
    return false;
  double t0, t1;
  int16_t key;
  uint16_t flags;
  float velocity;
  bool ok = parse_valid_midi_note(reader.get_view(), t0, t1, key, flags, velocity);
  if (ok && flags_out)
    *flags_out = flags;
  return ok;
}

}  // namespace

TEST_CASE("MsgpackReader rejects garbage instead of throwing") {
  SECTION("invalid marker byte") {
    std::string bytes("\xc1\xff\xff", 3);
    MsgpackReader reader(bytes.data(), bytes.size());
    REQUIRE_FALSE(reader.is_valid());
    REQUIRE_FALSE((bool)reader.get_view());
  }
  SECTION("empty input") {
    MsgpackReader reader(nullptr, 0);
    REQUIRE_FALSE(reader.is_valid());
  }
  SECTION("truncated project") {
    std::string bytes = make_project();
    bytes.resize(bytes.size() / 2);
    REQUIRE(validate_bytes(bytes) == ProjectValidateResult::Invalid);
  }
  SECTION("trailing garbage after a valid project") {
    std::string bytes = make_project();
    bytes.push_back('\x01');
    REQUIRE(validate_bytes(bytes) == ProjectValidateResult::Invalid);
  }
  SECTION("wrong-type access returns nil, never UB") {
    std::string bytes("\x01", 1);
    MsgpackReader reader(bytes.data(), bytes.size());
    REQUIRE(reader.is_valid());
    REQUIRE_FALSE((bool)reader.get_view().array_get(0));
    REQUIRE_FALSE((bool)reader.get_view().map_find("wbpr"));
  }
  SECTION("negative integer keeps its sign") {
    std::string bytes("\xd0\xfb", 2);
    MsgpackReader reader(bytes.data(), bytes.size());
    REQUIRE(reader.is_valid());
    REQUIRE(reader.get_view().as_number<int>(0) == -5);
    REQUIRE(reader.get_view().as_number<double>(0.0) == -5.0);
    REQUIRE(reader.get_view().as_number<uint32_t>(7) == 0);
  }
}

TEST_CASE("Project validation accepts the written format, rejects corruption") {
  REQUIRE(validate_bytes(make_project()) == ProjectValidateResult::Ok);
  REQUIRE(validate_bytes(make_project(1, 2, 0)) == ProjectValidateResult::Ok);
  REQUIRE(validate_bytes(make_project(1, 1, project_invalid_asset_id)) ==
          ProjectValidateResult::Ok);

  SECTION("missing wbpr key") {
    REQUIRE(validate_bytes(make_project(1, 1, 0, false)) ==
            ProjectValidateResult::Invalid);
  }
  SECTION("foreign version") {
    REQUIRE(validate_bytes(make_project(2)) ==
            ProjectValidateResult::IncompatibleVersion);
    REQUIRE(validate_bytes(make_project(0)) ==
            ProjectValidateResult::IncompatibleVersion);
  }
  SECTION("audio asset_id out of bounds") {
    REQUIRE(validate_bytes(make_project(1, 1, 1)) == ProjectValidateResult::Invalid);
    REQUIRE(validate_bytes(make_project(1, 1, 4000000000u)) ==
            ProjectValidateResult::Invalid);
    REQUIRE(validate_bytes(make_project(1, 1, 0, true, 0, 1)) ==
            ProjectValidateResult::Invalid);
  }
  SECTION("midi asset_id out of bounds") {
    REQUIRE(validate_bytes(make_project(1, 2, 5)) == ProjectValidateResult::Invalid);
  }
  SECTION("unknown clip type") {
    REQUIRE(validate_bytes(make_project(1, 9, 0)) == ProjectValidateResult::Invalid);
  }
}

TEST_CASE("Invalid MIDI notes are rejected row by row") {
  REQUIRE(note_is_valid(pack_note(0.0, 1.0, 60, 0, 0.8f)));
  REQUIRE(note_is_valid(pack_note(0.0, 1.0, 0, 1, 0.0f)));
  REQUIRE(note_is_valid(pack_note(0.0, 1.0, 132, 0, 1.0f)));

  REQUIRE_FALSE(note_is_valid(pack_note(0.0, 1.0, -1, 0, 0.8f)));
  REQUIRE_FALSE(note_is_valid(pack_note(0.0, 1.0, 133, 0, 0.8f)));
  REQUIRE_FALSE(note_is_valid(pack_note(0.0, 1.0, 60, 0, 1.5f)));
  REQUIRE_FALSE(note_is_valid(pack_note(0.0, 1.0, 60, 0, -0.1f)));
  REQUIRE_FALSE(note_is_valid(pack_note(2.0, 1.0, 60, 0, 0.8f)));
  REQUIRE_FALSE(note_is_valid(pack_note(-1.0, 1.0, 60, 0, 0.8f)));
  REQUIRE_FALSE(note_is_valid(pack_note(0.0, 1.0, 60, 1 << 5, 0.8f)));

  SECTION("private editor flags are stripped, Muted survives") {
    uint16_t flags = 0xFFFF;
    REQUIRE(note_is_valid(
        pack_note(0.0, 1.0, 60, MidiNoteFlags::Muted | MidiNoteFlags::Selected |
                                    MidiNoteFlags::Deleted,
                  0.8f),
        &flags));
    REQUIRE(flags == MidiNoteFlags::Muted);
  }
}

TEST_CASE("Plugin DB record codec rejects corrupt records") {
  ByteBuffer encoded;
  std::string descriptor(16, '\x2a');
  encode_plugin_info(encoded, descriptor, "Serum", "Xfer", "1.0",
                     "C:/VST3/Serum.vst3", PluginFlags::Instrument,
                     PluginFormat::VST3);
  std::string record((const char*)encoded.data(), encoded.size());
  REQUIRE(record.size() > 45);

  auto decode = [](const std::string& bytes, PluginInfo* info) {
    ByteBuffer buffer((std::byte*)bytes.data(), bytes.size(), false);
    return decode_plugin_info(buffer, info);
  };

  SECTION("roundtrip preserves every field and the caller uid") {
    PluginInfo info;
    std::memset(info.uid, 0xAB, sizeof(info.uid));
    REQUIRE(decode(record, &info));
    REQUIRE(info.structure_version == plugin_info_version);
    REQUIRE(info.descriptor_id == descriptor);
    REQUIRE(info.name == "Serum");
    REQUIRE(info.vendor == "Xfer");
    REQUIRE(info.version == "1.0");
    REQUIRE(info.path == "C:/VST3/Serum.vst3");
    REQUIRE(info.flags == PluginFlags::Instrument);
    REQUIRE(info.format == PluginFormat::VST3);
    REQUIRE(info.uid[0] == 0xAB);
  }
  SECTION("empty and garbage buffers") {
    PluginInfo info;
    REQUIRE_FALSE(decode("", &info));
    REQUIRE_FALSE(decode(std::string(64, '\xff'), &info));
    REQUIRE_FALSE(decode(std::string(64, '\0'), &info));
  }
  SECTION("every truncation of a valid record is rejected") {
    for (size_t n = 0; n < record.size(); n++) {
      PluginInfo info;
      REQUIRE_FALSE(decode(record.substr(0, n), &info));
    }
  }
  SECTION("foreign version and format are rejected") {
    std::string bad = record;
    bad[0] = 2;
    PluginInfo info;
    REQUIRE_FALSE(decode(bad, &info));
    bad = record;
    bad.back() = 9;
    REQUIRE_FALSE(decode(bad, &info));
  }
  SECTION("huge string length is rejected without allocating it") {
    std::string bad = record;
    std::memset(&bad[20], 0xFF, 4);
    PluginInfo info;
    REQUIRE_FALSE(decode(bad, &info));
  }
  SECTION("trailing garbage is rejected") {
    PluginInfo info;
    REQUIRE_FALSE(decode(record + "junk", &info));
  }
  SECTION("failed decode leaves the output untouched") {
    PluginInfo info;
    info.name = "keep-me";
    REQUIRE_FALSE(decode("", &info));
    REQUIRE(info.name == "keep-me");
  }
}

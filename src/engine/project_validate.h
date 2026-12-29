#pragma once

// Structural validation of an untrusted Whitebox project (.wb) msgpack
// tree, run before read_project_file mutates any engine state. Kept in
// its own header (only core/serdes + core/midi) so it can be unit
// tested without linking the whole engine/UI.
//
// Rules, matching what write_project_file produces (format version 1):
// - root map with a "wbpr" map and version == 1
// - optional fields, when present, must have the written type and a
//   finite, in-range value
// - sample_table: array of non-empty path strings
// - midi_table: array of nil or {notes: [...]}; individual invalid
//   notes do not reject the file, the loader skips them compactly
//   (see parse_valid_midi_note)
// - tracks/clips: nil entries are skipped by the loader; clip type
//   must be a known ClipType value (0 Unknown, 1 Audio, 2 Midi) and
//   asset_id must reference an existing table entry or the invalid
//   sentinel, never an out-of-bounds index

#include <cmath>
#include <cstdint>

#include "core/midi.h"
#include "core/serdes.h"

namespace wb {

enum class ProjectValidateResult {
  Ok,
  Invalid,
  IncompatibleVersion,
};

inline constexpr uint32_t project_format_version = 1;
inline constexpr uint32_t project_invalid_asset_id = ~0U;

// Sanity caps against corrupt counts. Far above any real project,
// far below an allocation denial-of-service.
inline constexpr uint32_t project_max_samples = 100000;
inline constexpr uint32_t project_max_midi_assets = 100000;
inline constexpr uint32_t project_max_notes_per_asset = 10000000;
inline constexpr uint32_t project_max_tracks = 10000;
inline constexpr uint32_t project_max_clips_per_track = 100000;
inline constexpr uint32_t project_max_plugin_params = 100000;

inline bool project_is_finite_number(MsgpackView v) {
  return v.is_num() && std::isfinite(v.as_number<double>(0.0));
}

inline bool project_is_integer_in_range(MsgpackView v, double lo, double hi) {
  if (!project_is_finite_number(v))
    return false;
  double d = v.as_number<double>(0.0);
  return d >= lo && d <= hi && d == std::trunc(d);
}

// Optional numeric field: absent is fine, present must be finite and
// inside [lo, hi].
inline bool project_optional_number(MsgpackView map, const char* key, double lo, double hi) {
  MsgpackView v = map.map_find(key);
  if (!v)
    return true;
  if (!project_is_finite_number(v))
    return false;
  double d = v.as_number<double>(0.0);
  return d >= lo && d <= hi;
}

inline bool project_optional_string(MsgpackView map, const char* key) {
  MsgpackView v = map.map_find(key);
  return !v || v.is_str();
}

inline bool project_optional_bool(MsgpackView map, const char* key) {
  MsgpackView v = map.map_find(key);
  return !v || v.is_bool();
}

// One MIDI note row: [min_time, max_time, key, flags, velocity].
// Returns false for rows the loader must skip. On success flags are
// sanitised to the persisted Muted bit; private editor flags
// (Modified/Selected/Deleted) never survive a load.
inline bool parse_valid_midi_note(
    MsgpackView row,
    double& min_time,
    double& max_time,
    int16_t& key,
    uint16_t& flags,
    float& velocity) {
  if (!row.is_array() || row.array_size() < 5)
    return false;
  MsgpackView t0 = row.array_get(0);
  MsgpackView t1 = row.array_get(1);
  MsgpackView k = row.array_get(2);
  MsgpackView f = row.array_get(3);
  MsgpackView vel = row.array_get(4);
  if (!project_is_finite_number(t0) || !project_is_finite_number(t1))
    return false;
  double lo = t0.as_number<double>(0.0);
  double hi = t1.as_number<double>(0.0);
  if (lo < 0.0 || hi < lo)
    return false;
  // MidiData::max_keys == 132, keys are clamped to [0, 132] by the editor.
  if (!project_is_integer_in_range(k, 0.0, 132.0))
    return false;
  constexpr double known_flags =
      (double)(MidiNoteFlags::Muted | MidiNoteFlags::PrivateFlags);
  if (!project_is_integer_in_range(f, 0.0, 65535.0))
    return false;
  uint32_t raw_flags = f.as_number<uint32_t>(0);
  if (raw_flags & ~(uint32_t)known_flags)
    return false;
  if (!project_is_finite_number(vel))
    return false;
  double v = vel.as_number<double>(0.0);
  if (v < 0.0 || v > 1.0)
    return false;
  min_time = lo;
  max_time = hi;
  key = (int16_t)k.as_number<int32_t>(0);
  flags = (uint16_t)(raw_flags & MidiNoteFlags::Muted);
  velocity = (float)v;
  return true;
}

inline ProjectValidateResult validate_project_view(MsgpackView view) {
  if (!view.is_map())
    return ProjectValidateResult::Invalid;
  MsgpackView project = view.map_find("wbpr");
  if (!project.is_map())
    return ProjectValidateResult::Invalid;

  MsgpackView version = project.map_find("version");
  if (!version)
    return ProjectValidateResult::Invalid;
  if (!project_is_integer_in_range(version, 0.0, 4294967295.0))
    return ProjectValidateResult::Invalid;
  if (version.as_number<uint32_t>(0) != project_format_version)
    return ProjectValidateResult::IncompatibleVersion;

  if (!project_optional_number(project, "bpm", 1.0, 1000.0) ||
      !project_optional_number(project, "playhead_pos", 0.0, 1e9) ||
      !project_optional_number(project, "main_vol", -200.0, 200.0))
    return ProjectValidateResult::Invalid;
  MsgpackView view_min = project.map_find("timeline_view_min");
  MsgpackView view_max = project.map_find("timeline_view_max");
  if ((view_min && !project_is_finite_number(view_min)) ||
      (view_max && !project_is_finite_number(view_max)))
    return ProjectValidateResult::Invalid;
  if (view_min && view_max &&
      view_max.as_number<double>(0.0) <= view_min.as_number<double>(0.0))
    return ProjectValidateResult::Invalid;

  if (MsgpackView info = project.map_find("project_info")) {
    if (!info.is_map() ||
        !project_optional_string(info, "author") ||
        !project_optional_string(info, "title") ||
        !project_optional_string(info, "genre") ||
        !project_optional_string(info, "desc"))
      return ProjectValidateResult::Invalid;
  }

  uint32_t sample_count = 0;
  if (MsgpackView samples = project.map_find("sample_table")) {
    if (!samples.is_array() || samples.array_size() > project_max_samples)
      return ProjectValidateResult::Invalid;
    sample_count = samples.array_size();
    for (uint32_t i = 0; i < sample_count; i++) {
      MsgpackView path = samples.array_get(i);
      if (!path.is_str() || path.as_str().empty())
        return ProjectValidateResult::Invalid;
    }
  }

  uint32_t midi_count = 0;
  if (MsgpackView midi_table = project.map_find("midi_table")) {
    if (!midi_table.is_array() || midi_table.array_size() > project_max_midi_assets)
      return ProjectValidateResult::Invalid;
    midi_count = midi_table.array_size();
    for (uint32_t i = 0; i < midi_count; i++) {
      MsgpackView asset = midi_table.array_get(i);
      if (!asset)
        continue;  // nil placeholder, loader keeps the index
      if (!asset.is_map())
        return ProjectValidateResult::Invalid;
      if (MsgpackView notes = asset.map_find("notes")) {
        if (!notes.is_array() || notes.array_size() > project_max_notes_per_asset)
          return ProjectValidateResult::Invalid;
      }
    }
  }

  if (MsgpackView tracks = project.map_find("tracks")) {
    if (!tracks.is_array() || tracks.array_size() > project_max_tracks)
      return ProjectValidateResult::Invalid;
    for (uint32_t i = 0; i < tracks.array_size(); i++) {
      MsgpackView track = tracks.array_get(i);
      if (!track)
        continue;
      if (!track.is_map() ||
          !project_optional_string(track, "name") ||
          !project_optional_number(track, "col", 0.0, 4294967295.0) ||
          !project_optional_number(track, "height", 0.0, 10000.0) ||
          !project_optional_number(track, "vol", -200.0, 200.0) ||
          !project_optional_number(track, "pan", -100.0, 100.0) ||
          !project_optional_bool(track, "shown") ||
          !project_optional_bool(track, "solo") ||
          !project_optional_bool(track, "mute") ||
          // Track input (WB-009): type is TrackInputType 0..3.
          !project_optional_number(track, "input_type", 0.0, 3.0) ||
          !project_optional_number(track, "input_index", 0.0, 16777215.0) ||
          !project_optional_bool(track, "armed"))
        return ProjectValidateResult::Invalid;
      if (MsgpackView plugin = track.map_find("plugin")) {
        // Plugin reference (WB-009): {format, uid[16], name,
        // params[[id, normalized], ...]}. All optional inside, but
        // present fields must be well-formed.
        if (!plugin.is_map() ||
            !project_optional_number(plugin, "format", 0.0, 1.0) ||
            !project_optional_string(plugin, "name"))
          return ProjectValidateResult::Invalid;
        if (MsgpackView uid = plugin.map_find("uid")) {
          if (!uid.is_array() || uid.array_size() != 16)
            return ProjectValidateResult::Invalid;
          for (uint32_t b = 0; b < 16; b++) {
            if (!project_is_integer_in_range(uid.array_get(b), 0.0, 255.0))
              return ProjectValidateResult::Invalid;
          }
        }
        if (MsgpackView params = plugin.map_find("params")) {
          if (!params.is_array() || params.array_size() > project_max_plugin_params)
            return ProjectValidateResult::Invalid;
          for (uint32_t p = 0; p < params.array_size(); p++) {
            MsgpackView row = params.array_get(p);
            if (!row.is_array() || row.array_size() < 2 ||
                !project_is_integer_in_range(row.array_get(0), 0.0, 4294967295.0) ||
                !project_is_finite_number(row.array_get(1)))
              return ProjectValidateResult::Invalid;
            double normalized = row.array_get(1).as_number<double>(0.0);
            if (normalized < 0.0 || normalized > 1.0)
              return ProjectValidateResult::Invalid;
          }
        }
      }

      MsgpackView clips = track.map_find("clips");
      if (!clips)
        continue;
      if (!clips.is_array() || clips.array_size() > project_max_clips_per_track)
        return ProjectValidateResult::Invalid;
      for (uint32_t j = 0; j < clips.array_size(); j++) {
        MsgpackView clip = clips.array_get(j);
        if (!clip)
          continue;
        if (!clip.is_map() ||
            !project_optional_string(clip, "name") ||
            !project_optional_number(clip, "col", 0.0, 4294967295.0) ||
            !project_optional_bool(clip, "active") ||
            !project_optional_number(clip, "start", 0.0, 1e9) ||
            !project_optional_number(clip, "end", 0.0, 1e9) ||
            !project_optional_number(clip, "ofs", -1e9, 1e9))
          return ProjectValidateResult::Invalid;
        double start = clip.map_find("start").as_number<double>(0.0);
        double end = clip.map_find("end").as_number<double>(0.0);
        if (clip.map_find("start") && clip.map_find("end") && end < start)
          return ProjectValidateResult::Invalid;

        MsgpackView type = clip.map_find("type");
        if (!project_is_integer_in_range(type, 0.0, 2.0))
          return ProjectValidateResult::Invalid;
        uint32_t clip_type = type.as_number<uint32_t>(0);

        MsgpackView data = clip.map_find("data");
        if (!data)
          continue;
        if (!data.is_map() || clip_type == 0)
          return ProjectValidateResult::Invalid;
        if (!project_optional_number(data, "fstart", -1e9, 1e9) ||
            !project_optional_number(data, "fend", -1e9, 1e9) ||
            !project_optional_number(data, "speed", -1000.0, 1000.0) ||
            !project_optional_number(data, "gain", -200.0, 200.0) ||
            !project_optional_number(data, "trans", -32768.0, 32767.0) ||
            !project_optional_number(data, "rate", -32768.0, 32767.0))
          return ProjectValidateResult::Invalid;
        MsgpackView asset_id = data.map_find("asset_id");
        if (!asset_id)
          continue;
        if (!project_is_integer_in_range(asset_id, 0.0, 4294967295.0))
          return ProjectValidateResult::Invalid;
        uint32_t id = asset_id.as_number<uint32_t>(project_invalid_asset_id);
        uint32_t table_size = (clip_type == 1) ? sample_count : midi_count;
        if (id != project_invalid_asset_id && id >= table_size)
          return ProjectValidateResult::Invalid;
      }
    }
  }

  return ProjectValidateResult::Ok;
}

}  // namespace wb

#include "project.h"

#include "core/byte_buffer.h"
#include "core/fs.h"
#include "core/serdes.h"
#include "core/stream.h"
#include "core/vector.h"
#include "engine/project_atomic.h"
#include "engine/project_validate.h"
#include "engine/track.h"
#include "ui/browser.h"

#define WB_INVALID_ASSET_ID (~0U)

namespace wb {

static constexpr uint32_t project_header_version = 1;
static constexpr uint32_t project_info_version = 1;
static constexpr uint32_t project_sample_table_version = 1;
static constexpr uint32_t project_midi_table_version = 1;
static constexpr uint32_t project_track_version = 1;
static constexpr uint32_t project_clip_version = 2;

ProjectFileResult read_project_file(
    const std::filesystem::path& filepath,
    Engine& engine,
    SampleTable& sample_table,
    MidiTable& midi_table,
    TimelineWindow& timeline) {
  File file;
  if (!file.open(filepath, IOOpenMode::Read))
    return ProjectFileResult::ErrCannotAccessFile;

  MsgpackReader r(file);
  if (!r.is_valid()) {
    Log::error("Project file is not valid msgpack: {}", filepath.string());
    return ProjectFileResult::ErrInvalidFormat;
  }
  MsgpackView view = r.get_view();

  // Validate the whole tree before mutating any engine state, so a
  // corrupt file cannot leave a half-loaded project behind.
  switch (validate_project_view(view)) {
    case ProjectValidateResult::Ok: break;
    case ProjectValidateResult::IncompatibleVersion:
      Log::error("Incompatible project format version: {}", filepath.string());
      return ProjectFileResult::ErrIncompatibleVersion;
    case ProjectValidateResult::Invalid:
    default:
      Log::error("Invalid project file structure: {}", filepath.string());
      return ProjectFileResult::ErrInvalidFormat;
  }

  MsgpackView project = view.map_find("wbpr");
  {
    double initial_bpm = project.map_find("bpm").as_number(120.0);
    double playhead_pos = project.map_find("playhead_pos").as_number(0.0);

    engine.set_bpm(initial_bpm);
    engine.set_playhead_position(playhead_pos);
    engine.main_volume_db.store(project.map_find("main_vol").as_number(0.0f), std::memory_order_relaxed);
    timeline.min_hscroll = project.map_find("timeline_view_min").as_number(0.0);
    timeline.max_hscroll = project.map_find("timeline_view_max").as_number(1.0);

    if (auto p_info = project.map_find("project_info")) {
      engine.project_info.author = p_info.map_find("author").as_str();
      engine.project_info.title = p_info.map_find("title").as_str();
      engine.project_info.genre = p_info.map_find("genre").as_str();
      engine.project_info.description = p_info.map_find("desc").as_str();
    }

    Vector<SampleAsset*> sample_assets;
    if (auto samples = project.map_find("sample_table")) {
      uint32_t count = samples.array_size();

      for (uint32_t i = 0; i < count; i++) {
        std::string_view path_str = samples.array_get(i).as_str();
        // Validator guarantees a non-empty string here.
        std::filesystem::path sample_path(path_str);
        if (!std::filesystem::is_regular_file(sample_path)) {
          std::filesystem::path filename = sample_path.filename();
          bool found = false;
          Log::info("File not found: {}", filename.string());
          Log::info("Scanning {} in project relative path", filename.string());

          // Find sample file relative to project file or scan
          if (auto found_file = find_file_recursive(remove_filename_from_path(filepath), filename)) {
            sample_path = found_file.value();
            found = true;
          } else {
            Log::info("File {} not found in project relative path.", filename.string());
            for (const auto& directory : g_browser.directories) {
              Log::info("Scanning {} in user's directory: {}", filename.string(), directory.first->filename().string());
              if (auto found_file = find_file_recursive(*directory.first, filename)) {
                sample_path = found_file.value();
                found = true;
                break;
              }
            }
          }

          if (!found) {
            // Keep a nullptr placeholder so later asset_id indices do
            // not shift; clips referencing it load as empty clips.
            Log::error("Cannot find sample: {} (keeping placeholder at index {})", filename.string(), i);
            sample_assets.push_back(nullptr);
            continue;
          }
        }

        Log::debug("({}) Loading sample: {}", i, sample_path.string());
        SampleAsset* asset = sample_table.load_from_file(sample_path);
        if (asset == nullptr)
          Log::error("Cannot open sample: {} (keeping placeholder at index {})", sample_path.filename().string(), i);
        sample_assets.push_back(asset);
      }
    }

    Vector<MidiAsset*> midi_assets;
    if (auto midi_asset_array = project.map_find("midi_table")) {
      uint32_t count = midi_asset_array.array_size();
      for (uint32_t i = 0; i < count; i++) {
        auto midi = midi_asset_array.array_get(i);
        if (!midi) {
          midi_assets.push_back(nullptr);
          continue;
        }
        MidiAsset* asset = midi_table.create_midi();
        if (asset == nullptr) {
          Log::error("Cannot allocate MIDI asset {}", i);
          return ProjectFileResult::ErrCorruptedFile;
        }
        auto midi_notes = midi.map_find("notes");
        uint32_t note_count = midi_notes.array_size();
        MidiNoteBuffer& buffer = asset->data.note_sequence;
        uint32_t actual_count = 0;
        uint32_t skipped = 0;

        buffer.resize_fast(note_count);
        for (uint32_t j = 0; j < note_count; j++) {
          double min_time, max_time;
          int16_t key;
          uint16_t flags;
          float velocity;
          if (!parse_valid_midi_note(midi_notes.array_get(j), min_time, max_time, key, flags, velocity)) {
            skipped++;
            continue;
          }
          // Compact: valid notes are written at actual_count, so a
          // skipped row never shifts or drops a later valid note.
          MidiNote& note = buffer[actual_count++];
          note.min_time = min_time;
          note.max_time = max_time;
          note.meta_id = WB_INVALID_NOTE_METADATA_ID;
          note.key = key;
          note.flags = flags;
          note.velocity = velocity;
        }
        if (skipped > 0)
          Log::warn("Skipped {} invalid MIDI note(s) in asset {}", skipped, i);

        buffer.resize_fast(actual_count);
        asset->data.create_metadata(buffer.data(), buffer.size());
        asset->data.update_channel(0);
        midi_assets.push_back(asset);
      }
    }

    // Build tracks locally first; only publish to the engine when the
    // whole file loaded, and never leave nullptr holes in clips
    // (Track::~Track dereferences every entry).
    Vector<Track*> loaded_tracks;
    auto fail_load = [&]() {
      for (Track* track : loaded_tracks)
        delete track;
      return ProjectFileResult::ErrCorruptedFile;
    };

    if (auto tracks = project.map_find("tracks")) {
      uint32_t count = tracks.array_size();
      for (uint32_t i = 0; i < count; i++) {
        auto track_info = tracks.array_get(i);
        if (!track_info)
          continue;
        std::string name{ track_info.map_find("name").as_str() };
        ColorU32 col = track_info.map_find("col").as_number(0u);
        float height = track_info.map_find("height").as_number(0.0f);
        float vol = track_info.map_find("vol").as_number(0.0f);
        float pan = track_info.map_find("pan").as_number(0.0f);
        bool shown = track_info.map_find("shown").as_bool(true);
        bool solo = track_info.map_find("solo").as_bool(false);
        bool mute = track_info.map_find("mute").as_bool(false);

        Track* track = new (std::nothrow) Track("", col, height, shown, { .volume_db = vol, .pan = pan, .mute = mute });
        if (track == nullptr) {
          Log::error("Cannot allocate track {}", i);
          return fail_load();
        }
        track->name = std::move(name);
        track->ui_parameter_state.solo = solo;
        // Track input (WB-009). The input group registration happens
        // after the track is published, via set_track_input below.
        track->input.type = (TrackInputType)track_info.map_find("input_type").as_number(0u);
        track->input.index = track_info.map_find("input_index").as_number(0u);
        track->input_attr.armed = track_info.map_find("armed").as_bool(false);
        if (auto plugin = track_info.map_find("plugin")) {
          Track::SavedPluginRef ref;
          ref.present = true;
          ref.format = (PluginFormat)plugin.map_find("format").as_number<uint8_t>(1);
          ref.name = std::string{ plugin.map_find("name").as_str() };
          if (auto uid = plugin.map_find("uid")) {
            for (uint32_t b = 0; b < 16 && b < uid.array_size(); b++)
              ref.uid[b] = uid.array_get(b).as_number<uint8_t>(0);
          }
          if (auto params = plugin.map_find("params")) {
            for (uint32_t p = 0; p < params.array_size(); p++) {
              auto row = params.array_get(p);
              ref.params.emplace_back(row.array_get(0).as_number<uint32_t>(0),
                                      row.array_get(1).as_number<double>(0.0));
            }
          }
          track->saved_plugin_ref = std::move(ref);
        }
        loaded_tracks.push_back(track);

        if (auto clips = track_info.map_find("clips")) {
          uint32_t clip_count = clips.array_size();
          for (uint32_t j = 0; j < clip_count; j++) {
            auto clip_info = clips.array_get(j);
            if (!clip_info)
              continue;
            ClipType type{ clip_info.map_find("type").as_number<uint8_t>() };
            std::string clip_name{ clip_info.map_find("name").as_str() };
            Color color(clip_info.map_find("col").as_number(0u));
            bool active{ clip_info.map_find("active").as_bool(true) };
            double start{ clip_info.map_find("start").as_number(0.0) };
            double end{ clip_info.map_find("end").as_number(0.0) };
            double offset{ clip_info.map_find("ofs").as_number(0.0) };

            Clip* clip = track->allocate_clip();
            if (clip == nullptr) {
              Log::error("Cannot allocate clip {} on track {}", j, i);
              return fail_load();
            }
            new (clip) Clip("", color, start, end, offset);
            clip->id = (uint32_t)track->clips.size();
            clip->name = std::move(clip_name);
            clip->set_active(active);
            track->clips.push_back(clip);

            auto data = clip_info.map_find("data");
            if (!data)
              continue;
            uint32_t asset_id = data.map_find("asset_id").as_number(WB_INVALID_ASSET_ID);
            switch (type) {
              case ClipType::Audio: {
                if (asset_id == WB_INVALID_ASSET_ID)
                  break;
                // Validator guarantees asset_id < sample_assets.size().
                SampleAsset* asset = (asset_id < sample_assets.size()) ? sample_assets[asset_id] : nullptr;
                if (asset == nullptr) {
                  Log::error("Clip '{}' references missing sample {}, loading as empty clip", clip->name, asset_id);
                  break;
                }
                clip->init_as_audio_clip({
                  .asset = asset,
                  .fade_start = data.map_find("fstart").as_number(0.0),
                  .fade_end = data.map_find("fend").as_number(0.0),
                  .speed = data.map_find("speed").as_number(1.0),
                  .gain = data.map_find("gain").as_number(0.0f),
                });
                break;
              }
              case ClipType::Midi: {
                if (asset_id == WB_INVALID_ASSET_ID)
                  break;
                MidiAsset* asset = (asset_id < midi_assets.size()) ? midi_assets[asset_id] : nullptr;
                if (asset == nullptr) {
                  Log::error("Clip '{}' references missing MIDI asset {}, loading as empty clip", clip->name, asset_id);
                  break;
                }
                clip->init_as_midi_clip({
                  .asset = asset,
                  .transpose = data.map_find("trans").as_number<int16_t>(),
                  .rate = data.map_find("rate").as_number<int16_t>(),
                });
                break;
              }
              case ClipType::Unknown:
              default:
                // Validator rejects unknown types with data; never
                // reach WB_UNREACHABLE from file input.
                Log::error("Clip '{}' has unknown type {}, loading as empty clip", clip->name, (uint32_t)type);
                break;
            }
          }
        }
      }
    }

    uint32_t first_loaded_slot = (uint32_t)engine.tracks.size();
    for (Track* track : loaded_tracks)
      engine.tracks.push_back(track);

    // Register track inputs and reopen plugins now that the tracks
    // are published. A plugin that cannot be reopened (missing
    // from the DB, audio not configured yet) keeps its saved
    // reference on the track, so the next save writes it back
    // instead of silently dropping it.
    for (uint32_t i = 0; i < loaded_tracks.size(); i++) {
      Track* track = loaded_tracks[i];
      if (track->input.type != TrackInputType::None || track->input_attr.armed)
        engine.set_track_input(first_loaded_slot + i, track->input.type, track->input.index, track->input_attr.armed);
      if (!track->saved_plugin_ref.present)
        continue;
      Track::SavedPluginRef ref = track->saved_plugin_ref;
      PluginInterface* plugin = engine.add_plugin_to_track(track, ref.uid);
      if (plugin == nullptr) {
        Log::error(
            "Cannot reopen plugin '{}' on track '{}'; keeping its saved reference", ref.name, track->name);
        continue;
      }
      for (const auto& [param_id, value] : ref.params) {
        if (WB_PLUG_FAIL(plugin->set_param_normalized_value(param_id, value)))
          Log::warn("Cannot restore parameter {} of plugin '{}'", param_id, ref.name);
      }
    }
  }

  return ProjectFileResult::Ok;
}

namespace {

// In-memory sink for MsgpackWriter: the whole project is serialized
// before any file is touched, so a serialization or validation
// failure can never truncate the existing project file.
struct ProjectBuffer {
  std::string bytes;
  void write(const char* data, size_t size) {
    bytes.append(data, size);
  }
};

}  // namespace

ProjectFileResult write_project_file(
    const std::filesystem::path& filepath,
    Engine& engine,
    SampleTable& sample_table,
    MidiTable& midi_table,
    TimelineWindow& timeline) {
  std::unordered_map<MidiAsset*, uint32_t> midi_index_map;
  std::unordered_map<SampleAsset*, uint32_t> sample_index_map;
  std::vector<SampleAsset*> sample_order;
  for (auto& sample : sample_table.samples) {
    sample_index_map.emplace(&sample.second, (uint32_t)sample_order.size());
    sample_order.push_back(&sample.second);
  }
  {
    uint32_t idx = 0;
    auto midi_asset_ptr = midi_table.allocated_assets.next_;
    while (auto asset = static_cast<MidiAsset*>(midi_asset_ptr)) {
      midi_index_map.emplace(asset, idx++);
      midi_asset_ptr = asset->next_;
    }
  }

  // Validate every reference before serializing. An unregistered or
  // null asset used to silently become index 0 through
  // unordered_map::operator[]; now it is an explicit save error and
  // the existing project file stays untouched.
  for (Track* track : engine.tracks) {
    if (track == nullptr) {
      Log::error("Cannot save project: null track");
      return ProjectFileResult::ErrCorruptedFile;
    }
    for (Clip* clip : track->clips) {
      if (clip == nullptr) {
        Log::error("Cannot save project: null clip on track '{}'", track->name);
        return ProjectFileResult::ErrCorruptedFile;
      }
      switch (clip->type) {
        case ClipType::Audio:
          if (clip->audio.asset == nullptr || sample_index_map.find(clip->audio.asset) == sample_index_map.end()) {
            Log::error("Cannot save project: clip '{}' references an unregistered sample asset", clip->name);
            return ProjectFileResult::ErrCorruptedFile;
          }
          break;
        case ClipType::Midi:
          if (clip->midi.asset == nullptr || midi_index_map.find(clip->midi.asset) == midi_index_map.end()) {
            Log::error("Cannot save project: clip '{}' references an unregistered MIDI asset", clip->name);
            return ProjectFileResult::ErrCorruptedFile;
          }
          break;
        case ClipType::Unknown:
          // Empty placeholder clip (e.g. its sample was missing at
          // load): saved without data, loads back as empty.
          break;
        default:
          Log::error("Cannot save project: clip '{}' has unknown type {}", clip->name, (uint32_t)clip->type);
          return ProjectFileResult::ErrCorruptedFile;
      }
    }
  }

  ProjectBuffer buffer;
  MsgpackWriter w(buffer);
  w.write_map(1);
  w.write_kv_map("wbpr", 10);
  w.write_kv_num("version", 1);
  w.write_kv_num("bpm", engine.get_bpm());
  w.write_kv_num("playhead_pos", engine.playhead_pos());
  w.write_kv_num("timeline_view_min", timeline.min_hscroll);
  w.write_kv_num("timeline_view_max", timeline.max_hscroll);
  w.write_kv_num("main_vol", engine.main_volume_db.load(std::memory_order_relaxed));

  w.write_kv_map("project_info", 4);
  {
    w.write_kv_str("author", engine.project_info.author);
    w.write_kv_str("title", engine.project_info.title);
    w.write_kv_str("genre", engine.project_info.genre);
    w.write_kv_str("desc", engine.project_info.description);
  }

  w.write_kv_array("sample_table", (uint32_t)sample_order.size());
  for (SampleAsset* sample : sample_order)
    w.write_str(sample->sample_instance.path.string());

  w.write_kv_array("midi_table", midi_table.midi_assets.num_allocated);
  {
    auto midi_asset_ptr = midi_table.allocated_assets.next_;
    while (auto asset = static_cast<MidiAsset*>(midi_asset_ptr)) {
      MidiData& data = asset->data;
      w.write_map(3);
      w.write_kv_num("min_note", data.min_note);
      w.write_kv_num("max_note", data.max_note);
      w.write_kv_array("notes", (uint32_t)data.note_sequence.size());
      for (const MidiNote& note : data.note_sequence) {
        w.write_array(5);
        w.write_num(note.min_time);
        w.write_num(note.max_time);
        w.write_num(note.key);
        w.write_num(note.flags);
        w.write_num(note.velocity);
      }
      midi_asset_ptr = asset->next_;
    }
  }

  w.write_kv_array("tracks", (uint32_t)engine.tracks.size());
  {
    for (Track* track : engine.tracks) {
      // Plugin reference: live instance first, otherwise the saved
      // reference that could not be reopened at load time.
      PluginInterface* plugin = track->plugin_instance;
      bool has_plugin = (plugin != nullptr && plugin->has_uid) || track->saved_plugin_ref.present;
      w.write_map(has_plugin ? 13 : 12);
      w.write_kv_str("name", track->name);
      w.write_kv_num("col", track->color.to_uint32());
      w.write_kv_num("height", track->height);
      w.write_kv_num("vol", track->ui_parameter_state.volume_db);
      w.write_kv_num("pan", track->ui_parameter_state.pan);
      w.write_kv_bool("mute", track->ui_parameter_state.mute);
      w.write_kv_bool("solo", track->ui_parameter_state.solo);
      w.write_kv_bool("shown", track->shown);
      w.write_kv_num("input_type", (uint32_t)track->input.type);
      w.write_kv_num("input_index", track->input.index);
      w.write_kv_bool("armed", track->input_attr.armed);
      if (has_plugin) {
        w.write_kv_map("plugin", 4);
        if (plugin != nullptr && plugin->has_uid) {
          w.write_kv_num("format", (uint8_t)plugin->format);
          w.write_kv_array("uid", 16);
          for (int b = 0; b < 16; b++)
            w.write_num(plugin->uid[b]);
          w.write_kv_str("name", plugin->get_name() ? plugin->get_name() : "");
          // Parameter values are the persisted state; there is no
          // opaque state-blob API in PluginInterface yet.
          uint32_t param_count = plugin->get_param_count();
          std::vector<std::pair<uint32_t, double>> params;
          for (uint32_t i = 0; i < param_count; i++) {
            PluginParamInfo info{};
            if (WB_PLUG_FAIL(plugin->get_plugin_param_info(i, &info)))
              continue;
            double value = 0.0;
            if (WB_PLUG_FAIL(plugin->get_param_normalized_value(info.id, &value)))
              continue;
            params.emplace_back(info.id, value);
          }
          w.write_kv_array("params", (uint32_t)params.size());
          for (const auto& [param_id, value] : params) {
            w.write_array(2);
            w.write_num(param_id);
            w.write_num(value);
          }
        } else {
          const Track::SavedPluginRef& ref = track->saved_plugin_ref;
          w.write_kv_num("format", (uint8_t)ref.format);
          w.write_kv_array("uid", 16);
          for (int b = 0; b < 16; b++)
            w.write_num(ref.uid[b]);
          w.write_kv_str("name", ref.name);
          w.write_kv_array("params", (uint32_t)ref.params.size());
          for (const auto& [param_id, value] : ref.params) {
            w.write_array(2);
            w.write_num(param_id);
            w.write_num(value);
          }
        }
      }

      w.write_kv_array("clips", (uint32_t)track->clips.size());
      for (Clip* clip : track->clips) {
        bool has_data = clip->type == ClipType::Audio || clip->type == ClipType::Midi;
        w.write_map(has_data ? 8 : 7);
        w.write_kv_num("type", (uint8_t)clip->type);
        w.write_kv_str("name", clip->name);
        w.write_kv_num("col", clip->color.to_uint32());
        w.write_kv_bool("active", clip->is_active());
        w.write_kv_num("start", clip->min_time);
        w.write_kv_num("end", clip->max_time);
        w.write_kv_num("ofs", clip->start_offset);

        switch (clip->type) {
          case ClipType::Audio:
            w.write_kv_map("data", 5);
            w.write_kv_num("asset_id", sample_index_map.at(clip->audio.asset));
            w.write_kv_num("fstart", clip->audio.fade_start);
            w.write_kv_num("fend", clip->audio.fade_end);
            w.write_kv_num("speed", clip->audio.speed);
            w.write_kv_num("gain", clip->audio.gain);
            break;
          case ClipType::Midi:
            w.write_kv_map("data", 3);
            w.write_kv_num("asset_id", midi_index_map.at(clip->midi.asset));
            w.write_kv_num("trans", clip->midi.transpose);
            w.write_kv_num("rate", clip->midi.rate);
            break;
          default:
            break;
        }
      }
    }
  }

  // Atomic replace: temp file in the same directory, fsync, rename
  // over the target. Any failure leaves the old project untouched.
  if (!atomic_write_file(filepath, buffer.bytes.data(), buffer.bytes.size())) {
    Log::error("Failed to save project {}", filepath.string());
    return ProjectFileResult::ErrCannotAccessFile;
  }
  return ProjectFileResult::Ok;
}

}  // namespace wb
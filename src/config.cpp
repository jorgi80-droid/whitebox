#include "config.h"

// #include "core/math.h"
#include <filesystem>
#include <fstream>

#include "app_event.h"
#include "core/debug.h"
#include "engine/audio_io.h"
#include "engine/audio_io_logic.h"
#include "engine/engine.h"
#include "extern/json.hpp"
#include "path_def.h"
#include "ui/browser.h"

namespace wb {

static nlohmann::ordered_json settings;

AudioIOType g_audio_io_type{};
AudioDeviceProperties g_output_device_properties{};
AudioDeviceProperties g_input_device_properties{};
AudioDeviceSampleRate g_audio_sample_rate{};
AudioFormat g_audio_output_format{};
AudioFormat g_audio_input_format{};
uint32_t g_audio_buffer_size = 128;
bool g_audio_exclusive_mode = false;

void load_settings_data() {
  Log::info("Loading user settings...");

  if (!std::filesystem::is_directory(path_def::wbpath)) {
    std::filesystem::create_directory(path_def::wbpath);
  }

  if (!std::filesystem::exists(path_def::settings_json_path)) {
    Log::info("Creating default settings...");
    load_default_settings();
    return;
  }

  std::ifstream settings_file(path_def::settings_json_path);
  if (!settings_file.is_open()) {
    Log::error("Cannot read settings file. Creating default settings...");
    load_default_settings();
    return;
  }

  settings = nlohmann::ordered_json::parse(settings_file, nullptr, false);
  if (settings.is_discarded()) {
    Log::error("Cannot parse settings file. Creating default settings...");
    load_default_settings();
    return;
  }

  AudioDeviceID output_device_id = 0;
  AudioDeviceID input_device_id = 0;
  if (settings.contains("audio") && settings["audio"].is_object()) {
    nlohmann::ordered_json& audio = settings["audio"];

#if defined(WB_PLATFORM_WINDOWS)
    AudioIOType default_type = AudioIOType::WASAPI;
#elif defined(WB_PLATFORM_LINUX)
    AudioIOType default_type = AudioIOType::PulseAudio;
#else
    AudioIOType default_type = AudioIOType::WASAPI;
#endif
    g_audio_io_type = default_type;
    if (audio.contains("type") && audio["type"].is_string()) {
      std::string audio_io_type_str = audio["type"].get<std::string>();
      if (audio_io_type_str == "wasapi") {
        g_audio_io_type = AudioIOType::WASAPI;
      } else if (audio_io_type_str == "pulseaudio") {
        g_audio_io_type = AudioIOType::PulseAudio;
      }
    }
    // Wrong-typed values in a hand-edited settings file must fall
    // back, not throw out of startup (WB-015).
    if (audio.contains("output_device_id") && audio["output_device_id"].is_number_unsigned())
      output_device_id = audio["output_device_id"].get<AudioDeviceID>();
    if (audio.contains("input_device_id") && audio["input_device_id"].is_number_unsigned())
      input_device_id = audio["input_device_id"].get<AudioDeviceID>();
    if (audio.contains("buffer_size") && audio["buffer_size"].is_number_unsigned()) {
      uint32_t size = audio["buffer_size"].get<uint32_t>();
      if (size >= 16 && size <= 16384)
        g_audio_buffer_size = size;
    }
    if (audio.contains("sample_rate") && audio["sample_rate"].is_number_unsigned()) {
      uint32_t sample_rate_value = audio["sample_rate"].get<uint32_t>();
      if (is_supported_sample_rate_value(sample_rate_value)) {
        for (auto rate : compatible_sample_rates) {
          if (rate.first == sample_rate_value)
            g_audio_sample_rate = rate.second;
        }
      }
    }
    if (audio.contains("exclusive_mode") && audio["exclusive_mode"].is_boolean())
      g_audio_exclusive_mode = audio["exclusive_mode"].get<bool>();
    if (audio.contains("input_format") && audio["input_format"].is_string()) {
      AudioFormat format = audio_format_from_settings_name(audio["input_format"].get<std::string>());
      if (format != AudioFormat::Unknown)
        g_audio_input_format = format;
    }
    if (audio.contains("output_format") && audio["output_format"].is_string()) {
      AudioFormat format = audio_format_from_settings_name(audio["output_format"].get<std::string>());
      if (format != AudioFormat::Unknown)
        g_audio_output_format = format;
    }
  }

  if (settings.contains("user_dirs")) {
    nlohmann::ordered_json& user_dirs = settings["user_dirs"];
    if (user_dirs.is_array()) {
      for (auto& dir : user_dirs) {
        if (dir.is_string()) {
          g_browser.add_directory(dir.get<std::string>());
        }
      }
      g_browser.sort_directory();
    }
  }

  init_audio_io(g_audio_io_type);
  if (!g_audio_io) {
    Log::error("Audio I/O unavailable; keeping saved device choices");
    return;
  }
  uint32_t output_device_idx = g_audio_io->get_output_device_index(output_device_id);
  uint32_t input_device_idx = g_audio_io->get_input_device_index(input_device_id);
  g_output_device_properties = output_device_idx != WB_INVALID_AUDIO_DEVICE_INDEX
                                   ? g_audio_io->get_output_device_properties(output_device_idx)
                                   : g_audio_io->default_output_device;
  g_input_device_properties = input_device_idx != WB_INVALID_AUDIO_DEVICE_INDEX
                                  ? g_audio_io->get_input_device_properties(input_device_idx)
                                  : g_audio_io->default_input_device;
  shutdown_audio_io();
}

void load_default_settings() {
#if defined(WB_PLATFORM_WINDOWS)
  g_audio_io_type = AudioIOType::WASAPI;
#elif defined(WB_PLATFORM_LINUX)
  g_audio_io_type = AudioIOType::PulseAudio;
#else
  // ..
#endif

  init_audio_io(g_audio_io_type);
  if (!g_audio_io)
    return;
  g_output_device_properties = g_audio_io->default_output_device;
  g_input_device_properties = g_audio_io->default_input_device;
  g_audio_io->open_device(g_output_device_properties.id, g_input_device_properties.id);

  g_audio_sample_rate = g_audio_io->shared_mode_sample_rate;
  g_audio_input_format = g_audio_io->shared_mode_input_format;
  g_audio_output_format = g_audio_io->shared_mode_output_format;

  static constexpr uint32_t default_buffer_size = 512;
  uint32_t sample_rate_value = get_sample_rate_value(g_audio_sample_rate);
  uint32_t min_buffer_size = period_to_buffer_size(g_audio_io->min_period, sample_rate_value);
  g_audio_buffer_size = align_buffer_size_up(
      default_buffer_size > min_buffer_size ? default_buffer_size : min_buffer_size, g_audio_io->buffer_alignment);

  g_audio_io->close_device();
  shutdown_audio_io();
}

void save_settings_data() {
  Log::info("Saving user settings...");

  if (!std::filesystem::is_directory(path_def::wbpath)) {
    std::filesystem::create_directory(path_def::wbpath);
  }

  settings["version"] = "0.0.2";

  switch (g_audio_io_type) {
#ifdef WB_PLATFORM_WINDOWS
    case AudioIOType::WASAPI: settings["audio"]["type"] = "wasapi"; break;
#endif
#ifdef WB_PLATFORM_LINUX
    case AudioIOType::PulseAudio: settings["audio"]["type"] = "pulseaudio"; break;
#endif
    default: break;
  }

  uint32_t sample_rate_value = get_sample_rate_value(g_audio_sample_rate);
  settings["audio"]["output_device_id"] = g_output_device_properties.id;
  settings["audio"]["input_device_id"] = g_input_device_properties.id;
  settings["audio"]["buffer_size"] = g_audio_buffer_size;
  settings["audio"]["sample_rate"] = sample_rate_value;
  settings["audio"]["exclusive_mode"] = g_audio_exclusive_mode;
  settings["audio"]["input_format"] = audio_format_settings_name(g_audio_input_format);
  settings["audio"]["output_format"] = audio_format_settings_name(g_audio_output_format);

  std::vector<std::string> user_dirs;
  user_dirs.reserve(g_browser.directories.size());
  for (const auto& dir : g_browser.directories) {
    user_dirs.push_back(dir.first->generic_string());
  }
  settings["user_dirs"] = user_dirs;

  std::ofstream settings_file(path_def::settings_json_path);
  if (settings_file.is_open()) {
    settings_file << settings.dump(2) << std::endl;
  } else {
    Log::error("Cannot write settings file");
  }
}

void start_audio_engine() {
  shutdown_audio_io();
  init_audio_io(g_audio_io_type);
  if (!g_audio_io) {
    Log::error("Audio I/O unavailable; engine not started");
    return;
  }
  if (!g_audio_io->open_device(g_output_device_properties.id, g_input_device_properties.id)) {
    // Fall back to the system defaults, then to output-only: a
    // missing input must not silence playback.
    g_input_device_properties = g_audio_io->default_input_device;
    g_output_device_properties = g_audio_io->default_output_device;
    if (!g_audio_io->open_device(g_output_device_properties.id, g_input_device_properties.id) &&
        !g_audio_io->open_device(g_output_device_properties.id, 0)) {
      Log::error("Cannot open any audio device");
      return;
    }
  }

  g_audio_io->set_on_device_removed_cb(
      [](void* userdata) { app_event_push(AppEvent::audio_device_removed_event, nullptr, 0); });

  auto apply_shared = []() {
    g_audio_output_format = g_audio_io->shared_mode_output_format;
    g_audio_input_format = g_audio_io->shared_mode_input_format;
    g_audio_sample_rate = g_audio_io->shared_mode_sample_rate;
  };
  if (!g_audio_exclusive_mode || !g_audio_io->exclusive_mode_support()) {
    g_audio_exclusive_mode = false;
    apply_shared();
  }

  auto try_start = []() -> bool {
    uint32_t sample_rate_value = get_sample_rate_value(g_audio_sample_rate);
    if (sample_rate_value == 0)
      return false;
    uint32_t min_buffer_size = period_to_buffer_size(g_audio_io->min_period, sample_rate_value);
    if (g_audio_buffer_size < min_buffer_size)
      g_audio_buffer_size = min_buffer_size;
    // Align UP: rounding down can drop below the device minimum.
    g_audio_buffer_size = align_buffer_size_up(g_audio_buffer_size, g_audio_io->buffer_alignment);
    g_engine.set_audio_channel_config(2, 2, g_audio_buffer_size, sample_rate_value);
    return g_audio_io->start(
        &g_engine,
        g_audio_exclusive_mode,
        g_audio_buffer_size,
        g_audio_input_format,
        g_audio_output_format,
        g_audio_sample_rate,
        AudioThreadPriority::Highest);
  };

  if (try_start())
    return;

  if (g_audio_exclusive_mode) {
    // Exclusive was rejected by the device: fall back to shared for
    // this session instead of leaving the DAW silent, and say so.
    Log::error("Exclusive mode start failed; falling back to shared mode");
    g_audio_exclusive_mode = false;
    apply_shared();
    if (try_start())
      return;
  }

  // Shared start can still fail on an input/output rate mismatch:
  // retry output-only so playback works and recording is the only
  // thing lost, loudly.
  Log::error("Audio start failed; retrying output-only on the default device");
  shutdown_audio_io();
  init_audio_io(g_audio_io_type);
  if (!g_audio_io)
    return;
  g_output_device_properties = g_audio_io->default_output_device;
  g_input_device_properties = {};
  g_audio_exclusive_mode = false;
  if (!g_audio_io->open_device(g_output_device_properties.id, 0))
    return;
  g_audio_io->set_on_device_removed_cb(
      [](void* userdata) { app_event_push(AppEvent::audio_device_removed_event, nullptr, 0); });
  apply_shared();
  if (!try_start())
    Log::error("Audio engine could not be started");
}

void pause_audio_engine() {
  // No separate pause state in the backends: pausing stops the
  // stream and device; start_audio_engine() resumes.
  stop_audio_engine();
}

void stop_audio_engine() {
  shutdown_audio_io();
}

}  // namespace wb
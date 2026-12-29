#include "settings.h"

#include <fmt/format.h>
#include <imgui.h>

#include "app_event.h"
#include "config.h"
#include "engine/audio_io.h"
#include "engine/asio_logic.h"
#include "engine/audio_io_logic.h"
#include "window.h"

static const char* io_types[] = {
  "Windows Core Audio (WASAPI)",
  "ASIO (recommended for DAW)",
  "CoreAudio",
  "PulseAudio",
};

static const char* sample_rates[] = {
  "44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz", "176400 Hz", "192000 Hz",
};

namespace wb {
void SettingsWindow::render() {
  ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Settings", &g_settings_window_open, ImGuiWindowFlags_NoDocking)) {
    ImGui::End();
    return;
  }

  if (ImGui::BeginTabBar("settings_tab")) {
    if (ImGui::BeginTabItem("General")) {
      ImGui::Button("Test");
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem("Audio")) {
      if (!g_audio_io) {
        ImGui::TextUnformatted("Audio I/O unavailable");
        ImGui::EndTabItem();
        ImGui::EndTabBar();
        ImGui::End();
        return;
      }
      uint32_t io_type_index = static_cast<uint32_t>(g_audio_io_type);
      const char* io_type_preview = io_types[io_type_index];
      const AudioDeviceProperties& current_output_devprop = g_output_device_properties;
      const AudioDeviceProperties& current_input_devprop = g_input_device_properties;
      bool audio_io_type_changed = false;
      bool audio_settings_changed = false;

      if (ImGui::BeginCombo("Type", io_type_preview)) {
        for (uint32_t i = 0; i < IM_ARRAYSIZE(io_types); i++) {
          AudioIOType type = static_cast<AudioIOType>(i);

          // Skip unsupported platform audio I/O
#if defined(WB_PLATFORM_WINDOWS)
          if (type != AudioIOType::WASAPI && type != AudioIOType::ASIO)
            continue;
#elif defined(WB_PLATFORM_LINUX)
          if (type != AudioIOType::PulseAudio)
            continue;
#endif
          const bool is_selected = i == io_type_index;
          if (ImGui::Selectable(io_types[i], is_selected)) {
            if (!is_selected)
              audio_settings_changed = true;
            g_audio_io_type = static_cast<AudioIOType>(i);
          }
          if (is_selected)
            ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
      }

      bool is_asio = g_audio_io_type == AudioIOType::ASIO;
      if (is_asio) {
        // One ASIO driver serves input and output together.
        if (g_audio_io->get_output_device_count() == 0) {
          ImGui::TextUnformatted("No ASIO driver found. Install your interface driver, ASIO4ALL, or FlexASIO.");
        } else if (ImGui::BeginCombo("ASIO Driver", current_output_devprop.name)) {
          for (uint32_t i = 0; i < g_audio_io->get_output_device_count(); i++) {
            const AudioDeviceProperties& device_properties = g_audio_io->get_output_device_properties(i);
            const bool is_selected = device_properties.id == g_output_device_properties.id;
            if (ImGui::Selectable(device_properties.name, is_selected)) {
              if (!is_selected)
                audio_settings_changed = true;
              g_output_device_properties = device_properties;
              g_input_device_properties = device_properties;
            }
            if (is_selected)
              ImGui::SetItemDefaultFocus();
          }
          ImGui::EndCombo();
        }
        if (ImGui::Button("ASIO Control Panel")) {
          if (!g_audio_io->open_control_panel())
            ImGui::OpenPopup("asio_panel_failed");
        }
        if (ImGui::BeginPopup("asio_panel_failed")) {
          ImGui::TextUnformatted("Driver control panel could not be opened.");
          ImGui::EndPopup();
        }
      }

      if (!is_asio && ImGui::BeginCombo("Input", current_input_devprop.name)) {
        for (uint32_t i = 0; i < g_audio_io->get_input_device_count(); i++) {
          const AudioDeviceProperties& device_properties = g_audio_io->get_input_device_properties(i);
          const bool is_selected = device_properties.id == g_input_device_properties.id;

          if (ImGui::Selectable(device_properties.name, is_selected)) {
            if (!is_selected)
              audio_settings_changed = true;
            g_input_device_properties = device_properties;
          }

          if (is_selected)
            ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
      }

      if (!is_asio && ImGui::BeginCombo("Output", current_output_devprop.name)) {
        for (uint32_t i = 0; i < g_audio_io->get_output_device_count(); i++) {
          const AudioDeviceProperties& device_properties = g_audio_io->get_output_device_properties(i);
          const bool is_selected = device_properties.id == g_output_device_properties.id;

          if (ImGui::Selectable(device_properties.name, is_selected)) {
            if (!is_selected)
              audio_settings_changed = true;
            g_output_device_properties = device_properties;
          }

          if (is_selected)
            ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
      }

      if (g_audio_io->is_open()) {
        uint32_t current_sample_rate_idx = (uint32_t)g_audio_sample_rate < (uint32_t)AudioDeviceSampleRate::Max ? (uint32_t)g_audio_sample_rate : 1;
        uint32_t current_input_format = (uint32_t)g_audio_input_format;
        uint32_t current_output_format = (uint32_t)g_audio_output_format;
        uint32_t current_buffer_size = g_audio_buffer_size;
        uint32_t current_sample_rate_value = get_sample_rate_value(g_audio_sample_rate);
        const char* input_format_str = get_audio_format_string(g_audio_input_format);
        const char* output_format_str = get_audio_format_string(g_audio_output_format);

        // Exclusive is a real, persisted choice where the backend
        // supports it; elsewhere it stays visibly unavailable.
        bool exclusive_supported = g_audio_io->exclusive_mode_support();
        if (!exclusive_supported)
          g_audio_exclusive_mode = false;
        ImGui::BeginDisabled(!exclusive_supported);
        if (ImGui::Checkbox("Exclusive mode", &g_audio_exclusive_mode))
          audio_settings_changed = true;
        ImGui::EndDisabled();

        if (g_audio_exclusive_mode) {
          if (ImGui::BeginCombo("Input format", input_format_str)) {
            for (uint32_t i = 0; i < (uint32_t)AudioFormat::Max; i++) {
              AudioFormat format = (AudioFormat)i;
              if (!g_audio_io->is_input_format_supported(format))
                continue;
              const bool is_selected = i == current_input_format;
              if (ImGui::Selectable(get_audio_format_string(format), is_selected)) {
                if (!is_selected)
                  audio_settings_changed = true;
                g_audio_input_format = format;
              }
              if (is_selected)
                ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
          }

          if (ImGui::BeginCombo("Output format", output_format_str)) {
            for (uint32_t i = 0; i < (uint32_t)AudioFormat::Max; i++) {
              AudioFormat format = (AudioFormat)i;
              if (!g_audio_io->is_output_format_supported(format))
                continue;
              const bool is_selected = i == current_output_format;
              if (ImGui::Selectable(get_audio_format_string(format), is_selected)) {
                if (!is_selected)
                  audio_settings_changed = true;
                g_audio_output_format = format;
              }
              if (is_selected)
                ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
          }

          if (ImGui::BeginCombo("Sample rate", sample_rates[current_sample_rate_idx])) {
            for (uint32_t i = 0; i < (uint32_t)AudioDeviceSampleRate::Max; i++) {
              if (!g_audio_io->is_sample_rate_supported((AudioDeviceSampleRate)i))
                continue;
              const bool is_selected = i == current_sample_rate_idx;
              if (ImGui::Selectable(sample_rates[i], is_selected)) {
                if (!is_selected)
                  audio_settings_changed = true;
                g_audio_sample_rate = (AudioDeviceSampleRate)i;
              }
              if (is_selected)
                ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
          }
        }

        if (is_asio) {
          if (ImGui::BeginCombo("Sample rate", sample_rates[current_sample_rate_idx])) {
            for (uint32_t i = 0; i < (uint32_t)AudioDeviceSampleRate::Max; i++) {
              if (!g_audio_io->is_sample_rate_supported((AudioDeviceSampleRate)i))
                continue;
              const bool is_selected = i == current_sample_rate_idx;
              if (ImGui::Selectable(sample_rates[i], is_selected)) {
                if (!is_selected)
                  audio_settings_changed = true;
                g_audio_sample_rate = (AudioDeviceSampleRate)i;
              }
              if (is_selected)
                ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
          }
          if (current_sample_rate_value > 0) {
            ImGui::Text(
                "Latency: input %.2f ms / output %.2f ms",
                1000.0 * g_audio_io->input_latency_frames / current_sample_rate_value,
                1000.0 * g_audio_io->output_latency_frames / current_sample_rate_value);
          }
        }

        char tmp[256];
        AudioDevicePeriod current_period = buffer_size_to_period(current_buffer_size, current_sample_rate_value);
        double current_period_ms = period_to_ms(current_period);

        std::snprintf(tmp, sizeof(tmp), "%u (%.2f ms)", current_buffer_size, current_period_ms);

        if (ImGui::BeginCombo("Buffer Size", tmp)) {
          if (is_asio && g_audio_io->max_buffer_frames > 0) {
            // Only sizes the driver accepts, plus its preferred size.
            static constexpr uint32_t standard_sizes[] = { 32, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 2048, 4096 };
            for (uint32_t size : standard_sizes) {
              if (!asio_buffer_size_valid(size, g_audio_io->min_buffer_frames, g_audio_io->max_buffer_frames,
                                           g_audio_io->preferred_buffer_frames, g_audio_io->buffer_granularity))
                continue;
              const bool is_selected = size == current_buffer_size;
              double period_ms = period_to_ms(buffer_size_to_period(size, current_sample_rate_value));
              std::snprintf(
                  tmp, sizeof(tmp), "%u (%.2f ms)%s", size, period_ms,
                  size == g_audio_io->preferred_buffer_frames ? " preferred" : "");
              if (ImGui::Selectable(tmp, is_selected)) {
                if (!is_selected)
                  audio_settings_changed = true;
                g_audio_buffer_size = size;
              }
              if (is_selected)
                ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
          } else {
          uint32_t alignment = g_audio_io->buffer_alignment == 0 ? 1 : g_audio_io->buffer_alignment;
          uint32_t min_buffer_size = align_buffer_size_up(
              period_to_buffer_size(g_audio_io->min_period, current_sample_rate_value), alignment);
          if (min_buffer_size == 0)
            min_buffer_size = alignment;

          while (min_buffer_size <= 4096) {
            const bool is_selected = min_buffer_size == current_buffer_size;
            double period_ms = period_to_ms(buffer_size_to_period(min_buffer_size, current_sample_rate_value));

            std::snprintf(tmp, sizeof(tmp), "%u (%.2f ms)", min_buffer_size, period_ms);

            if (ImGui::Selectable(tmp, is_selected)) {
              if (!is_selected)
                audio_settings_changed = true;
              g_audio_buffer_size = min_buffer_size;
            }
            if (is_selected)
              ImGui::SetItemDefaultFocus();

            min_buffer_size = next_buffer_size(min_buffer_size, alignment);
          }

          ImGui::EndCombo();
          }
        }
      }

      if (audio_settings_changed) {
        app_event_push(AppEvent::audio_settings_changed);
      }

      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem("MIDI")) {
      ImGui::Button("TODO");
      ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
  }

  ImGui::End();
}

SettingsWindow g_settings;
}  // namespace wb
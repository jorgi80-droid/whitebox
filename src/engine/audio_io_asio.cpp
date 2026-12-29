#include "audio_io.h"

#ifdef WB_PLATFORM_WINDOWS

// ASIO host backend (WB-018).
//
// Architecture choice, per the user's criteria (widest compatibility,
// light, full function): ASIO is the primary DAW driver on Windows
// because vendor drivers, ASIO4ALL and FlexASIO all expose the same
// low-latency, buffer-controlled, multichannel interface with a
// control panel. WASAPI exclusive/shared stays as the automatic
// fallback in config.cpp when no ASIO driver exists or init fails,
// so Whitebox still runs on every Windows machine. WDM-KS and
// DirectSound were rejected: KS is brittle across devices and
// DirectSound has no low-latency monitoring path worth keeping.
//
// Licence: no Steinberg ASIO SDK code, headers, or binaries are used
// or distributed. The declarations below are the minimal public host
// ABI (registry layout, COM vtable order, sample-type ids) written
// for Whitebox; drivers themselves are loaded from the user's system.

#include <windows.h>
#include <objbase.h>
#include <unknwn.h>

#include <atomic>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "core/audio_buffer.h"
#include "core/debug.h"
#include "engine/asio_logic.h"
#include "engine/engine.h"

namespace wb {
namespace {

// ---- Minimal ASIO host ABI -------------------------------------------

using ASIOBool = long;
using ASIOError = long;
using ASIOSampleRate = double;

constexpr ASIOError kAseOk = 0;

struct ASIOSamples {
  unsigned long hi;
  unsigned long lo;
};
using ASIOTimeStamp = ASIOSamples;

struct ASIOChannelInfo {
  long channel;
  ASIOBool is_input;
  ASIOBool is_active;
  long channel_group;
  long type;
  char name[32];
};

struct ASIOBufferInfo {
  ASIOBool is_input;
  long channel_num;
  void* buffers[2];
};

struct ASIOClockSource {
  long index;
  long associated_channel;
  long associated_group;
  ASIOBool is_current_source;
  char name[32];
};

// Opaque to us: the driver owns this block and only expects the
// pointer back from bufferSwitchTimeInfo.
struct ASIOTime {
  double reserved[4];
  struct {
    double speed;
    ASIOSamples time_code_samples;
    unsigned long flags;
    char future[64];
  } time_code;
  struct {
    double speed;
    ASIOTimeStamp system_time;
    ASIOSamples sample_position;
    double sample_rate;
    unsigned long flags;
    char reserved[12];
  } time_info;
};

struct ASIOCallbacks {
  void (*buffer_switch)(long double_buffer_index, ASIOBool direct_process);
  void (*sample_rate_did_change)(ASIOSampleRate sample_rate);
  long (*asio_message)(long selector, long value, void* message, double* opt);
  ASIOTime* (*buffer_switch_time_info)(ASIOTime* params, long double_buffer_index, ASIOBool direct_process);
};

// asioMessage selectors we answer.
constexpr long kAsioSelectorSupported = 1;
constexpr long kAsioEngineVersion = 2;
constexpr long kAsioResetRequest = 3;
constexpr long kAsioBufferSizeChange = 4;
constexpr long kAsioResyncRequest = 5;
constexpr long kAsioLatenciesChanged = 6;
constexpr long kAsioSupportsTimeInfo = 7;
constexpr long kAsioSupportsTimeCode = 8;
constexpr long kAsioOverload = 15;

struct IASIO : public IUnknown {
  virtual ASIOBool init(void* sys_ref) = 0;
  virtual void get_driver_name(char* name) = 0;
  virtual long get_driver_version() = 0;
  virtual void get_error_message(char* string) = 0;
  virtual ASIOError start() = 0;
  virtual ASIOError stop() = 0;
  virtual ASIOError get_channels(long* num_input, long* num_output) = 0;
  virtual ASIOError get_latencies(long* input_latency, long* output_latency) = 0;
  virtual ASIOError get_buffer_size(long* min_size, long* max_size, long* preferred_size, long* granularity) = 0;
  virtual ASIOError can_sample_rate(ASIOSampleRate sample_rate) = 0;
  virtual ASIOError get_sample_rate(ASIOSampleRate* sample_rate) = 0;
  virtual ASIOError set_sample_rate(ASIOSampleRate sample_rate) = 0;
  virtual ASIOError get_clock_sources(ASIOClockSource* clocks, long* num_sources) = 0;
  virtual ASIOError set_clock_source(long reference) = 0;
  virtual ASIOError get_sample_position(ASIOSamples* sample_position, ASIOTimeStamp* time_stamp) = 0;
  virtual ASIOError get_channel_info(ASIOChannelInfo* info) = 0;
  virtual ASIOError create_buffers(
      ASIOBufferInfo* buffer_infos, long num_channels, long buffer_size, ASIOCallbacks* callbacks) = 0;
  virtual ASIOError dispose_buffers() = 0;
  virtual ASIOError control_panel() = 0;
  virtual ASIOError future(long selector, void* opt) = 0;
  virtual ASIOError output_ready() = 0;
};

struct AsioDriverEntry {
  AudioDeviceProperties properties{};
  std::string registry_name;
  std::string clsid;
};

AudioFormat asio_type_to_audio_format(long type) {
  switch (type) {
    case AsioInt16LSB:
    case AsioInt16MSB: return AudioFormat::I16;
    case AsioInt24LSB:
    case AsioInt24MSB: return AudioFormat::I24;
    case AsioInt32LSB24:
    case AsioInt32MSB24: return AudioFormat::I24_X8;
    case AsioInt32LSB:
    case AsioInt32MSB: return AudioFormat::I32;
    case AsioFloat32LSB:
    case AsioFloat32MSB: return AudioFormat::F32;
    case AsioFloat64LSB:
    case AsioFloat64MSB: return AudioFormat::F64;
    default: return AudioFormat::Unknown;
  }
}

std::string registry_string(HKEY key, const char* value_name) {
  char buffer[512]{};
  DWORD size = sizeof(buffer) - 1;
  DWORD type = 0;
  if (RegQueryValueExA(key, value_name, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size) != ERROR_SUCCESS)
    return {};
  if (type != REG_SZ && type != REG_EXPAND_SZ)
    return {};
  buffer[sizeof(buffer) - 1] = '\0';
  return buffer;
}

struct AudioIOASIO;

AudioIOASIO* g_asio_instance = nullptr;

struct AudioIOASIO : public AudioIO {
  std::vector<AsioDriverEntry> drivers;
  IASIO* driver = nullptr;
  bool driver_initialized = false;
  bool buffers_created = false;
  std::atomic_bool running{ false };
  std::atomic_bool reset_requested{ false };
  Engine* current_engine = nullptr;
  uint32_t stream_buffer_size = 0;
  double stream_sample_rate = 48000.0;
  long num_input_channels = 0;
  long num_output_channels = 0;
  // Stereo engine routing: first two channels each way for now;
  // wider routing is recorded as a remainder in BUGS.md.
  static constexpr uint32_t kEngineChannels = 2;
  ASIOBufferInfo buffer_infos[kEngineChannels * 2]{};
  long input_types[kEngineChannels]{};
  long output_types[kEngineChannels]{};
  uint32_t active_inputs = 0;
  uint32_t active_outputs = 0;
  bool output_ready_supported = false;
  ASIOCallbacks callbacks{};
  // Allocated in start() before createBuffers, so the driver
  // callback never allocates, locks, or logs (WB-014).
  AudioBuffer<float> input_buffer;
  AudioBuffer<float> output_buffer;

  ~AudioIOASIO() override {
    close_device();
    if (g_asio_instance == this)
      g_asio_instance = nullptr;
  }

  bool exclusive_mode_support() override {
    // ASIO is inherently exclusive to the driver; there is no
    // shared/exclusive choice to offer, and format/rate are the
    // driver's, so the WASAPI exclusive UI stays off here.
    return false;
  }
  bool shared_mode_support() override {
    return true;
  }

  bool rescan_devices() override {
    drivers.clear();
    input_device_count = 0;
    output_device_count = 0;
    default_input_device = {};
    default_output_device = {};

    HKEY asio_key = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO", 0, KEY_READ, &asio_key) != ERROR_SUCCESS) {
      Log::info("ASIO: no drivers registered under HKLM\\SOFTWARE\\ASIO");
      return true;  // zero drivers is a normal state; caller falls back
    }
    for (DWORD index = 0;; index++) {
      char name[256]{};
      DWORD name_size = sizeof(name);
      LONG result = RegEnumKeyExA(asio_key, index, name, &name_size, nullptr, nullptr, nullptr, nullptr);
      if (result == ERROR_NO_MORE_ITEMS)
        break;
      if (result != ERROR_SUCCESS)
        continue;
      HKEY driver_key = nullptr;
      if (RegOpenKeyExA(asio_key, name, 0, KEY_READ, &driver_key) != ERROR_SUCCESS)
        continue;
      std::string clsid = registry_string(driver_key, "CLSID");
      std::string description = registry_string(driver_key, "Description");
      RegCloseKey(driver_key);
      if (!asio_clsid_string_valid(clsid))
        continue;
      AsioDriverEntry entry;
      entry.registry_name = name;
      entry.clsid = clsid;
      entry.properties.id = asio_driver_id(name, clsid);
      entry.properties.io_type = AudioIOType::ASIO;
      const std::string& display = description.empty() ? entry.registry_name : description;
      std::snprintf(entry.properties.name, sizeof(entry.properties.name), "%s", display.c_str());
      drivers.push_back(entry);
    }
    RegCloseKey(asio_key);

    input_device_count = output_device_count = (uint32_t)drivers.size();
    if (!drivers.empty()) {
      default_output_device = drivers[0].properties;
      default_output_device.type = AudioDeviceType::Output;
      default_input_device = drivers[0].properties;
      default_input_device.type = AudioDeviceType::Input;
    }
    Log::info("ASIO: {} driver(s) registered", drivers.size());
    return true;
  }

  uint32_t find_index(AudioDeviceID id) const {
    if (id == 0)
      return WB_INVALID_AUDIO_DEVICE_INDEX;
    for (uint32_t i = 0; i < drivers.size(); i++) {
      if (drivers[i].properties.id == id)
        return i;
    }
    return WB_INVALID_AUDIO_DEVICE_INDEX;
  }
  uint32_t get_input_device_index(AudioDeviceID id) const override {
    return find_index(id);
  }
  uint32_t get_output_device_index(AudioDeviceID id) const override {
    return find_index(id);
  }
  const AudioDeviceProperties& get_input_device_properties(uint32_t idx) const override {
    static const AudioDeviceProperties empty{};
    return idx < drivers.size() ? drivers[idx].properties : empty;
  }
  const AudioDeviceProperties& get_output_device_properties(uint32_t idx) const override {
    static const AudioDeviceProperties empty{};
    return idx < drivers.size() ? drivers[idx].properties : empty;
  }

  void release_driver() {
    if (!driver)
      return;
    if (running.load(std::memory_order_relaxed)) {
      driver->stop();
      running.store(false, std::memory_order_relaxed);
    }
    if (buffers_created) {
      driver->dispose_buffers();
      buffers_created = false;
    }
    driver->Release();
    driver = nullptr;
    driver_initialized = false;
  }

  bool open_device(AudioDeviceID output_device_id, AudioDeviceID input_device_id) override {
    close_device();
    // One ASIO driver serves both directions; the output choice
    // wins, the input choice is the fallback.
    uint32_t index = find_index(output_device_id);
    if (index == WB_INVALID_AUDIO_DEVICE_INDEX)
      index = find_index(input_device_id);
    if (index == WB_INVALID_AUDIO_DEVICE_INDEX && !drivers.empty())
      index = 0;
    if (index == WB_INVALID_AUDIO_DEVICE_INDEX) {
      Log::error("ASIO: no driver available");
      return false;
    }
    const AsioDriverEntry& entry = drivers[index];

    CLSID clsid{};
    std::wstring wide_clsid(entry.clsid.begin(), entry.clsid.end());
    if (FAILED(CLSIDFromString(wide_clsid.c_str(), &clsid))) {
      Log::error("ASIO: bad CLSID for driver {}", entry.registry_name);
      return false;
    }
    // ASIO drivers register their class id as their interface id.
    void* instance = nullptr;
    HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, &instance);
    if (FAILED(hr) || !instance) {
      Log::error("ASIO: cannot create driver {} (hr {:#x})", entry.registry_name, (unsigned)hr);
      return false;
    }
    driver = static_cast<IASIO*>(instance);
    HWND window = GetForegroundWindow();
    if (!driver->init(window)) {
      char message[128]{};
      driver->get_error_message(message);
      Log::error("ASIO: init failed for {}: {}", entry.registry_name, message);
      release_driver();
      return false;
    }
    driver_initialized = true;

    long inputs = 0, outputs = 0;
    if (driver->get_channels(&inputs, &outputs) != kAseOk || outputs <= 0) {
      Log::error("ASIO: driver {} reports no output channels", entry.registry_name);
      release_driver();
      return false;
    }
    num_input_channels = inputs < 0 ? 0 : inputs;
    num_output_channels = outputs;
    max_input_channel_count = (int32_t)num_input_channels;
    max_output_channel_count = (int32_t)num_output_channels;

    long min_size = 0, max_size = 0, preferred = 0, granularity = 0;
    if (driver->get_buffer_size(&min_size, &max_size, &preferred, &granularity) != kAseOk || preferred <= 0) {
      Log::error("ASIO: driver {} reports no usable buffer size", entry.registry_name);
      release_driver();
      return false;
    }
    min_buffer_frames = min_size > 0 ? (uint32_t)min_size : (uint32_t)preferred;
    max_buffer_frames = max_size > 0 ? (uint32_t)max_size : (uint32_t)preferred;
    preferred_buffer_frames = (uint32_t)preferred;
    buffer_granularity = (int32_t)granularity;
    buffer_alignment = granularity > 1 ? (uint32_t)granularity : 1;

    ASIOSampleRate rate = 0;
    if (driver->get_sample_rate(&rate) == kAseOk && rate > 0) {
      stream_sample_rate = rate;
      for (auto candidate : compatible_sample_rates) {
        if (double(candidate.first) == rate)
          shared_mode_sample_rate = candidate.second;
      }
    }
    min_period = buffer_size_to_period(min_buffer_frames, (uint32_t)stream_sample_rate);

    // Supported rates/formats for the Settings UI.
    exclusive_sample_rate_bit_flags = 0;
    for (auto candidate : compatible_sample_rates) {
      if (driver->can_sample_rate(double(candidate.first)) == kAseOk)
        exclusive_sample_rate_bit_flags |= 1U << (uint32_t)candidate.second;
    }
    active_inputs = num_input_channels > 0 ? kEngineChannels : 0;
    if ((long)active_inputs > num_input_channels)
      active_inputs = (uint32_t)num_input_channels;
    active_outputs = num_output_channels >= (long)kEngineChannels ? kEngineChannels : (uint32_t)num_output_channels;
    shared_mode_input_format = AudioFormat::Unknown;
    shared_mode_output_format = AudioFormat::Unknown;
    for (uint32_t i = 0; i < active_inputs; i++) {
      ASIOChannelInfo info{};
      info.channel = (long)i;
      info.is_input = 1;
      if (driver->get_channel_info(&info) == kAseOk) {
        input_types[i] = info.type;
        if (i == 0)
          shared_mode_input_format = asio_type_to_audio_format(info.type);
      }
    }
    for (uint32_t i = 0; i < active_outputs; i++) {
      ASIOChannelInfo info{};
      info.channel = (long)i;
      info.is_input = 0;
      if (driver->get_channel_info(&info) == kAseOk) {
        output_types[i] = info.type;
        if (i == 0)
          shared_mode_output_format = asio_type_to_audio_format(info.type);
      }
    }
    if (shared_mode_output_format == AudioFormat::Unknown)
      shared_mode_output_format = AudioFormat::F32;
    if (shared_mode_input_format == AudioFormat::Unknown)
      shared_mode_input_format = shared_mode_output_format;

    long input_latency = 0, output_latency = 0;
    if (driver->get_latencies(&input_latency, &output_latency) == kAseOk) {
      input_latency_frames = input_latency > 0 ? (uint32_t)input_latency : 0;
      output_latency_frames = output_latency > 0 ? (uint32_t)output_latency : 0;
    }

    current_output_device_id = entry.properties.id;
    current_input_device_id = entry.properties.id;
    open = true;
    Log::info(
        "ASIO: opened {} ({} in / {} out, buffer {}-{} pref {}, rate {})",
        entry.registry_name,
        num_input_channels,
        num_output_channels,
        min_buffer_frames,
        max_buffer_frames,
        preferred_buffer_frames,
        stream_sample_rate);
    return true;
  }

  void close_device() override {
    if (!driver && !open)
      return;
    release_driver();
    open = false;
    current_input_device_id = 0;
    current_output_device_id = 0;
    min_period = 0;
    buffer_alignment = 1;
    min_buffer_frames = max_buffer_frames = preferred_buffer_frames = 0;
    buffer_granularity = 0;
    input_latency_frames = output_latency_frames = 0;
  }

  bool open_control_panel() override {
    if (!driver)
      return false;
    return driver->control_panel() == kAseOk;
  }

  bool start(
      Engine* engine,
      bool /*exclusive_mode*/,
      uint32_t buffer_size,
      AudioFormat /*input_format*/,
      AudioFormat /*output_format*/,
      AudioDeviceSampleRate sample_rate,
      AudioThreadPriority /*priority*/) override {
    if (running.load(std::memory_order_relaxed) || !open || !driver || !engine || buffer_size == 0)
      return false;
    uint32_t rate_value = get_sample_rate_value(sample_rate);
    if (rate_value == 0)
      return false;
    if (!asio_buffer_size_valid(buffer_size, min_buffer_frames, max_buffer_frames, preferred_buffer_frames,
                                 buffer_granularity)) {
      Log::error("ASIO: buffer size {} not accepted by driver", buffer_size);
      return false;
    }
    // Sample rate: ask the driver, never assume. On refusal keep
    // the driver's current rate visible to the caller for retry.
    if (double(rate_value) != stream_sample_rate) {
      if (driver->can_sample_rate(double(rate_value)) != kAseOk ||
          driver->set_sample_rate(double(rate_value)) != kAseOk) {
        ASIOSampleRate current = 0;
        if (driver->get_sample_rate(&current) == kAseOk && current > 0) {
          stream_sample_rate = current;
          for (auto candidate : compatible_sample_rates) {
            if (double(candidate.first) == current)
              shared_mode_sample_rate = candidate.second;
          }
        }
        Log::error("ASIO: sample rate {} refused, driver stays at {}", rate_value, stream_sample_rate);
        return false;
      }
      stream_sample_rate = double(rate_value);
    }

    stream_buffer_size = buffer_size;
    current_engine = engine;
    input_buffer = AudioBuffer<float>(buffer_size, kEngineChannels);
    output_buffer = AudioBuffer<float>(buffer_size, kEngineChannels);

    uint32_t count = 0;
    for (uint32_t i = 0; i < active_inputs; i++, count++) {
      buffer_infos[count] = {};
      buffer_infos[count].is_input = 1;
      buffer_infos[count].channel_num = (long)i;
    }
    for (uint32_t i = 0; i < active_outputs; i++, count++) {
      buffer_infos[count] = {};
      buffer_infos[count].is_input = 0;
      buffer_infos[count].channel_num = (long)i;
    }
    callbacks.buffer_switch = &AudioIOASIO::buffer_switch_cb;
    callbacks.sample_rate_did_change = &AudioIOASIO::sample_rate_cb;
    callbacks.asio_message = &AudioIOASIO::message_cb;
    callbacks.buffer_switch_time_info = &AudioIOASIO::buffer_switch_time_info_cb;
    g_asio_instance = this;
    reset_requested.store(false, std::memory_order_relaxed);

    if (driver->create_buffers(buffer_infos, (long)count, (long)buffer_size, &callbacks) != kAseOk) {
      Log::error("ASIO: createBuffers failed");
      return false;
    }
    buffers_created = true;

    long input_latency = 0, output_latency = 0;
    if (driver->get_latencies(&input_latency, &output_latency) == kAseOk) {
      input_latency_frames = input_latency > 0 ? (uint32_t)input_latency : 0;
      output_latency_frames = output_latency > 0 ? (uint32_t)output_latency : 0;
    }
    // outputReady is optional; probe once, then use it per block
    // only when the driver accepts it.
    output_ready_supported = driver->output_ready() == kAseOk;

    running.store(true, std::memory_order_relaxed);
    if (driver->start() != kAseOk) {
      running.store(false, std::memory_order_relaxed);
      driver->dispose_buffers();
      buffers_created = false;
      Log::error("ASIO: start failed");
      return false;
    }
    Log::info(
        "ASIO: started, buffer {} frames ({:.2f} ms), latency in {} / out {} frames",
        buffer_size,
        1000.0 * buffer_size / stream_sample_rate,
        input_latency_frames,
        output_latency_frames);
    return true;
  }

  // Driver realtime thread: no allocation, no lock, no logging.
  void process_block(long double_buffer_index) {
    if (!running.load(std::memory_order_relaxed) || !current_engine)
      return;
    uint32_t index = double_buffer_index == 1 ? 1 : 0;
    input_buffer.clear();
    for (uint32_t ch = 0; ch < active_inputs && ch < kEngineChannels; ch++) {
      const void* src = buffer_infos[ch].buffers[index];
      float* dst = input_buffer.get_write_pointer(ch);
      for (uint32_t i = 0; i < stream_buffer_size; i++)
        dst[i] = asio_sample_to_float(src, (int32_t)input_types[ch], i);
    }
    if (active_inputs == 1) {
      float* left = input_buffer.get_write_pointer(0);
      float* right = input_buffer.get_write_pointer(1);
      std::memcpy(right, left, stream_buffer_size * sizeof(float));
    }
    current_engine->process(input_buffer, output_buffer, stream_sample_rate);
    for (uint32_t ch = 0; ch < active_outputs && ch < kEngineChannels; ch++) {
      void* dst = buffer_infos[active_inputs + ch].buffers[index];
      const float* src = output_buffer.get_read_pointer(ch < output_buffer.n_channels ? ch : 0);
      for (uint32_t i = 0; i < stream_buffer_size; i++)
        asio_float_to_sample(dst, (int32_t)output_types[ch], i, src[i]);
    }
    if (output_ready_supported)
      driver->output_ready();
  }

  static void buffer_switch_cb(long double_buffer_index, ASIOBool) {
    if (g_asio_instance)
      g_asio_instance->process_block(double_buffer_index);
  }
  static ASIOTime* buffer_switch_time_info_cb(ASIOTime* params, long double_buffer_index, ASIOBool direct) {
    buffer_switch_cb(double_buffer_index, direct);
    return params;
  }
  static void sample_rate_cb(ASIOSampleRate rate) {
    if (g_asio_instance && rate > 0) {
      g_asio_instance->stream_sample_rate = rate;
      g_asio_instance->request_restart();
    }
  }
  void request_restart() {
    // Restart through the app event loop, never from the driver
    // thread itself.
    if (!reset_requested.exchange(true, std::memory_order_relaxed) && device_removed_cb)
      device_removed_cb(nullptr);
  }
  static long message_cb(long selector, long value, void*, double*) {
    AudioIOASIO* self = g_asio_instance;
    switch (selector) {
      case kAsioSelectorSupported:
        switch (value) {
          case kAsioEngineVersion:
          case kAsioResetRequest:
          case kAsioBufferSizeChange:
          case kAsioResyncRequest:
          case kAsioLatenciesChanged:
          case kAsioSupportsTimeInfo:
          case kAsioOverload: return 1;
          default: return 0;
        }
      case kAsioEngineVersion: return 2;
      case kAsioResetRequest:
      case kAsioBufferSizeChange:
      case kAsioResyncRequest:
        if (self)
          self->request_restart();
        return 1;
      case kAsioLatenciesChanged: {
        if (self && self->driver) {
          long input_latency = 0, output_latency = 0;
          if (self->driver->get_latencies(&input_latency, &output_latency) == kAseOk) {
            self->input_latency_frames = input_latency > 0 ? (uint32_t)input_latency : 0;
            self->output_latency_frames = output_latency > 0 ? (uint32_t)output_latency : 0;
          }
        }
        return 1;
      }
      case kAsioSupportsTimeInfo: return 1;
      case kAsioSupportsTimeCode: return 0;
      case kAsioOverload: return 1;
      default: return 0;
    }
  }
};

}  // namespace

AudioIO* create_audio_io_asio() {
  AudioIOASIO* audio_io = new (std::nothrow) AudioIOASIO();
  if (!audio_io)
    return nullptr;
  audio_io->rescan_devices();
  g_asio_instance = audio_io;
  return audio_io;
}

}  // namespace wb

#else

namespace wb {
AudioIO* create_audio_io_asio() {
  return nullptr;
}
}  // namespace wb

#endif

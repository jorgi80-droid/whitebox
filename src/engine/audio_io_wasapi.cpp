#include "audio_io.h"

#ifdef WB_PLATFORM_WINDOWS
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <thread>
#include <vector>

#include "core/audio_buffer.h"
#include "core/audio_format_conv.h"
#include "core/core_math.h"
#include "core/debug.h"
#include "engine/audio_io_logic.h"
#include "engine/engine.h"

#ifndef __mmdeviceapi_h__
#include <initguid.h>
#include <mmdeviceapi.h>
#endif

#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>

using namespace Microsoft::WRL;

namespace wb {

struct AudioIOWASAPI;

struct FormatBitSizes {
  GUID subtype;
  WORD bits_per_sample;
  WORD valid_bits_per_sample;
};

inline static FormatBitSizes get_bit_sizes(AudioFormat audio_format) {
  switch (audio_format) {
    case AudioFormat::I8: return { KSDATAFORMAT_SUBTYPE_PCM, 8, 8 };
    case AudioFormat::I16: return { KSDATAFORMAT_SUBTYPE_PCM, 16, 16 };
    case AudioFormat::I24: return { KSDATAFORMAT_SUBTYPE_PCM, 24, 24 };
    case AudioFormat::I24_X8: return { KSDATAFORMAT_SUBTYPE_PCM, 32, 24 };
    case AudioFormat::I32: return { KSDATAFORMAT_SUBTYPE_PCM, 32, 32 };
    case AudioFormat::F32: return { KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 32, 32 };
    default: break;
  }
  return {};
}

inline static WAVEFORMATEXTENSIBLE
to_waveformatex(AudioFormat sample_format, uint32_t sample_rate, uint16_t channels, uint32_t channel_mask) {
  // NOTE: Some drivers do not work with WAVEFORMATEXTENSIBLE!
  auto [format, bits, valid_bits] = get_bit_sizes(sample_format);
  WAVEFORMATEXTENSIBLE waveformat{};

  if (bits <= 24 && channels <= 2) {
    waveformat.Format.wFormatTag = WAVE_FORMAT_PCM;
  } else {
    waveformat.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    waveformat.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  }

  waveformat.Format.nChannels = channels;
  waveformat.Format.nSamplesPerSec = sample_rate;
  waveformat.Format.nBlockAlign = (WORD)(channels * bits / 8);
  waveformat.Format.nAvgBytesPerSec = waveformat.Format.nBlockAlign * sample_rate;
  waveformat.Format.wBitsPerSample = bits;
  waveformat.Samples.wValidBitsPerSample = valid_bits;
  waveformat.SubFormat = format;
  waveformat.dwChannelMask = channel_mask;

  return waveformat;
}

inline static AudioDeviceID get_whitebox_device_id(LPCWSTR device_id) {
  if (!device_id)
    return 0;
  static_assert(sizeof(wchar_t) == sizeof(char16_t), "WASAPI device ids are UTF-16");
  std::wstring_view wide(device_id);
  std::u16string_view utf16((const char16_t*)wide.data(), wide.size());
  // FNV-1a, not std::hash: identical across builds so a saved
  // device choice survives an update (WB-015).
  return stable_audio_device_id(utf16);
}

inline static WaveFormatDesc describe_wave_format(const WAVEFORMATEXTENSIBLE& format) {
  WaveFormatDesc desc;
  desc.is_float = format.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  desc.is_pcm = format.SubFormat == KSDATAFORMAT_SUBTYPE_PCM;
  // Plain WAVE_FORMAT_PCM/FLOAT mix formats carry no valid-bits field.
  if (format.Format.wFormatTag == WAVE_FORMAT_PCM) {
    desc.is_pcm = true;
    desc.is_float = false;
  } else if (format.Format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
    desc.is_float = true;
    desc.is_pcm = false;
  }
  desc.bits_per_sample = format.Format.wBitsPerSample;
  desc.valid_bits_per_sample =
      format.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE ? format.Samples.wValidBitsPerSample : 0;
  desc.channels = format.Format.nChannels;
  desc.sample_rate = format.Format.nSamplesPerSec;
  return desc;
}

struct AudioDeviceWASAPI {
  AudioDeviceProperties properties{};
  uint32_t collection_index = 0;
};

struct EndpointNotificationWASAPI : public IMMNotificationClient {
  AudioIOWASAPI* io{};

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void __RPC_FAR* __RPC_FAR* ppvObject) override;

  ULONG STDMETHODCALLTYPE AddRef(void) override {
    return 1;
  }

  ULONG STDMETHODCALLTYPE Release(void) override {
    return 0;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override;
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) override;
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override;
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId) override;
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key) override;
};

struct ActiveDeviceWASAPI {
  IMMDevice* device{};
  IAudioClient3* client{};
  WAVEFORMATEXTENSIBLE shared_format{};

  UINT default_low_latency_buffer_size = 0;
  UINT min_low_latency_buffer_size = 0;
  UINT max_low_latency_buffer_size = 0;
  UINT low_latency_buffer_alignment = 1;

  AudioDevicePeriod absolute_min_period = 0;
  REFERENCE_TIME default_device_period = 0;
  REFERENCE_TIME min_device_period = 0;

  uint32_t channel_count = 0;
  HANDLE stream_event{};
  HANDLE stop_event{};

  bool open(IMMDevice* new_device);
  void close();
  bool init_stream(
      bool exclusive_mode,
      AudioDevicePeriod period,
      AudioFormat sample_format,
      AudioDeviceSampleRate sample_rate,
      uint16_t channels);
  void wake();
  void stop_stream();
};

struct AudioIOWASAPI : public AudioIO {
  IMMDeviceEnumerator* device_enumerator{};
  EndpointNotificationWASAPI endpoint_notification;
  std::vector<AudioDeviceWASAPI> output_devices;
  std::vector<AudioDeviceWASAPI> input_devices;
  ActiveDeviceWASAPI output;
  ActiveDeviceWASAPI input;
  IAudioRenderClient* render_client{};
  IAudioCaptureClient* capture_client{};
  uint32_t exclusive_output_sample_rate_bit_flags = 0;
  uint32_t exclusive_input_sample_rate_bit_flags = 0;
  mutable std::shared_mutex notification_mutex;

  AudioDevicePeriod stream_period{};
  uint32_t stream_buffer_size{};
  uint32_t maximum_input_buffer_size{};
  uint32_t maximum_output_buffer_size{};
  uint32_t input_channel_mask = 0;
  uint32_t output_channel_mask = 0;
  double stream_sample_rate{};
  AudioFormat input_stream_format{};
  AudioFormat output_stream_format{};
  Engine* current_engine{};
  std::atomic_bool running{ false };
  std::thread audio_thread;

  // Allocated in start() before the thread exists, so the realtime
  // thread itself never allocates (WB-014).
  AudioBuffer<float> input_buffer;
  AudioBuffer<float> output_buffer;
  std::unique_ptr<BYTE[]> input_queue_buffer;
  uint32_t input_queue_capacity = 0;

  virtual ~AudioIOWASAPI();

  bool init();
  bool exclusive_mode_support() override {
    // The exclusive path below is complete (channel count, format
    // probing, settings persistence); the UI enables it on this.
    return true;
  }
  bool shared_mode_support() override {
    return true;
  }

  bool rescan_devices() override {
    std::unique_lock lock(notification_mutex);
    input_devices.clear();
    output_devices.clear();
    default_input_device = {};
    default_output_device = {};
    return scan_audio_endpoints(EDataFlow::eCapture, input_devices) &&
           scan_audio_endpoints(EDataFlow::eRender, output_devices);
  }

  uint32_t get_input_device_index(AudioDeviceID id) const override {
    std::shared_lock lock(notification_mutex);
    return find_device_index(input_devices, id);
  }

  uint32_t get_output_device_index(AudioDeviceID id) const override {
    std::shared_lock lock(notification_mutex);
    return find_device_index(output_devices, id);
  }

  const AudioDeviceProperties& get_input_device_properties(uint32_t idx) const override {
    static const AudioDeviceProperties empty{};
    std::shared_lock lock(notification_mutex);
    return idx < input_devices.size() ? input_devices[idx].properties : empty;
  }

  const AudioDeviceProperties& get_output_device_properties(uint32_t idx) const override {
    static const AudioDeviceProperties empty{};
    std::shared_lock lock(notification_mutex);
    return idx < output_devices.size() ? output_devices[idx].properties : empty;
  }

  bool open_device(AudioDeviceID output_device_id, AudioDeviceID input_device_id) override;
  void close_device() override;
  bool start(
      Engine* engine,
      bool exclusive_mode,
      uint32_t buffer_size,
      AudioFormat input_format,
      AudioFormat output_format,
      AudioDeviceSampleRate sample_rate,
      AudioThreadPriority priority) override;

  bool scan_audio_endpoints(EDataFlow type, std::vector<AudioDeviceWASAPI>& endpoints);
  uint32_t find_device_index(const std::vector<AudioDeviceWASAPI>& devices, AudioDeviceID id) const;
  bool current_devices_present();
  void notify_if_current_device_gone();
  static void audio_thread_runner(AudioIOWASAPI* instance, AudioThreadPriority priority);
};

// ------------------------------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE EndpointNotificationWASAPI::QueryInterface(REFIID riid, void** ppvObject) {
  if (ppvObject == nullptr)
    return E_POINTER;
  if (riid == __uuidof(IMMNotificationClient) || riid == __uuidof(IUnknown))
    *ppvObject = static_cast<IMMNotificationClient*>(this);
  else
    return E_NOINTERFACE;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE EndpointNotificationWASAPI::OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) {
  if (!io || !pwstrDeviceId)
    return S_OK;
  AudioDeviceID id = get_whitebox_device_id(pwstrDeviceId);
  bool is_current = id == io->current_output_device_id || id == io->current_input_device_id;
  io->rescan_devices();
  if (is_current && has_bit(dwNewState, DEVICE_STATE_DISABLED, DEVICE_STATE_NOTPRESENT, DEVICE_STATE_UNPLUGGED)) {
    if (io->device_removed_cb)
      io->device_removed_cb(nullptr);
  } else {
    io->notify_if_current_device_gone();
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE EndpointNotificationWASAPI::OnDeviceAdded(LPCWSTR) {
  if (io)
    io->rescan_devices();
  return S_OK;
}

HRESULT STDMETHODCALLTYPE EndpointNotificationWASAPI::OnDeviceRemoved(LPCWSTR) {
  if (io) {
    io->rescan_devices();
    io->notify_if_current_device_gone();
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE
EndpointNotificationWASAPI::OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) {
  // The chosen device does not follow the system default, but the
  // device list and the recorded default must stay current, and a
  // vanished current device must restart the engine on the fallback.
  if (io) {
    io->rescan_devices();
    io->notify_if_current_device_gone();
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE EndpointNotificationWASAPI::OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) {
  return S_OK;
}

bool AudioIOWASAPI::current_devices_present() {
  std::shared_lock lock(notification_mutex);
  bool output_ok = current_output_device_id == 0 ||
                   find_device_index(output_devices, current_output_device_id) != WB_INVALID_AUDIO_DEVICE_INDEX;
  bool input_ok = current_input_device_id == 0 ||
                  find_device_index(input_devices, current_input_device_id) != WB_INVALID_AUDIO_DEVICE_INDEX;
  return output_ok && input_ok;
}

void AudioIOWASAPI::notify_if_current_device_gone() {
  if (open && !current_devices_present() && device_removed_cb)
    device_removed_cb(nullptr);
}

//

bool ActiveDeviceWASAPI::open(IMMDevice* new_device) {
  if (!new_device)
    return false;
  ComPtr<IMMDevice> active_device(new_device);
  ComPtr<IAudioClient3> new_client;

  HRESULT result = active_device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, (void**)&new_client);
  if (FAILED(result) || !new_client)
    return false;

  AudioClientProperties properties{};
  properties.cbSize = sizeof(AudioClientProperties);
  properties.eCategory = AudioCategory_Media;
  properties.Options |= AUDCLNT_STREAMOPTIONS_RAW;
  properties.Options |= AUDCLNT_STREAMOPTIONS_MATCH_FORMAT;
  // Non-fatal: some drivers reject RAW/MATCH_FORMAT; shared mode
  // still works without them.
  new_client->SetClientProperties(&properties);

  WAVEFORMATEXTENSIBLE* mix_format = nullptr;
  result = new_client->GetMixFormat((WAVEFORMATEX**)&mix_format);
  if (FAILED(result) || !mix_format)
    return false;
  if (mix_format->Format.nChannels == 0 || mix_format->Format.nSamplesPerSec == 0) {
    CoTaskMemFree(mix_format);
    return false;
  }

  result = new_client->GetDevicePeriod(&default_device_period, &min_device_period);
  if (FAILED(result)) {
    CoTaskMemFree(mix_format);
    return false;
  }

  result = new_client->GetSharedModeEnginePeriod(
      (WAVEFORMATEX*)mix_format,
      &default_low_latency_buffer_size,
      &low_latency_buffer_alignment,
      &min_low_latency_buffer_size,
      &max_low_latency_buffer_size);
  if (FAILED(result)) {
    // No low-latency shared period: fall back to the device period
    // so buffer-size selection still has sane bounds.
    uint32_t rate = mix_format->Format.nSamplesPerSec;
    min_low_latency_buffer_size = period_to_buffer_size(min_device_period, rate);
    max_low_latency_buffer_size = period_to_buffer_size(default_device_period, rate);
    default_low_latency_buffer_size = max_low_latency_buffer_size;
    low_latency_buffer_alignment = 1;
  }
  if (low_latency_buffer_alignment == 0)
    low_latency_buffer_alignment = 1;

  AudioDevicePeriod min_low_latency_period =
      buffer_size_to_period(min_low_latency_buffer_size, mix_format->Format.nSamplesPerSec);
  absolute_min_period = std::min(min_low_latency_period, (AudioDevicePeriod)min_device_period);
  device = active_device.Detach();
  client = new_client.Detach();
  shared_format = *mix_format;
  channel_count = mix_format->Format.nChannels;
  CoTaskMemFree(mix_format);
  return true;
}

void ActiveDeviceWASAPI::close() {
  stop_stream();
  if (client) {
    client->Release();
    client = nullptr;
  }
  if (device) {
    device->Release();
    device = nullptr;
  }
  channel_count = 0;
}

bool ActiveDeviceWASAPI::init_stream(
    bool exclusive_mode,
    AudioDevicePeriod period,
    AudioFormat sample_format,
    AudioDeviceSampleRate sample_rate,
    uint16_t channels) {
  if (!device || !client || channels == 0)
    return false;

  DWORD stream_flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
  auto sample_rate_value = compatible_sample_rates[(uint32_t)sample_rate];
  AUDCLNT_SHAREMODE share_mode = exclusive_mode ? AUDCLNT_SHAREMODE_EXCLUSIVE : AUDCLNT_SHAREMODE_SHARED;

  if (exclusive_mode) {
    WAVEFORMATEXTENSIBLE waveformat =
        to_waveformatex(sample_format, sample_rate_value.first, channels, channel_mask_for_count(channels));
    HRESULT result = client->Initialize(share_mode, stream_flags, period, period, (const WAVEFORMATEX*)&waveformat, nullptr);
    if (FAILED(result))
      return false;
    channel_count = channels;
  } else {
    uint32_t buffer_size = period_to_buffer_size(period, sample_rate_value.first);
    HRESULT result;
    if (math::in_range(buffer_size, min_low_latency_buffer_size, max_low_latency_buffer_size) &&
        math::is_multiple_of(buffer_size, low_latency_buffer_alignment)) {
      result =
          client->InitializeSharedAudioStream(stream_flags, buffer_size, (const WAVEFORMATEX*)&shared_format, nullptr);
    } else {
      result = client->Initialize(share_mode, stream_flags, period, 0, (const WAVEFORMATEX*)&shared_format, nullptr);
    }
    if (FAILED(result))
      return false;
    channel_count = shared_format.Format.nChannels;
  }

  stream_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  stop_event = CreateEvent(nullptr, TRUE, FALSE, nullptr);
  if (!stream_event || !stop_event) {
    stop_stream();
    return false;
  }
  if (FAILED(client->SetEventHandle(stream_event))) {
    stop_stream();
    return false;
  }
  return true;
}

void ActiveDeviceWASAPI::wake() {
  if (stop_event)
    SetEvent(stop_event);
  if (stream_event)
    SetEvent(stream_event);
}

void ActiveDeviceWASAPI::stop_stream() {
  if (stream_event) {
    CloseHandle(stream_event);
    stream_event = nullptr;
  }
  if (stop_event) {
    CloseHandle(stop_event);
    stop_event = nullptr;
  }
}

//

AudioIOWASAPI::~AudioIOWASAPI() {
  close_device();
  if (device_enumerator) {
    device_enumerator->UnregisterEndpointNotificationCallback(&endpoint_notification);
    device_enumerator->Release();
    device_enumerator = nullptr;
  }
}

bool AudioIOWASAPI::init() {
  HRESULT result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&device_enumerator));
  if (FAILED(result) || !device_enumerator)
    return false;
  endpoint_notification.io = this;
  result = device_enumerator->RegisterEndpointNotificationCallback(&endpoint_notification);
  if (FAILED(result)) {
    device_enumerator->Release();
    device_enumerator = nullptr;
    return false;
  }
  return rescan_devices();
}

bool AudioIOWASAPI::open_device(AudioDeviceID output_device_id, AudioDeviceID input_device_id) {
  Log::info("Opening audio devices...");
  if (output_device_id == 0 && input_device_id == 0)
    return false;

  // Reset everything a previous open may have left behind.
  max_input_channel_count = 0;
  max_output_channel_count = 0;
  exclusive_sample_rate_bit_flags = 0;
  exclusive_input_format_bit_flags = 0;
  exclusive_output_format_bit_flags = 0;
  exclusive_output_sample_rate_bit_flags = 0;
  exclusive_input_sample_rate_bit_flags = 0;
  input_channel_mask = 0;
  output_channel_mask = 0;
  shared_mode_input_format = AudioFormat::Unknown;
  shared_mode_output_format = AudioFormat::Unknown;
  shared_mode_sample_rate = AudioDeviceSampleRate::Hz48000;

  auto open_one = [this](EDataFlow flow, const std::vector<AudioDeviceWASAPI>& devices, AudioDeviceID id,
                         ActiveDeviceWASAPI& active) -> bool {
    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(device_enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection)) || !collection)
      return false;
    uint32_t index = find_device_index(devices, id);
    if (index == WB_INVALID_AUDIO_DEVICE_INDEX)
      return false;
    UINT count = 0;
    if (FAILED(collection->GetCount(&count)) || devices[index].collection_index >= count)
      return false;
    IMMDevice* device = nullptr;
    if (FAILED(collection->Item(devices[index].collection_index, &device)) || !device)
      return false;
    return active.open(device);
  };

  if (output_device_id != 0 && !open_one(eRender, output_devices, output_device_id, output))
    return false;
  if (input_device_id != 0 && !open_one(eCapture, input_devices, input_device_id, input)) {
    output.close();
    return false;
  }

  current_input_device_id = input_device_id;
  current_output_device_id = output_device_id;
  min_period = 0;
  if (output.client)
    min_period = std::max(min_period, output.absolute_min_period);
  if (input.client)
    min_period = std::max(min_period, input.absolute_min_period);
  uint32_t alignment = 1;
  if (output.client)
    alignment = std::max(alignment, output.low_latency_buffer_alignment);
  if (input.client)
    alignment = std::max(alignment, input.low_latency_buffer_alignment);
  // Maximum buffer alignment for low latency stream is 32.
  buffer_alignment = std::min(32u, alignment);
  if (buffer_alignment == 0)
    buffer_alignment = 1;

  // Shared format/rate per device, from container+valid bits, not
  // the SubFormat GUID alone (WB-013).
  auto apply_shared = [](ActiveDeviceWASAPI& active, AudioFormat& format_out) {
    format_out = audio_format_from_wave_desc(describe_wave_format(active.shared_format));
  };
  if (output.client)
    apply_shared(output, shared_mode_output_format);
  if (input.client)
    apply_shared(input, shared_mode_input_format);
  uint32_t shared_rate = output.client ? output.shared_format.Format.nSamplesPerSec
                                       : input.shared_format.Format.nSamplesPerSec;
  for (auto rate : compatible_sample_rates) {
    if (rate.first == shared_rate)
      shared_mode_sample_rate = rate.second;
  }

  // Probe exclusive formats. Input results fill input fields and
  // output results fill output fields (they were swapped).
  static constexpr uint32_t probe_channels[] = { 1, 2, 4, 6, 8, 16, 32 };
  for (auto smp_format : compatible_formats) {
    for (auto sample_rate : compatible_sample_rates) {
      for (uint32_t channels : probe_channels) {
        uint32_t sample_rate_bit_mask = 1U << (uint32_t)sample_rate.second;
        uint32_t format_bit_mask = 1U << (uint32_t)smp_format;
        uint32_t channel_mask = channel_mask_for_count(channels);
        WAVEFORMATEXTENSIBLE format =
            to_waveformatex(smp_format, sample_rate.first, (uint16_t)channels, channel_mask);

        if (output.client &&
            SUCCEEDED(output.client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, (WAVEFORMATEX*)&format, nullptr))) {
          exclusive_output_format_bit_flags |= format_bit_mask;
          exclusive_output_sample_rate_bit_flags |= sample_rate_bit_mask;
          exclusive_sample_rate_bit_flags |= sample_rate_bit_mask;
          if ((int32_t)channels > max_output_channel_count) {
            max_output_channel_count = (int32_t)channels;
            output_channel_mask = channel_mask;
          }
        }
        if (input.client &&
            SUCCEEDED(input.client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, (WAVEFORMATEX*)&format, nullptr))) {
          exclusive_input_format_bit_flags |= format_bit_mask;
          exclusive_input_sample_rate_bit_flags |= sample_rate_bit_mask;
          exclusive_sample_rate_bit_flags |= sample_rate_bit_mask;
          if ((int32_t)channels > max_input_channel_count) {
            max_input_channel_count = (int32_t)channels;
            input_channel_mask = channel_mask;
          }
        }
      }
    }
  }

  open = true;
  return true;
}

void AudioIOWASAPI::close_device() {
  if (!open && !running)
    return;
  Log::info("Closing audio devices...");
  if (running) {
    running = false;
    // Wake the thread out of its event wait before joining; the
    // wait also has a timeout, so close cannot hang on INFINITE.
    input.wake();
    output.wake();
    if (audio_thread.joinable())
      audio_thread.join();
  }
  if (capture_client) {
    capture_client->Release();
    capture_client = nullptr;
  }
  if (render_client) {
    render_client->Release();
    render_client = nullptr;
  }
  input_queue_buffer.reset();
  input_queue_capacity = 0;
  output.close();
  input.close();
  open = false;
  current_input_device_id = 0;
  current_output_device_id = 0;
  min_period = 0;
  buffer_alignment = 1;
}

bool AudioIOWASAPI::start(
    Engine* engine,
    bool exclusive_mode,
    uint32_t buffer_size,
    AudioFormat input_format,
    AudioFormat output_format,
    AudioDeviceSampleRate sample_rate,
    AudioThreadPriority priority) {
  if (running || !open || !engine || buffer_size == 0)
    return false;
  if (!output.client && !input.client)
    return false;
  uint32_t sample_rate_value = get_sample_rate_value(sample_rate);
  if (sample_rate_value == 0)
    return false;
  if (output.client && get_audio_format_size(output_format) == 0)
    return false;
  if (input.client && get_audio_format_size(input_format) == 0)
    return false;

  if (exclusive_mode) {
    // Reject unsupported exclusive combinations before touching the
    // device, so the caller can fall back to shared cleanly.
    if (output.client && (!is_output_format_supported(output_format) ||
                          !(exclusive_output_sample_rate_bit_flags & (1U << (uint32_t)sample_rate))))
      return false;
    if (input.client && (!is_input_format_supported(input_format) ||
                         !(exclusive_input_sample_rate_bit_flags & (1U << (uint32_t)sample_rate))))
      return false;
  } else {
    // Shared mode runs at each device's mix format. A rate mismatch
    // between input and output is rejected explicitly instead of
    // silently running one side at the wrong rate (no resampler).
    if (output.client && input.client &&
        output.shared_format.Format.nSamplesPerSec != input.shared_format.Format.nSamplesPerSec) {
      Log::error("WASAPI shared input/output sample rates differ; refusing to start");
      return false;
    }
    if (output.client && output.shared_format.Format.nSamplesPerSec != sample_rate_value)
      return false;
    if (input.client && input.shared_format.Format.nSamplesPerSec != sample_rate_value)
      return false;
    if (output.client && shared_mode_output_format != output_format)
      return false;
    if (input.client && shared_mode_input_format != input_format)
      return false;
  }

  AudioDevicePeriod period = buffer_size_to_period(buffer_size, sample_rate_value);
  // The engine is stereo; exclusive streams are opened stereo too.
  if (output.client && !output.init_stream(exclusive_mode, period, output_format, sample_rate, 2))
    return false;
  if (input.client && !input.init_stream(exclusive_mode, period, input_format, sample_rate, 2)) {
    output.stop_stream();
    return false;
  }

  auto fail_start = [this]() {
    if (capture_client) {
      capture_client->Release();
      capture_client = nullptr;
    }
    if (render_client) {
      render_client->Release();
      render_client = nullptr;
    }
    input.stop_stream();
    output.stop_stream();
    input_queue_buffer.reset();
    return false;
  };

  if (input.client) {
    if (FAILED(input.client->GetBufferSize(&maximum_input_buffer_size)) ||
        FAILED(input.client->GetService(IID_PPV_ARGS(&capture_client))) || !capture_client)
      return fail_start();
  }
  if (output.client) {
    if (FAILED(output.client->GetBufferSize(&maximum_output_buffer_size)) ||
        FAILED(output.client->GetService(IID_PPV_ARGS(&render_client))) || !render_client)
      return fail_start();
  }

  stream_sample_rate = (double)sample_rate_value;
  stream_buffer_size = buffer_size;
  stream_period = period;
  input_stream_format = input_format;
  output_stream_format = output_format;
  current_engine = engine;

  // Allocate everything the realtime thread needs before it exists.
  input_buffer = AudioBuffer<float>(buffer_size, input.client ? input.channel_count : 2);
  output_buffer = AudioBuffer<float>(buffer_size, output.client ? output.channel_count : 2);
  if (input.client) {
    uint32_t frame_size = get_audio_format_size(input_format) * input.channel_count;
    input_queue_capacity = maximum_input_buffer_size + buffer_size;
    input_queue_buffer = std::make_unique<BYTE[]>((size_t)input_queue_capacity * frame_size);
    if (!input_queue_buffer)
      return fail_start();
  }

  running = true;
  audio_thread = std::thread(audio_thread_runner, this, priority);
  return true;
}

bool AudioIOWASAPI::scan_audio_endpoints(EDataFlow type, std::vector<AudioDeviceWASAPI>& endpoints) {
  ComPtr<IMMDeviceCollection> device_collection;
  if (FAILED(device_enumerator->EnumAudioEndpoints(type, DEVICE_STATE_ACTIVE, &device_collection)) ||
      !device_collection)
    return false;

  UINT count = 0;
  if (FAILED(device_collection->GetCount(&count)))
    return false;

  // No default device is a normal state (nothing plugged in), not a
  // crash: record an empty default and keep scanning.
  wchar_t* default_device_id = nullptr;
  ComPtr<IMMDevice> default_device;
  if (SUCCEEDED(device_enumerator->GetDefaultAudioEndpoint(type, eConsole, &default_device)) && default_device)
    default_device->GetId(&default_device_id);
  std::wstring_view default_device_str_id(default_device_id ? default_device_id : L"");

  AudioDeviceType device_type;
  switch (type) {
    case EDataFlow::eCapture:
      device_type = AudioDeviceType::Input;
      input_device_count = count;
      break;
    case EDataFlow::eRender:
      device_type = AudioDeviceType::Output;
      output_device_count = count;
      break;
    default: return false;
  }

  for (uint32_t i = 0; i < count; i++) {
    ComPtr<IMMDevice> device;
    if (FAILED(device_collection->Item(i, &device)) || !device)
      continue;

    wchar_t* device_id = nullptr;
    if (FAILED(device->GetId(&device_id)) || !device_id)
      continue;
    std::wstring_view device_str_id(device_id);

    AudioDeviceWASAPI endpoint;
    endpoint.properties.id = get_whitebox_device_id(device_id);
    endpoint.properties.type = device_type;
    endpoint.properties.io_type = AudioIOType::WASAPI;
    endpoint.collection_index = i;
    endpoint.properties.name[0] = '\0';

    ComPtr<IPropertyStore> property_store;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &property_store)) && property_store) {
      PROPVARIANT var_name;
      PropVariantInit(&var_name);
      if (SUCCEEDED(property_store->GetValue(PKEY_Device_FriendlyName, &var_name)) && var_name.pwszVal)
        wcstombs_s(nullptr, endpoint.properties.name, var_name.pwszVal, sizeof(endpoint.properties.name));
      PropVariantClear(&var_name);
    }
    if (endpoint.properties.name[0] == '\0')
      std::snprintf(endpoint.properties.name, sizeof(endpoint.properties.name), "WASAPI device %u", i);

    endpoints.push_back(endpoint);
    if (!default_device_str_id.empty() && device_str_id == default_device_str_id) {
      if (type == EDataFlow::eCapture)
        default_input_device = endpoint.properties;
      else
        default_output_device = endpoint.properties;
    }
    CoTaskMemFree(device_id);
  }

  // Counts reflect devices that actually scanned, not the raw
  // collection size, so UI indices stay in bounds.
  if (type == EDataFlow::eCapture)
    input_device_count = (uint32_t)endpoints.size();
  else
    output_device_count = (uint32_t)endpoints.size();

  CoTaskMemFree(default_device_id);
  return true;
}

uint32_t AudioIOWASAPI::find_device_index(const std::vector<AudioDeviceWASAPI>& devices, AudioDeviceID id) const {
  if (id == 0)
    return WB_INVALID_AUDIO_DEVICE_INDEX;
  for (uint32_t idx = 0; idx < devices.size(); idx++) {
    if (devices[idx].properties.id == id)
      return idx;
  }
  return WB_INVALID_AUDIO_DEVICE_INDEX;
}

void AudioIOWASAPI::audio_thread_runner(AudioIOWASAPI* instance, AudioThreadPriority priority) {
  IAudioCaptureClient* capture = instance->capture_client;
  IAudioRenderClient* render = instance->render_client;
  IAudioClient* input_client = instance->input.client;
  IAudioClient* output_client = instance->output.client;
  Engine* engine = instance->current_engine;

#ifndef NDEBUG
  SetThreadDescription(GetCurrentThread(), L"Whitebox Audio Thread");
#endif

  DWORD task_index = 0;
  HANDLE task = AvSetMmThreadCharacteristics(L"Pro Audio", &task_index);
  if (task) {
    AVRT_PRIORITY avrt_priority;
    switch (priority) {
      case AudioThreadPriority::Lowest: avrt_priority = AVRT_PRIORITY_VERYLOW; break;
      case AudioThreadPriority::Low: avrt_priority = AVRT_PRIORITY_LOW; break;
      case AudioThreadPriority::Normal: avrt_priority = AVRT_PRIORITY_NORMAL; break;
      case AudioThreadPriority::High: avrt_priority = AVRT_PRIORITY_HIGH; break;
      case AudioThreadPriority::Highest: avrt_priority = AVRT_PRIORITY_CRITICAL; break;
      default: avrt_priority = AVRT_PRIORITY_NORMAL; break;
    }
    AvSetMmThreadPriority(task, avrt_priority);
  }

  const uint32_t buffer_size = instance->stream_buffer_size;
  const uint32_t maximum_output_buffer_size = instance->maximum_output_buffer_size;
  AudioBuffer<float>& input_buffer = instance->input_buffer;
  AudioBuffer<float>& output_buffer = instance->output_buffer;
  const uint32_t frame_size =
      input_client ? get_audio_format_size(instance->input_stream_format) * instance->input.channel_count : 0;
  const uint32_t input_buffer_capacity = instance->input_queue_capacity;
  BYTE* input_queue_buffer = instance->input_queue_buffer.get();
  uint32_t input_buffer_read_pos = 0;
  uint32_t input_buffer_write_pos = 0;
  uint32_t input_buffer_size = 0;
  const double sample_rate = instance->stream_sample_rate;

  bool started = true;
  if (input_client && FAILED(input_client->Start()))
    started = false;
  if (started && output_client && FAILED(output_client->Start()))
    started = false;
  if (!started) {
    if (input_client)
      input_client->Stop();
    instance->running = false;
    if (task)
      AvRevertMmThreadCharacteristics(task);
    return;
  }

  if (render) {
    BYTE* prefill = nullptr;
    if (SUCCEEDED(render->GetBuffer(maximum_output_buffer_size, &prefill)) && prefill)
      render->ReleaseBuffer(maximum_output_buffer_size, AUDCLNT_BUFFERFLAGS_SILENT);
  }

  // No allocation, logging, or assert past this point (WB-014).
  while (instance->running.load(std::memory_order_relaxed)) {
    input_buffer.clear();
    if (input_client && input_buffer_size > 0) {
      uint32_t read_count = math::min(buffer_size, input_buffer_size);
      uint32_t end_read = (input_buffer_read_pos + read_count) % input_buffer_capacity;
      if (input_buffer_read_pos <= end_read) {
        input_buffer.deinterleave_samples_from(
            input_queue_buffer + (size_t)input_buffer_read_pos * frame_size, 0, read_count,
            instance->input_stream_format);
      } else {
        uint32_t first = input_buffer_capacity - input_buffer_read_pos;
        input_buffer.deinterleave_samples_from(
            input_queue_buffer + (size_t)input_buffer_read_pos * frame_size, 0, first, instance->input_stream_format);
        input_buffer.deinterleave_samples_from(input_queue_buffer, first, end_read, instance->input_stream_format);
      }
      input_buffer_read_pos = end_read;
      input_buffer_size -= read_count;
    }

    engine->process(input_buffer, output_buffer, sample_rate);

    if (!output_client) {
      // Input-only: pace on the capture event / stop event.
      HANDLE waits[2] = { instance->input.stop_event, instance->input.stream_event };
      WaitForMultipleObjects(2, waits, FALSE, 100);
    }

    uint32_t output_offset = 0;
    bool stream_failed = false;
    while (output_client && output_offset < output_buffer.n_samples &&
           instance->running.load(std::memory_order_relaxed)) {
      if (input_client) {
        HANDLE waits[2] = { instance->input.stop_event, instance->input.stream_event };
        DWORD wait_result = WaitForMultipleObjects(2, waits, FALSE, 100);
        if (wait_result == WAIT_OBJECT_0)
          break;  // stop requested
        if (wait_result == WAIT_FAILED) {
          stream_failed = true;
          break;
        }
      }

      if (capture) {
        BYTE* buffer = nullptr;
        DWORD flags = 0;
        uint32_t frames_available = 0;
        while (SUCCEEDED(capture->GetBuffer(&buffer, &frames_available, &flags, nullptr, nullptr)) &&
               frames_available > 0) {
          uint32_t available_size = input_buffer_capacity - input_buffer_size;
          if (frames_available > available_size || !buffer) {
            capture->ReleaseBuffer(0);
            break;
          }
          uint32_t end_write = (input_buffer_write_pos + frames_available) % input_buffer_capacity;
          bool silent = has_bit(flags, AUDCLNT_BUFFERFLAGS_SILENT);
          if (input_buffer_write_pos <= end_write) {
            BYTE* dst = input_queue_buffer + (size_t)input_buffer_write_pos * frame_size;
            if (silent)
              std::memset(dst, 0, (size_t)frames_available * frame_size);
            else
              std::memcpy(dst, buffer, (size_t)frames_available * frame_size);
          } else {
            uint32_t first = input_buffer_capacity - input_buffer_write_pos;
            BYTE* dst = input_queue_buffer + (size_t)input_buffer_write_pos * frame_size;
            if (silent) {
              std::memset(dst, 0, (size_t)first * frame_size);
              std::memset(input_queue_buffer, 0, (size_t)end_write * frame_size);
            } else {
              std::memcpy(dst, buffer, (size_t)first * frame_size);
              std::memcpy(input_queue_buffer, buffer + (size_t)first * frame_size, (size_t)end_write * frame_size);
            }
          }
          input_buffer_write_pos = end_write;
          input_buffer_size += frames_available;
          if (FAILED(capture->ReleaseBuffer(frames_available)))
            break;
        }
      }

      uint32_t padding = 0;
      if (FAILED(output_client->GetCurrentPadding(&padding))) {
        stream_failed = true;
        break;
      }
      uint32_t frames_available = padding < maximum_output_buffer_size ? maximum_output_buffer_size - padding : 0;
      frames_available = math::min(frames_available, output_buffer.n_samples - output_offset);
      if (frames_available == 0) {
        HANDLE waits[2] = { instance->output.stop_event, instance->output.stream_event };
        if (WaitForMultipleObjects(2, waits, FALSE, 100) == WAIT_OBJECT_0)
          break;
        continue;
      }

      BYTE* buffer = nullptr;
      if (FAILED(render->GetBuffer(frames_available, &buffer)) || !buffer) {
        stream_failed = true;
        break;
      }
      output_buffer.interleave_samples_to(buffer, output_offset, frames_available, instance->output_stream_format);
      if (FAILED(render->ReleaseBuffer(frames_available, 0))) {
        stream_failed = true;
        break;
      }
      output_offset += frames_available;
    }
    if (stream_failed)
      break;
  }

  if (input_client)
    input_client->Stop();
  if (output_client)
    output_client->Stop();
  if (task)
    AvRevertMmThreadCharacteristics(task);
}

AudioIO* create_audio_io_wasapi() {
  AudioIOWASAPI* audio_io = new (std::nothrow) AudioIOWASAPI();
  if (!audio_io)
    return nullptr;
  if (!audio_io->init()) {
    delete audio_io;
    return nullptr;
  }
  return audio_io;
}

}  // namespace wb

#else

#include "audio_io.h"

namespace wb {
AudioIO* create_audio_io_wasapi() {
  return nullptr;
}
}  // namespace wb

#endif

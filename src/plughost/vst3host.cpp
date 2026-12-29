#include "vst3host.h"

#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <public.sdk/source/common/memorystream.h>

#include <limits>
#include <unordered_map>

#include "core/bit_manipulation.h"
#include "core/core_math.h"
#include "core/debug.h"
#include "core/memory.h"
#include "extern/sdl_wm.h"
#include "extern/xxhash.h"
#include "plugin_lifecycle.h"
#include "window_manager.h"

#define VST3_WARN(x)                                 \
  if (auto ret = (x); ret != Steinberg::kResultOk) { \
    Log::debug(#x " returned {}", ret);              \
  }

#define VST3_FAILED(x) ((x) != Steinberg::kResultOk)

namespace wb {
static VST3HostApplication vst3_host_app;
static std::unordered_map<uint64_t, VST3Module> vst3_module_cache;
static Pool<VST3PluginWrapper> vst3_plugins;

static VST3Module* create_module(const std::string& path) {
  uint64_t hash = XXH64(path.data(), path.size(), 69420);

  auto module = vst3_module_cache.find(hash);
  if (module != vst3_module_cache.end()) {
    if (module->second.path != path) {
      Log::error("VST3 module hash collision between {} and {}", module->second.path, path);
      return nullptr;
    }
    module->second.ref_count++;
    return &module->second;
  }

  std::string error;
  VST3::Hosting::Module::Ptr mod_instance = VST3::Hosting::Module::create(path, error);
  if (!mod_instance) {
    Log::debug("Cannot open VST3 module {}", path);
    Log::debug("Reason {}", error);
    return nullptr;
  }

  auto new_module = vst3_module_cache.try_emplace(hash, hash, path, std::move(mod_instance));
  if (!new_module.second) {
    // Another entry won the race; only reuse it if it is the same file.
    if (new_module.first->second.path != path)
      return nullptr;
    new_module.first->second.ref_count++;
  }
  return &new_module.first->second;
}

static VST3Module* get_module(uint64_t hash) {
  auto module = vst3_module_cache.find(hash);
  if (module != vst3_module_cache.end())
    return &module->second;
  return nullptr;
}

static void release_module(uint64_t hash) {
  auto module = vst3_module_cache.find(hash);
  if (module == vst3_module_cache.end())
    return;
  if (module->second.ref_count == 0) {
    Log::error("VST3 module ref count underflow for {}", module->second.path);
    return;
  }
  if (--module->second.ref_count == 0)
    vst3_module_cache.erase(hash);
}

inline static Steinberg::tresult vst3_result(PluginResult result) {
  switch (result) {
    case PluginResult::Ok: return Steinberg::kResultOk;
    case PluginResult::Failed: return Steinberg::kResultFalse;
    case PluginResult::Unimplemented: return Steinberg::kNotImplemented;
    default: return Steinberg::kResultFalse;
  }
}

//

Steinberg::tresult VST3HostApplication::getName(Steinberg::Vst::String128 name) {
  static const char host_name[] = "whitebox";
  std::memcpy(name, host_name, sizeof(host_name));
  return Steinberg::kResultOk;
}

//

Steinberg::tresult PLUGIN_API VST3InputEventList::getEvent(Steinberg::int32 index, Steinberg::Vst::Event& e) {
  if (event_list != nullptr && index >= 0 && index < event_list->size()) {
    e = Steinberg::Vst::Event{};
    const auto& event = event_list->events[index];
    e.busIndex = event.bus_index;
    e.sampleOffset = event.buffer_offset;
    e.ppqPosition = event.time;
    switch (event.type) {
      case MidiEventType::NoteOn:
        e.type = Steinberg::Vst::Event::kNoteOnEvent;
        e.noteOn.channel = event.note_on.channel;
        e.noteOn.pitch = event.note_on.key;
        e.noteOn.tuning = event.note_on.tuning;
        e.noteOn.velocity = event.note_on.velocity;
        e.noteOn.length = 0;
        e.noteOn.noteId = -1;
        break;
      case MidiEventType::NoteOff:
        e.type = Steinberg::Vst::Event::kNoteOffEvent;
        e.noteOff.channel = event.note_off.channel;
        e.noteOff.pitch = event.note_off.key;
        e.noteOff.tuning = event.note_off.tuning;
        e.noteOff.velocity = event.note_off.velocity;
        e.noteOff.noteId = -1;
        break;
      default: return Steinberg::kResultFalse;
    }
    return Steinberg::kResultOk;
  }
  return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API VST3InputEventList::addEvent(Steinberg::Vst::Event& e) {
  return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VST3InputEventList::queryInterface(const Steinberg::TUID iid, void** obj) {
  if (obj == nullptr)
    return Steinberg::kInvalidArgument;
  *obj = nullptr;
  if (Steinberg::FUnknownPrivate::iidEqual(iid, IEventList::iid) ||
      Steinberg::FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
    *obj = this;
    addRef();
    return Steinberg::kResultTrue;
  }
  return Steinberg::kNoInterface;
}

//

VST3PluginWrapper::VST3PluginWrapper(
    uint64_t module_hash,
    const std::string& name,
    Steinberg::Vst::IComponent* component,
    Steinberg::Vst::IEditController* controller)
    : PluginInterface(module_hash, PluginFormat::VST3),
      name_(name),
      component_(component),
      controller_(controller) {
  last_window_x = SDL_WINDOWPOS_CENTERED;
  last_window_y = SDL_WINDOWPOS_CENTERED;
}

VST3PluginWrapper::~VST3PluginWrapper() {
  // Idempotent: closing a wrapper that was never shut down (or was
  // only partially initialized) must not leak the component.
  shutdown();
}

void VST3PluginWrapper::refresh_param_cache_() {
  params.resize(0);
  if (controller_ == nullptr)
    return;
  int32_t param_count = controller_->getParameterCount();
  if (param_count < 0 || param_count > 100000) {
    Log::error("Plugin {} reports invalid parameter count {}", name_, param_count);
    return;
  }
  // Own copy per wrapper: a shared per-module cache is wrong when one
  // .vst3 file contains several classes, and refreshing it would
  // dangle other instances' views into it.
  params.resize((uint32_t)param_count);
  for (int32_t i = 0; i < param_count; i++) {
    PluginParamInfo& wb = params[i];
    wb = PluginParamInfo{};
    Steinberg::Vst::ParameterInfo param_info;
    if (controller_->getParameterInfo(i, param_info) != Steinberg::kResultOk)
      continue;
    wb.id = param_info.id;
    if (has_bit(param_info.flags, Steinberg::Vst::ParameterInfo::kCanAutomate))
      wb.flags |= PluginParamFlags::Automatable;
    if (has_bit(param_info.flags, Steinberg::Vst::ParameterInfo::kIsReadOnly))
      wb.flags |= PluginParamFlags::ReadOnly;
    if (has_bit(param_info.flags, Steinberg::Vst::ParameterInfo::kIsHidden))
      wb.flags |= PluginParamFlags::Hidden;
    wb.default_normalized_value = param_info.defaultNormalizedValue;
    std::wcstombs(wb.name, (const wchar_t*)param_info.title, sizeof(wb.name));
    wb.name[sizeof(wb.name) - 1] = '\0';
  }
}

PluginResult VST3PluginWrapper::resize_bus_buffers_() {
  if (component_ == nullptr || processor_ == nullptr)
    return PluginResult::Failed;
  int32_t num_input = component_->getBusCount(Steinberg::Vst::MediaTypes::kAudio, Steinberg::Vst::BusDirections::kInput);
  int32_t num_output = component_->getBusCount(Steinberg::Vst::MediaTypes::kAudio, Steinberg::Vst::BusDirections::kOutput);
  if (num_input < 0 || num_output <= 0 || num_input > 1024 || num_output > 1024)
    return PluginResult::Failed;
  uint32_t max_arrangements = math::max((uint32_t)num_input, (uint32_t)num_output);
  Vector<Steinberg::Vst::SpeakerArrangement> arrangements;
  arrangements.resize(max_arrangements, Steinberg::Vst::SpeakerArr::kStereo);
  Steinberg::tresult result = processor_->setBusArrangements(
      arrangements.data(), num_input, arrangements.data(), num_output);
  if (result == Steinberg::kResultFalse)
    Log::debug("Some plugin buses do not support stereo channel");
  input_bus_buffers_.resize((uint32_t)num_input);
  output_bus_buffers_.resize((uint32_t)num_output);
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::init() {
  if (initialized_)
    return PluginResult::Ok;
  if (component_ == nullptr)
    return PluginResult::Failed;

  Steinberg::IPluginBase* component_base = component_;
  if (component_base->initialize(&vst3_host_app) != Steinberg::kResultOk)
    return PluginResult::Failed;
  component_initialized_ = true;

  if (component_->queryInterface(Steinberg::Vst::IAudioProcessor::iid, (void**)&processor_) != Steinberg::kResultOk ||
      processor_ == nullptr) {
    return PluginResult::Failed;
  }

  if (!controller_) {
    // The plugin did not separate the controller
    if (component_->queryInterface(Steinberg::Vst::IEditController::iid, (void**)&controller_) != Steinberg::kResultOk ||
        controller_ == nullptr) {
      return PluginResult::Failed;
    }
    single_component_ = true;
    controller_initialized_ = true;  // same object, already initialized
  } else {
    Steinberg::IPluginBase* controller_base = controller_;
    if (controller_base->initialize(&vst3_host_app) != Steinberg::kResultOk)
      return PluginResult::Failed;
    controller_initialized_ = true;
  }

  if (controller_->setComponentHandler(this) != Steinberg::kResultOk)
    return PluginResult::Failed;

  // If the component is separated, connect the component with controller manually
  if (!single_component_) {
    if (component_->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**)&component_icp_) != Steinberg::kResultOk ||
        component_icp_ == nullptr) {
      return PluginResult::Failed;
    }
    if (controller_->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**)&controller_icp_) !=
            Steinberg::kResultOk ||
        controller_icp_ == nullptr) {
      return PluginResult::Failed;
    }

    if (component_icp_->connect(controller_icp_) != Steinberg::kResultOk)
      return PluginResult::Failed;
    connected_component_ = true;

    if (controller_icp_->connect(component_icp_) != Steinberg::kResultOk)
      return PluginResult::Failed;
    connected_controller_ = true;
  }

  Steinberg::IPlugView* view = controller_->createView(Steinberg::Vst::ViewType::kEditor);
  if (!view)
    view = controller_->createView(nullptr);
  if (!view) {
    view = nullptr;
    controller_->queryInterface(Steinberg::IPlugView::iid, (void**)&view);
  }
  if (view)
    editor_view_ = view;

  refresh_param_cache_();

  if (WB_PLUG_FAIL(resize_bus_buffers_()))
    return PluginResult::Failed;

  if (processor_->canProcessSampleSize(Steinberg::Vst::kSample32) == Steinberg::kResultOk) {
    sample_size_ = Steinberg::Vst::kSample32;
  } else {
    // kSample64-only plugins are not supported; fail the install
    // instead of asserting in Debug and processing wrong in Release.
    Log::error("Plugin {} does not support 32-bit sample processing", name_);
    return PluginResult::Unsupported;
  }

  initialized_ = true;
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::shutdown() {
  set_handler(nullptr, nullptr);
  if (processing_started_ || active_) {
    stop_processing();
    // Shutdown proceeds regardless; terminate/release below are the
    // last resort for a plugin that refused to stop cleanly.
    processing_started_ = false;
    active_ = false;
  }
  disconnect_components_();
  if (editor_view_) {
    if (window_handle != nullptr) {
      editor_view_->removed();
      editor_view_->setFrame(nullptr);
      window_handle = nullptr;
    }
    editor_view_->release();
    editor_view_ = nullptr;
  }
  if (controller_ != nullptr && controller_initialized_)
    controller_->setComponentHandler(nullptr);
  if (controller_ && !single_component_ && controller_initialized_)
    controller_->terminate();
  controller_initialized_ = false;
  if (component_ && component_initialized_)
    component_->terminate();
  component_initialized_ = false;
  if (controller_) {
    controller_->release();
    controller_ = nullptr;
  }
  if (processor_) {
    processor_->release();
    processor_ = nullptr;
  }
  if (component_) {
    component_->release();
    component_ = nullptr;
  }
  initialized_ = false;
  return PluginResult::Ok;
}

uint32_t VST3PluginWrapper::get_param_count() const {
  return params.size();
}

uint32_t VST3PluginWrapper::get_audio_bus_count(bool is_output) const {
  if (component_ == nullptr)
    return 0;
  int32_t count = component_->getBusCount(Steinberg::Vst::MediaTypes::kAudio, is_output);
  return count < 0 ? 0 : (uint32_t)count;
}

uint32_t VST3PluginWrapper::get_event_bus_count(bool is_output) const {
  if (component_ == nullptr)
    return 0;
  int32_t count = component_->getBusCount(Steinberg::Vst::MediaTypes::kEvent, is_output);
  return count < 0 ? 0 : (uint32_t)count;
}

uint32_t VST3PluginWrapper::get_latency_samples() const {
  return processor_ == nullptr ? 0 : processor_->getLatencySamples();
}

uint32_t VST3PluginWrapper::get_tail_samples() const {
  return processor_ == nullptr ? 0 : processor_->getTailSamples();
}

const char* VST3PluginWrapper::get_name() const {
  return name_.c_str();
}

PluginResult VST3PluginWrapper::get_plugin_param_info(uint32_t index, PluginParamInfo* result) const {
  if (result == nullptr || index >= params.size())
    return PluginResult::Failed;
  *result = params[index];
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::get_audio_bus_info(bool is_output, uint32_t index, PluginAudioBusInfo* bus) const {
  if (component_ == nullptr || bus == nullptr || index >= get_audio_bus_count(is_output))
    return PluginResult::Failed;
  Steinberg::Vst::BusInfo bus_info;
  Steinberg::tresult result = component_->getBusInfo(Steinberg::Vst::MediaTypes::kAudio, is_output, index, bus_info);
  if (result != Steinberg::kResultOk)
    return PluginResult::Failed;
  *bus = PluginAudioBusInfo{};
  bus->id = index;
  bus->channel_count = bus_info.channelCount < 0 ? 0 : (uint32_t)bus_info.channelCount;
  bus->default_bus = has_bit(bus_info.flags, Steinberg::Vst::BusInfo::kDefaultActive);
  std::wcstombs(bus->name, (const wchar_t*)bus_info.name, sizeof(bus->name));
  bus->name[sizeof(bus->name) - 1] = '\0';
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::get_event_bus_info(bool is_output, uint32_t index, PluginEventBusInfo* bus) const {
  if (component_ == nullptr || bus == nullptr || index >= get_event_bus_count(is_output))
    return PluginResult::Failed;
  Steinberg::Vst::BusInfo bus_info;
  Steinberg::tresult result = component_->getBusInfo(Steinberg::Vst::MediaTypes::kEvent, is_output, index, bus_info);
  if (result != Steinberg::kResultOk)
    return PluginResult::Failed;
  *bus = PluginEventBusInfo{};
  bus->id = index;
  std::wcstombs(bus->name, (const wchar_t*)bus_info.name, sizeof(bus->name));
  bus->name[sizeof(bus->name) - 1] = '\0';
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::activate_audio_bus(bool is_output, uint32_t index, bool state) {
  if (component_ == nullptr || active_ || index >= get_audio_bus_count(is_output))
    return PluginResult::Failed;
  if (component_->activateBus(Steinberg::Vst::MediaTypes::kAudio, is_output, index, state) != Steinberg::kResultOk)
    return PluginResult::Failed;
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::activate_event_bus(bool is_output, uint32_t index, bool state) {
  if (component_ == nullptr || active_ || index >= get_event_bus_count(is_output))
    return PluginResult::Failed;
  if (component_->activateBus(Steinberg::Vst::MediaTypes::kEvent, is_output, index, state) != Steinberg::kResultOk)
    return PluginResult::Failed;
  return PluginResult::Ok;
}

PluginResult
VST3PluginWrapper::init_processing(PluginProcessingMode mode, uint32_t max_samples_per_block, double sample_rate) {
  if (processor_ == nullptr || active_ || processing_started_ || max_samples_per_block == 0 || !(sample_rate > 0.0) ||
      max_samples_per_block > (uint32_t)std::numeric_limits<int32_t>::max()) {
    return PluginResult::Failed;
  }
  int32_t process_mode = mode == PluginProcessingMode::Offline ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
  Steinberg::Vst::ProcessSetup setup{
    .processMode = process_mode,
    .symbolicSampleSize = Steinberg::Vst::kSample32,
    .maxSamplesPerBlock = (int32_t)max_samples_per_block,
    .sampleRate = sample_rate,
  };

  if (VST3_FAILED(processor_->setupProcessing(setup))) {
    setup_done_ = false;
    return PluginResult::Failed;
  }

  setup_done_ = true;
  max_samples_per_block_ = max_samples_per_block;
  current_process_mode_ = process_mode;
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::start_processing() {
  if (component_ == nullptr || processor_ == nullptr)
    return PluginResult::Failed;
  if (processing_started_)
    return PluginResult::Ok;
  if (!setup_done_)
    return PluginResult::Failed;
  if (!active_) {
    if (VST3_FAILED(component_->setActive(true)))
      return PluginResult::Failed;
    active_ = true;
  }
  Steinberg::tresult processing_result = processor_->setProcessing(true);
  if (processing_result != Steinberg::kResultOk && processing_result != Steinberg::kNotImplemented) {
    component_->setActive(false);
    active_ = false;
    return PluginResult::Failed;
  }
  processing_started_ = true;
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::stop_processing() {
  PluginResult result = PluginResult::Ok;
  if (processing_started_) {
    Steinberg::tresult processing_result =
        processor_ == nullptr ? Steinberg::kResultFalse : processor_->setProcessing(false);
    if (processing_result == Steinberg::kResultOk || processing_result == Steinberg::kNotImplemented) {
      processing_started_ = false;
    } else {
      result = PluginResult::Failed;  // flag kept so a retry can finish the job
    }
  }
  if (active_ && !processing_started_) {
    if (component_ == nullptr || VST3_FAILED(component_->setActive(false))) {
      result = PluginResult::Failed;
    } else {
      active_ = false;
    }
  }
  return result;
}

void VST3PluginWrapper::transfer_param(uint32_t param_id, double normalized_value) {
  if (max_samples_per_block_ == 0)
    return;
  int32_t index = 0;
  Steinberg::Vst::IParamValueQueue* queue = input_param_changes_.addParameterData(param_id, index);
  if (queue == nullptr)
    return;
  double value = normalized_value;
  if (!(value >= 0.0))
    value = 0.0;
  if (value > 1.0)
    value = 1.0;
  queue->addPoint((int32_t)param_point_offset(max_samples_per_block_), value, index);
}

PluginResult VST3PluginWrapper::get_param_normalized_value(uint32_t param_id, double* value) const {
  if (controller_ == nullptr || value == nullptr)
    return PluginResult::Failed;
  double normalized = controller_->getParamNormalized(param_id);
  if (!(normalized >= 0.0))
    normalized = 0.0;
  if (normalized > 1.0)
    normalized = 1.0;
  *value = normalized;
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::set_param_normalized_value(uint32_t param_id, double normalized_value) {
  if (controller_ == nullptr)
    return PluginResult::Failed;
  double value = normalized_value;
  if (!(value >= 0.0))
    value = 0.0;
  if (value > 1.0)
    value = 1.0;
  if (controller_->setParamNormalized(param_id, value) != Steinberg::kResultOk)
    return PluginResult::Failed;
  // Also queue the value for the processor so the DSP side hears
  // the restored value on the next block, not only the editor.
  transfer_param(param_id, value);
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::apply_pending_restart(uint32_t max_samples_per_block, double sample_rate) {
  uint32_t flags = pending_restart_flags.exchange(0, std::memory_order_acq_rel);
  if (flags == 0)
    return PluginResult::Ok;
  PluginRestartAction action = classify_plugin_restart(flags);
  PluginResult result = PluginResult::Ok;

  if (action.refresh_params)
    refresh_param_cache_();

  if (action.reload_component) {
    // Recreating the component instance is not implemented; say so
    // instead of pretending the reload happened.
    Log::warn("Plugin {} requested component reload, which is not supported yet", name_);
    result = PluginResult::Unsupported;
  }

  if (action.restart_processing) {
    bool was_processing = processing_started_;
    if (WB_PLUG_FAIL(stop_processing()))
      return PluginResult::Failed;
    if (WB_PLUG_FAIL(resize_bus_buffers_()))
      return PluginResult::Failed;
    uint32_t block = max_samples_per_block != 0 ? max_samples_per_block : max_samples_per_block_;
    double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    if (WB_PLUG_FAIL(init_processing(PluginProcessingMode::Realtime, block, rate)))
      return PluginResult::Failed;
    if (was_processing && WB_PLUG_FAIL(start_processing()))
      return PluginResult::Failed;
    Log::debug("Plugin {} restarted processing (latency now {} samples)", name_, get_latency_samples());
  }

  return result;
}

PluginResult VST3PluginWrapper::process(PluginProcessInfo& process_info) {
  if (processor_ == nullptr || !processing_started_ || process_info.sample_count > max_samples_per_block_)
    return PluginResult::Failed;
  if ((process_info.input_buffer_count > 0 && process_info.input_buffer == nullptr) ||
      (process_info.output_buffer_count > 0 && process_info.output_buffer == nullptr)) {
    return PluginResult::Failed;
  }
  output_events_.clear();

  uint32_t input_buffer_count = bounded_bus_count(input_bus_buffers_.size(), process_info.input_buffer_count);
  for (uint32_t i = 0; i < input_buffer_count; i++) {
    auto& vst_buffer = input_bus_buffers_[i];
    const auto& wb_buffer = process_info.input_buffer[i];
    if (wb_buffer.n_channels > 0 && wb_buffer.channel_buffers == nullptr)
      return PluginResult::Failed;
    vst_buffer.numChannels = wb_buffer.n_channels;
    vst_buffer.channelBuffers32 = wb_buffer.channel_buffers;
    vst_buffer.silenceFlags = 0;
  }

  uint32_t output_buffer_count = bounded_bus_count(output_bus_buffers_.size(), process_info.output_buffer_count);
  for (uint32_t i = 0; i < output_buffer_count; i++) {
    auto& vst_buffer = output_bus_buffers_[i];
    const auto& wb_buffer = process_info.output_buffer[i];
    if (wb_buffer.n_channels > 0 && wb_buffer.channel_buffers == nullptr)
      return PluginResult::Failed;
    vst_buffer.numChannels = wb_buffer.n_channels;
    vst_buffer.channelBuffers32 = wb_buffer.channel_buffers;
    vst_buffer.silenceFlags = 0;
  }

  Steinberg::Vst::ProcessContext process_ctx{};

  if (process_info.playing)
    process_ctx.state |= Steinberg::Vst::ProcessContext::kPlaying;
  process_ctx.state |= Steinberg::Vst::ProcessContext::kTempoValid;
  process_ctx.state |= Steinberg::Vst::ProcessContext::kProjectTimeMusicValid;
  process_ctx.state |= Steinberg::Vst::ProcessContext::kTimeSigValid;
  process_ctx.sampleRate = process_info.sample_rate;
  process_ctx.tempo = process_info.tempo;
  process_ctx.projectTimeMusic = process_info.project_time_in_ppq;
  process_ctx.projectTimeSamples = process_info.project_time_in_samples;
  process_ctx.timeSigNumerator = 4;
  process_ctx.timeSigDenominator = 4;

  input_events_.event_list = process_info.input_event_list;

  Steinberg::Vst::ProcessData process_data{};
  process_data.processMode = current_process_mode_;
  process_data.symbolicSampleSize = sample_size_;
  process_data.numSamples = process_info.sample_count;
  process_data.numInputs = input_buffer_count;
  process_data.numOutputs = output_buffer_count;
  process_data.inputs = input_bus_buffers_.data();
  process_data.outputs = output_bus_buffers_.data();
  process_data.inputParameterChanges = &input_param_changes_;
  process_data.outputParameterChanges = &output_param_changes_;
  process_data.inputEvents = &input_events_;
  process_data.outputEvents = &output_events_;
  process_data.processContext = &process_ctx;
  Steinberg::tresult result = processor_->process(process_data);

  input_param_changes_.clearQueue();
  output_param_changes_.clearQueue();
  input_events_.event_list = nullptr;

  return result == Steinberg::kResultOk ? PluginResult::Ok : PluginResult::Failed;
}

bool VST3PluginWrapper::has_view() const {
  return editor_view_ != nullptr;
}

bool VST3PluginWrapper::has_window_attached() const {
  return window_handle != nullptr;
}

PluginResult VST3PluginWrapper::get_view_size(uint32_t* width, uint32_t* height) const {
  if (width == nullptr || height == nullptr)
    return PluginResult::Failed;
  if (!has_view())
    return PluginResult::Unsupported;
  Steinberg::ViewRect rect;
  if (editor_view_->getSize(&rect) != Steinberg::kResultOk)
    return PluginResult::Failed;
  if (rect.getWidth() <= 0 || rect.getHeight() <= 0)
    return PluginResult::Failed;
  *width = (uint32_t)rect.getWidth();
  *height = (uint32_t)rect.getHeight();
  return PluginResult::Ok;
}

PluginResult VST3PluginWrapper::attach_window(SDL_Window* window) {
  if (window == nullptr)
    return PluginResult::Failed;
  if (!has_view())
    return PluginResult::Unsupported;
  if (has_window_attached())
    return PluginResult::Failed;
  WindowNativeHandle handle = wm_get_native_window_handle(window);
#ifdef WB_PLATFORM_WINDOWS
  if (editor_view_->isPlatformTypeSupported(Steinberg::kPlatformTypeHWND) != Steinberg::kResultOk)
    return PluginResult::Unsupported;
  window_handle = window;
  /*if (editor_view_->setFrame(&plug_frame_) != Steinberg::kResultOk)
      return PluginResult::Failed;*/
  if (editor_view_->setFrame(this) != Steinberg::kResultOk) {
    window_handle = nullptr;
    return PluginResult::Failed;
  }
  if (editor_view_->attached(handle.window, Steinberg::kPlatformTypeHWND) != Steinberg::kResultOk) {
    VST3_WARN(editor_view_->setFrame(nullptr));
    window_handle = nullptr;
    return PluginResult::Failed;
  }
  return PluginResult::Ok;
#else
  return PluginResult::Unsupported;
#endif
  return PluginResult::Unsupported;
}

PluginResult VST3PluginWrapper::detach_window() {
  if (window_handle == nullptr)
    return PluginResult::Ok;
  if (editor_view_ != nullptr) {
    VST3_WARN(editor_view_->removed());
    VST3_WARN(editor_view_->setFrame(nullptr));
  }
  SDL_GetWindowPosition(window_handle, &last_window_x, &last_window_y);
  window_handle = nullptr;
  return PluginResult::Ok;
}

void VST3PluginWrapper::disconnect_components_() {
  if (connected_component_ && component_icp_ && controller_icp_)
    component_icp_->disconnect(controller_icp_);
  connected_component_ = false;
  if (connected_controller_ && controller_icp_ && component_icp_)
    controller_icp_->disconnect(component_icp_);
  connected_controller_ = false;
  if (component_icp_) {
    component_icp_->release();
    component_icp_ = nullptr;
  }
  if (controller_icp_) {
    controller_icp_->release();
    controller_icp_ = nullptr;
  }
}

Steinberg::tresult PLUGIN_API VST3PluginWrapper::beginEdit(Steinberg::Vst::ParamID id) {
  if (handler == nullptr || handler->begin_edit == nullptr)
    return Steinberg::kResultFalse;
  return vst3_result(handler->begin_edit(handler_userdata, this, id));
}

Steinberg::tresult PLUGIN_API
VST3PluginWrapper::performEdit(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized) {
  if (handler == nullptr || handler->perform_edit == nullptr)
    return Steinberg::kResultFalse;
  return vst3_result(handler->perform_edit(handler_userdata, this, id, valueNormalized));
}

Steinberg::tresult PLUGIN_API VST3PluginWrapper::endEdit(Steinberg::Vst::ParamID id) {
  if (handler == nullptr || handler->end_edit == nullptr)
    return Steinberg::kResultFalse;
  return vst3_result(handler->end_edit(handler_userdata, this, id));
}

Steinberg::tresult PLUGIN_API VST3PluginWrapper::restartComponent(Steinberg::int32 flags) {
  // Defer to the UI thread (Engine::update_audio_visualization ->
  // apply_pending_restart); restarting processing inside this callback
  // could deadlock against the audio thread. Component reload is the
  // one request we cannot honour, and the plugin is told so.
  Log::debug("restartComponent called ({})", flags);
  if (flags == 0)
    return Steinberg::kResultOk;
  pending_restart_flags.fetch_or((uint32_t)flags, std::memory_order_acq_rel);
  if (flags & Steinberg::Vst::kReloadComponent)
    return Steinberg::kNotImplemented;
  return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VST3PluginWrapper::resizeView(Steinberg::IPlugView* view, Steinberg::ViewRect* rect) {
  if (view == nullptr || view != editor_view_ || rect == nullptr || window_handle == nullptr)
    return Steinberg::kInvalidArgument;
  if (rect->getWidth() <= 0 || rect->getHeight() <= 0 || rect->getWidth() > 16384 || rect->getHeight() > 16384)
    return Steinberg::kInvalidArgument;
  Log::debug("resizeView called ({:x})", (size_t)view);
  if (!SDL_SetWindowSize(window_handle, rect->getWidth(), rect->getHeight()))
    return Steinberg::kResultFalse;
  return view->onSize(rect);
}

Steinberg::tresult PLUGIN_API VST3PluginWrapper::queryInterface(const Steinberg::TUID _iid, void** obj) {
  if (obj == nullptr)
    return Steinberg::kInvalidArgument;
  *obj = nullptr;
  if (Steinberg::FUnknownPrivate::iidEqual(_iid, IComponentHandler::iid) ||
      Steinberg::FUnknownPrivate::iidEqual(_iid, IPlugFrame::iid) ||
      Steinberg::FUnknownPrivate::iidEqual(_iid, FUnknown::iid)) {
    *obj = this;
    addRef();
    return Steinberg::kResultTrue;
  }
  return Steinberg::kNoInterface;
}

//

PluginInterface* vst3_open_plugin(PluginUID uid, const PluginInfo& info) {
  if (info.descriptor_id.size() != sizeof(Steinberg::TUID)) {
    Log::error("Invalid VST3 descriptor size {}", info.descriptor_id.size());
    return nullptr;
  }
  VST3Module* module = create_module(info.path);
  if (!module)
    return nullptr;

  Steinberg::TUID tuid;
  std::memcpy(tuid, info.descriptor_id.data(), sizeof(Steinberg::TUID));

  // Create plugin component instance
  auto& factory = module->mod_ptr->getFactory();
  Steinberg::IPtr<Steinberg::Vst::IComponent> component =
      factory.createInstance<Steinberg::Vst::IComponent>(VST3::UID::fromTUID(tuid));
  if (!component) {
    release_module(module->hash);
    Log::debug("Cannot create VST3 plugin component");
    return nullptr;
  }

  // Try creating controller
  Steinberg::TUID controller_uid;
  Steinberg::IPtr<Steinberg::Vst::IEditController> controller;
  if (component->getControllerClassId(controller_uid) == Steinberg::kResultOk) {
    controller = factory.createInstance<Steinberg::Vst::IEditController>(controller_uid);
    if (!controller) {
      component.reset();
      release_module(module->hash);
      Log::debug("Cannot create VST3 plugin controller");
      return nullptr;
    }
  }

  void* ptr = vst3_plugins.allocate();
  if (!ptr) {
    controller.reset();
    component.reset();
    release_module(module->hash);
    Log::debug("Cannot allocate memory to open VST3 plugin");
    return nullptr;
  }

  try {
    // take() only after construction succeeds, so a throwing
    // constructor cannot leak the component/controller references.
    VST3PluginWrapper* wrapper =
        new (ptr) VST3PluginWrapper(module->hash, info.name, component.get(), controller.get());
    component.take();
    controller.take();
    return wrapper;
  } catch (...) {
    vst3_plugins.free(ptr);
    release_module(module->hash);
    Log::debug("Cannot construct VST3 plugin wrapper");
    return nullptr;
  }
}

void vst3_close_plugin(PluginInterface* plugin) {
  if (plugin == nullptr)
    return;
  uint64_t module_hash = plugin->module_hash;
  vst3_plugins.destroy(static_cast<VST3PluginWrapper*>(plugin));
  release_module(module_hash);
}

VST3HostApplication* get_vst3_host_application() {
  return &vst3_host_app;
}

}  // namespace wb
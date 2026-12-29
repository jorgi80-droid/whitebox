#include "plugin_manager.h"

#include <fmt/ranges.h>
#include <leveldb/db.h>
#include <leveldb/write_batch.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <ranges>

#include "core/byte_buffer.h"
#include "core/debug.h"
#include "core/defer.h"
#include "core/stream.h"
#include "extern/xxhash.h"
#include "path_def.h"
#include "plugin_info_codec.h"
#include "plugin_lifecycle.h"
#include "vst3host.h"

namespace ldb = leveldb;
namespace fs = std::filesystem;
namespace vst = Steinberg::Vst;

namespace wb {

struct PluginDBUpdateListenerData {
  void* userdata;
  PluginDBUpdateListenerFn fn;
};

static fs::path vst3_extension{ ".vst3" };
static Vector<PluginDBUpdateListenerData> plugin_db_update_listeners;

static void notify_update_listeners() {
  for (const auto& [userdata, fn] : plugin_db_update_listeners) {
    fn(userdata);
  }
}

static ldb::DB* open_plugin_db() {
  ldb::DB* db;
  ldb::Options options;
  std::string plugin_db_path = (path_def::wbpath / "plugin_db").string();
  options.create_if_missing = true;
  ldb::Status status = ldb::DB::Open(options, plugin_db_path, &db);
  if (!status.ok()) {
    // Locked by another instance, corrupt, or unwritable: callers
    // handle nullptr, this must never abort the app.
    Log::error("Cannot open plugin database: {}", status.ToString());
    return nullptr;
  }
  return db;
}

static bool scan_vst3_plugins() {
  std::unique_ptr<ldb::DB> db{ open_plugin_db() };
  if (db == nullptr)
    return false;

  Log::debug("Begin scanning VST3 plugins");

  // In-process scanning runs third-party module code. The journal
  // records the module being loaded so a module that crashes the scan
  // is blacklisted on the next scan instead of crashing every rescan.
  PluginScanJournal journal(path_def::wbpath);
  if (!journal.begin_scan())
    Log::warn("Cannot prepare plugin scan journal; crash blacklist unavailable");
  for (const auto& path : journal.blacklisted)
    Log::warn("Skipping blacklisted VST3 module {} (delete plugin_scan_blacklist.txt to retry)", path);

  VST3::Hosting::Module::PathList path_list = VST3::Hosting::Module::getModulePaths();
  ldb::WriteBatch batch;
  std::string error;
  ByteBuffer value_buf;
  char key[sizeof(XXH128_hash_t)]{};

  for (auto& path : path_list) {
    if (journal.is_blacklisted(std::filesystem::path(path))) {
      Log::warn("Skipping blacklisted VST3 module: {}", path);
      continue;
    }
    Log::info("Testing VST3 module: {}", path);
    if (!journal.mark_in_progress(std::filesystem::path(path)))
      Log::warn("Cannot write plugin scan marker for {}", path);

    try {
      VST3::Hosting::Module::Ptr module = VST3::Hosting::Module::create(path, error);
      if (!module) {
        Log::error("Cannot load VST3 module: {}", path);
        Log::error("Reason: {}", error);
        journal.clear_in_progress();
        continue;
      }

      const VST3::Hosting::PluginFactory& factory = module->getFactory();
      for (auto& class_info : factory.classInfos()) {
        if (class_info.category() != kVstAudioEffectClass)
          continue;

        try {
          const VST3::UID& id = class_info.ID();
          Steinberg::IPtr<vst::IComponent> component(factory.createInstance<vst::IComponent>(id));
          if (component == nullptr)
            continue;  // Skip this class
          if (component->initialize(get_vst3_host_application()) != Steinberg::kResultOk) {
            // terminate() is only for a successfully initialized
            // component; releasing the reference is the cleanup here.
            Log::error("Cannot initialize VST3 component {} in {}", class_info.name(), path);
            component.reset();
            continue;
          }

          int32_t audio_input_buses = component->getBusCount(vst::MediaTypes::kAudio, vst::BusDirections::kInput);
          int32_t audio_output_buses = component->getBusCount(vst::MediaTypes::kAudio, vst::BusDirections::kOutput);
          int32_t event_input_buses = component->getBusCount(vst::MediaTypes::kEvent, vst::BusDirections::kInput);
          if (audio_input_buses < 0 || audio_output_buses < 0 || event_input_buses < 0 ||
              class_info.name().empty()) {
            Log::error("Skipping VST3 component with invalid bus counts or name in {}", path);
            component->terminate();
            component.reset();
            continue;
          }

          uint32_t flags = 0;
          const auto& subcategories = class_info.subCategories();
          XXH128_hash_t hash = XXH3_128bits(id.data(), sizeof(VST3::UID::TUID));  // Create the key
          bool has_audio_input = audio_input_buses > 0;
          bool has_audio_output = audio_output_buses > 0;
          bool is_effect = has_audio_output && has_audio_input;
          bool is_instrument = has_audio_output && event_input_buses > 0;

          for (auto& subcategory : class_info.subCategories()) {
            if (is_effect && subcategory == "Fx")
              flags |= PluginFlags::Effect;
            if (is_instrument && subcategory == "Instrument")
              flags |= PluginFlags::Instrument;
            if (has_audio_input && !has_audio_output && subcategory == "Analyzer")
              flags |= PluginFlags::Analyzer;
          }

          value_buf.reset();
          encode_plugin_info(
              value_buf, std::string_view((const char*)id.data(), sizeof(VST3::UID::TUID)),
              class_info.name(), class_info.vendor(), class_info.version(), path, flags, PluginFormat::VST3);
          std::memcpy(key, &hash, sizeof(XXH128_hash_t));
          batch.Put(ldb::Slice(key, sizeof(XXH128_hash_t)), ldb::Slice((char*)value_buf.data(), value_buf.position()));

          // Log information
          Log::info("Found class!");
          Log::info("ID: {}", class_info.ID().toString());
          Log::info("Name: {}", class_info.name());
          Log::info("Vendor: {}", class_info.vendor());
          Log::info("Version: {}", class_info.version());
          Log::info("Subcategories: {}", fmt::join(subcategories, ", "));

          if (component->terminate() != Steinberg::kResultOk)
            Log::warn("VST3 component {} did not terminate cleanly", class_info.name());
          component.reset();
        } catch (const std::exception& e) {
          Log::error("Skipping VST3 class in {} after exception: {}", path, e.what());
        } catch (...) {
          Log::error("Skipping VST3 class in {} after unknown exception", path);
        }
      }
    } catch (const std::exception& e) {
      Log::error("Skipping VST3 module {} after exception: {}", path, e.what());
    } catch (...) {
      Log::error("Skipping VST3 module {} after unknown exception", path);
    }

    journal.clear_in_progress();
    Log::info("-------------------------------");
  }

  Log::info("Write plugin data into database");
  // Write this into database
  ldb::Status status = db->Write({}, &batch);
  if (!status.ok())
    Log::error("Cannot write plugin data into the database: {}", status.ToString());

  Log::debug("Completed scanning of VST3 plugin");

  return status.ok();
}

void pm_add_plugin_db_update_listener(void* userdata, PluginDBUpdateListenerFn fn) {
  plugin_db_update_listeners.push_back({ userdata, fn });
}

void pm_fetch_registered_plugins(const std::string& name_search, void* userdata, PluginFetchFn fn) {
  ldb::DB* db = open_plugin_db();
  if (db == nullptr)
    return;

  ldb::ReadOptions read_options;
  read_options.fill_cache = false;

  ldb::Iterator* iter = db->NewIterator(read_options);
  if (iter == nullptr) {
    Log::error("Cannot iterate plugin database");
    delete db;
    return;
  }

  auto to_lower = [](char ch) { return (char)std::tolower((unsigned char)ch); };
  std::string search_lowercase;
  search_lowercase.resize(name_search.size());
  std::transform(name_search.begin(), name_search.end(), search_lowercase.begin(), to_lower);
  const std::boyer_moore_horspool_searcher searcher(search_lowercase.begin(), search_lowercase.end());

  uint32_t skipped = 0;
  for (iter->SeekToFirst(); iter->Valid(); iter->Next()) {
    ldb::Slice key = iter->key();
    ldb::Slice value = iter->value();
    if (key.size() != sizeof(PluginUID)) {
      skipped++;
      continue;
    }
    PluginInfo info;
    std::memcpy(info.uid, key.data(), sizeof(PluginUID));
    ByteBuffer buffer((std::byte*)value.data(), value.size(), false);
    if (!decode_plugin_info(buffer, &info)) {
      skipped++;
      continue;
    }
    if (!search_lowercase.empty()) {
      std::string name_lowercase;
      name_lowercase.resize(info.name.size());
      std::transform(info.name.begin(), info.name.end(), name_lowercase.begin(), to_lower);
      if (std::search(name_lowercase.begin(), name_lowercase.end(), searcher) == name_lowercase.end())
        continue;
    }
    fn(userdata, std::move(info));
  }
  if (!iter->status().ok())
    Log::error("Plugin database iteration failed: {}", iter->status().ToString());
  if (skipped > 0)
    Log::warn("Skipped {} corrupt plugin database entr{}", skipped, skipped == 1 ? "y" : "ies");

  delete iter;
  delete db;
}

void pm_update_plugin_info(const PluginInfo& info) {
  if (info.descriptor_id.size() != plugin_descriptor_id_size) {
    Log::error("Refusing to update plugin info with descriptor size {}", info.descriptor_id.size());
    return;
  }
  if (info.format != PluginFormat::Native && info.format != PluginFormat::VST3) {
    Log::error("Refusing to update plugin info with unknown format {}", (uint32_t)info.format);
    return;
  }
  ldb::DB* db = open_plugin_db();
  if (db == nullptr)
    return;

  ByteBuffer buffer;
  encode_plugin_info(buffer, info.descriptor_id, info.name, info.vendor, info.version, info.path, info.flags, info.format);
  auto status = db->Put({}, ldb::Slice((char*)info.uid, sizeof(PluginUID)), ldb::Slice((char*)buffer.data(), buffer.position()));
  delete db;
  if (!status.ok()) {
    Log::error("Cannot write plugin data into the database");
    Log::error("Reason: {}", status.ToString());
    return;
  }
  notify_update_listeners();
}

void pm_delete_plugin(uint8_t plugin_uid[16]) {
  if (plugin_uid == nullptr)
    return;
  ldb::DB* db = open_plugin_db();
  if (db == nullptr)
    return;

  ldb::Slice key((char*)plugin_uid, sizeof(PluginUID));
  auto status = db->Delete({}, key);
  delete db;
  if (!status.ok()) {
    Log::error("Cannot delete plugin data from the database");
    Log::error("Reason: {}", status.ToString());
    return;
  }
  notify_update_listeners();
}

void pm_scan_plugins() {
  bool ok = scan_vst3_plugins();
  // scan_XX_plugins...
  if (ok)
    notify_update_listeners();
  Log::info("Plugin scan complete!");
}

PluginInterface* pm_open_plugin(PluginUID uid) {
  if (uid == nullptr)
    return nullptr;
  ldb::DB* db = open_plugin_db();
  if (db == nullptr)
    return nullptr;
  defer(delete db);

  ldb::ReadOptions read_options;
  read_options.fill_cache = false;

  std::string bytes;
  ldb::Status status = db->Get(read_options, ldb::Slice((char*)uid, sizeof(PluginUID)), &bytes);
  if (!status.ok()) {
    if (status.IsNotFound())
      Log::error("Plugin not found in database");
    else
      Log::error("Cannot read plugin from database: {}", status.ToString());
    return nullptr;
  }

  PluginInfo plugin_info;
  std::memcpy(plugin_info.uid, uid, sizeof(PluginUID));
  ByteBuffer buffer((std::byte*)bytes.data(), bytes.size(), false);
  if (!decode_plugin_info(buffer, &plugin_info)) {
    Log::error("Corrupt plugin database entry, refusing to open plugin");
    return nullptr;
  }

  Log::debug("Opening plugin: {}", plugin_info.name);

  switch (plugin_info.format) {
    case PluginFormat::Native:
      Log::error("Native plugin format is not implemented");
      return nullptr;
    case PluginFormat::VST3:
      return vst3_open_plugin(uid, plugin_info);
    default:
      Log::error("Unknown plugin format {}", (uint32_t)plugin_info.format);
      return nullptr;
  }
}

void pm_close_plugin(PluginInterface* plugin) {
  if (plugin == nullptr)
    return;
  switch (plugin->format) {
    case PluginFormat::VST3: vst3_close_plugin(plugin); break;
    case PluginFormat::Native:
    default:
      // No native host exists, so there is no allocator that owns this
      // wrapper. Shut it down rather than leaking it silently; the
      // wrapper allocation itself cannot be reclaimed here.
      Log::error("Closing plugin with unimplemented format {}", (uint32_t)plugin->format);
      plugin->set_handler(nullptr, nullptr);
      plugin->stop_processing();
      plugin->shutdown();
      break;
  }
}
}  // namespace wb

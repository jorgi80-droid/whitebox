#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace wb {

// Small, SDK-free pieces of plugin lifecycle policy. Keeping them here
// lets the regression tests exercise the exact code the engine and the
// VST3 wrapper use, without needing a real VST3 module installed.

// A candidate plugin is fully set up before it is committed to a track.
// If setup fails, only the candidate is closed and whatever plugin the
// track already had keeps running untouched. If setup succeeds, the
// commit callback publishes the candidate (under the caller's lock) and
// only then is the replaced plugin closed.
template <typename Plugin, typename Setup, typename Commit, typename Close>
Plugin* install_plugin_candidate(Plugin*& slot, Plugin* candidate, Setup&& setup, Commit&& commit, Close&& close) {
  if (candidate == nullptr)
    return nullptr;
  if (!setup(candidate)) {
    close(candidate);
    return nullptr;
  }
  Plugin* replaced = slot;
  commit(candidate);
  if (replaced != nullptr && replaced != candidate)
    close(replaced);
  return candidate;
}

// Clamp a [first, first + count) track range to the tracks that exist.
struct TrackDeleteRange {
  uint32_t first = 0;
  uint32_t count = 0;
};

inline TrackDeleteRange normalize_track_delete_range(uint32_t track_count, uint32_t first, uint32_t count) {
  if (first >= track_count || count == 0)
    return {};
  return { first, std::min(count, track_count - first) };
}

// Number of buses that can actually be filled: never more than the
// wrapper allocated, never more than the caller supplied.
inline uint32_t bounded_bus_count(uint32_t allocated, uint32_t supplied) {
  return std::min(allocated, supplied);
}

// Sample offset for a queued parameter point: the start of the next
// block. Using max_samples_per_block - 1 (the old code) underflows
// when no block size was set and can exceed the actual block when it
// is smaller than the maximum.
inline uint32_t param_point_offset(uint32_t max_samples_per_block) {
  (void)max_samples_per_block;
  return 0;
}

// Restart flags mirror Steinberg::Vst::RestartFlags so this header does
// not need the VST3 SDK.
enum PluginRestartFlags : uint32_t {
  PluginRestartReloadComponent = 1u << 0,
  PluginRestartIoChanged = 1u << 1,
  PluginRestartParamValuesChanged = 1u << 2,
  PluginRestartLatencyChanged = 1u << 3,
  PluginRestartParamTitlesChanged = 1u << 4,
  PluginRestartMidiCcAssignmentChanged = 1u << 5,
  PluginRestartNoteExpressionChanged = 1u << 6,
  PluginRestartIoTitlesChanged = 1u << 7,
  PluginRestartPrefetchableSupportChanged = 1u << 8,
  PluginRestartRoutingInfoChanged = 1u << 9,
};

struct PluginRestartAction {
  bool restart_processing = false;  // IO or latency changed
  bool refresh_params = false;      // parameter values/titles changed
  bool reload_component = false;    // needs a fresh instance; unsupported
};

inline PluginRestartAction classify_plugin_restart(uint32_t flags) {
  PluginRestartAction action;
  action.restart_processing =
      (flags & (PluginRestartIoChanged | PluginRestartLatencyChanged | PluginRestartRoutingInfoChanged)) != 0;
  action.refresh_params = (flags & (PluginRestartParamValuesChanged | PluginRestartParamTitlesChanged |
                                     PluginRestartMidiCcAssignmentChanged | PluginRestartNoteExpressionChanged)) != 0;
  action.reload_component = (flags & PluginRestartReloadComponent) != 0;
  return action;
}

// Crash journal for in-process plugin scanning. Loading a .vst3 module
// runs third-party code in this process, so a broken module can take
// the host down mid-scan and there is no way to blacklist it after the
// fact from the crashed process. Instead, the path being scanned is
// written to a marker file before it is loaded and cleared when the
// module finishes. If a later scan finds a leftover marker, that module
// crashed (or hung) the previous scan: it is moved to a persistent
// blacklist and skipped. This does not prevent the first crash; it
// prevents the crash loop on every rescan. Deleting the blacklist file
// re-enables the module.
struct PluginScanJournal {
  std::filesystem::path marker_path;
  std::filesystem::path blacklist_path;
  std::vector<std::string> blacklisted;

  explicit PluginScanJournal(const std::filesystem::path& directory)
      : marker_path(directory / "plugin_scan_in_progress.txt"),
        blacklist_path(directory / "plugin_scan_blacklist.txt") {
  }

  static std::string normalize(const std::filesystem::path& path) {
    return path.lexically_normal().string();
  }

  // Load the blacklist and fold any leftover in-progress marker into it.
  // Returns false only when the directory cannot be prepared.
  bool begin_scan() {
    std::error_code ec;
    std::filesystem::create_directories(marker_path.parent_path(), ec);
    if (ec)
      return false;

    blacklisted.clear();
    if (std::ifstream in{ blacklist_path }) {
      std::string line;
      while (std::getline(in, line)) {
        if (!line.empty())
          blacklisted.push_back(line);
      }
    }

    std::string leftover;
    if (std::ifstream in{ marker_path }) {
      std::getline(in, leftover);
    }
    if (!leftover.empty() && !is_blacklisted(leftover)) {
      blacklisted.push_back(leftover);
      if (std::ofstream out{ blacklist_path, std::ios::app }) {
        out << leftover << '\n';
        out.flush();
      }
    }
    clear_in_progress();
    return true;
  }

  bool is_blacklisted(const std::string& normalized_path) const {
    return std::find(blacklisted.begin(), blacklisted.end(), normalized_path) != blacklisted.end();
  }

  bool is_blacklisted(const std::filesystem::path& path) const {
    return is_blacklisted(normalize(path));
  }

  // Record the module about to be loaded. The file is closed (flushed)
  // before returning so the marker survives a crash in module code.
  bool mark_in_progress(const std::filesystem::path& path) {
    std::ofstream out{ marker_path, std::ios::trunc };
    if (!out)
      return false;
    out << normalize(path) << '\n';
    out.flush();
    return out.good();
  }

  void clear_in_progress() {
    std::error_code ec;
    std::filesystem::remove(marker_path, ec);
  }
};

}  // namespace wb

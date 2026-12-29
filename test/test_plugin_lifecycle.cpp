#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "plughost/plugin_lifecycle.h"

using namespace wb;

namespace {

struct FakePlugin {
  int id;
  int close_count = 0;
};

}  // namespace

TEST_CASE("install_plugin_candidate keeps the old plugin when setup fails", "[plugin]") {
  FakePlugin old_plugin{ 1 };
  FakePlugin candidate{ 2 };
  FakePlugin* slot = &old_plugin;
  std::vector<int> closed;

  FakePlugin* result = install_plugin_candidate(
      slot, &candidate, [](FakePlugin*) { return false; },
      [&slot](FakePlugin* plugin) { slot = plugin; },
      [&closed](FakePlugin* plugin) {
        plugin->close_count++;
        closed.push_back(plugin->id);
      });

  REQUIRE(result == nullptr);
  REQUIRE(slot == &old_plugin);
  REQUIRE(old_plugin.close_count == 0);
  REQUIRE(candidate.close_count == 1);
  REQUIRE(closed == std::vector<int>{ 2 });
}

TEST_CASE("install_plugin_candidate closes the replaced plugin once after commit", "[plugin]") {
  FakePlugin old_plugin{ 1 };
  FakePlugin candidate{ 2 };
  FakePlugin* slot = &old_plugin;
  std::vector<std::string> events;

  FakePlugin* result = install_plugin_candidate(
      slot, &candidate,
      [&events](FakePlugin* plugin) {
        events.push_back("setup " + std::to_string(plugin->id));
        return true;
      },
      [&slot, &events](FakePlugin* plugin) {
        events.push_back("commit " + std::to_string(plugin->id));
        slot = plugin;
      },
      [&events](FakePlugin* plugin) {
        plugin->close_count++;
        events.push_back("close " + std::to_string(plugin->id));
      });

  REQUIRE(result == &candidate);
  REQUIRE(slot == &candidate);
  REQUIRE(old_plugin.close_count == 1);
  REQUIRE(candidate.close_count == 0);
  REQUIRE(events == std::vector<std::string>{ "setup 2", "commit 2", "close 1" });
}

TEST_CASE("install_plugin_candidate into an empty slot closes nothing", "[plugin]") {
  FakePlugin candidate{ 3 };
  FakePlugin* slot = nullptr;

  FakePlugin* result = install_plugin_candidate(
      slot, &candidate, [](FakePlugin*) { return true; },
      [&slot](FakePlugin* plugin) { slot = plugin; },
      [](FakePlugin* plugin) { plugin->close_count++; });

  REQUIRE(result == &candidate);
  REQUIRE(slot == &candidate);
  REQUIRE(candidate.close_count == 0);

  FakePlugin* null_result = install_plugin_candidate(
      slot, static_cast<FakePlugin*>(nullptr), [](FakePlugin*) { return true; }, [](FakePlugin*) {},
      [](FakePlugin*) {});
  REQUIRE(null_result == nullptr);
  REQUIRE(slot == &candidate);
}

TEST_CASE("normalize_track_delete_range clamps to existing tracks", "[plugin]") {
  REQUIRE(normalize_track_delete_range(5, 0, 5).count == 5);
  REQUIRE(normalize_track_delete_range(5, 3, 10).first == 3);
  REQUIRE(normalize_track_delete_range(5, 3, 10).count == 2);
  REQUIRE(normalize_track_delete_range(5, 5, 1).count == 0);
  REQUIRE(normalize_track_delete_range(5, 100, 1).count == 0);
  REQUIRE(normalize_track_delete_range(5, 0, 0).count == 0);
  REQUIRE(normalize_track_delete_range(0, 0, 1).count == 0);
  REQUIRE(normalize_track_delete_range(5, 4, 0xFFFFFFFFu).count == 1);
}

TEST_CASE("bounded_bus_count and param_point_offset never overflow", "[plugin]") {
  REQUIRE(bounded_bus_count(2, 1) == 1);
  REQUIRE(bounded_bus_count(1, 2) == 1);
  REQUIRE(bounded_bus_count(0, 4) == 0);
  REQUIRE(bounded_bus_count(4, 0) == 0);

  REQUIRE(param_point_offset(512) == 0);
  REQUIRE(param_point_offset(1) == 0);
  REQUIRE(param_point_offset(0) == 0);
}

TEST_CASE("classify_plugin_restart separates processing, params, and reload", "[plugin]") {
  auto none = classify_plugin_restart(0);
  REQUIRE_FALSE(none.restart_processing);
  REQUIRE_FALSE(none.refresh_params);
  REQUIRE_FALSE(none.reload_component);

  auto latency = classify_plugin_restart(PluginRestartLatencyChanged);
  REQUIRE(latency.restart_processing);
  REQUIRE_FALSE(latency.reload_component);

  auto io = classify_plugin_restart(PluginRestartIoChanged | PluginRestartParamTitlesChanged);
  REQUIRE(io.restart_processing);
  REQUIRE(io.refresh_params);

  auto reload = classify_plugin_restart(PluginRestartReloadComponent);
  REQUIRE(reload.reload_component);
  REQUIRE_FALSE(reload.restart_processing);
}

TEST_CASE("scan journal blacklists a module left in progress by a crash", "[plugin]") {
  namespace fs = std::filesystem;
  fs::path dir = fs::temp_directory_path() / "whitebox-test-scan-journal";
  std::error_code ec;
  fs::remove_all(dir, ec);

  const fs::path good = dir / "good.vst3";
  const fs::path bad = dir / "bad.vst3";

  {
    PluginScanJournal journal(dir);
    REQUIRE(journal.begin_scan());
    REQUIRE_FALSE(journal.is_blacklisted(bad));
    // Simulate a crash while scanning bad.vst3: marker is left behind.
    REQUIRE(journal.mark_in_progress(bad));
  }

  {
    PluginScanJournal journal(dir);
    REQUIRE(journal.begin_scan());
    REQUIRE(journal.is_blacklisted(bad));
    REQUIRE_FALSE(journal.is_blacklisted(good));
    // A module that finishes clears its marker and is not blacklisted.
    REQUIRE(journal.mark_in_progress(good));
    journal.clear_in_progress();
  }

  {
    PluginScanJournal journal(dir);
    REQUIRE(journal.begin_scan());
    REQUIRE(journal.is_blacklisted(bad));
    REQUIRE_FALSE(journal.is_blacklisted(good));
  }

  fs::remove_all(dir, ec);
}

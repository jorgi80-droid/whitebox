#pragma once

// Atomic whole-file replacement for project save (WB-009).
//
// The new content is written to a temporary file in the SAME
// directory as the target, flushed and fsync'd, then renamed over
// the target. Rename within one directory is atomic on POSIX and,
// with MOVEFILE_REPLACE_EXISTING, on Windows, so a crash or a failed
// write can never leave a truncated project behind: readers see
// either the complete old file or the complete new file. On any
// failure the temporary file is removed and the old file is left
// untouched.
//
// Kept in its own header (filesystem + stdio only) so it can be unit
// tested without linking the engine/UI, including fault injection.

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>

#ifdef WB_PLATFORM_WINDOWS
#include <Windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace wb {

// Test-only fault injection points. Production callers use None.
enum class AtomicWriteFault {
  None,
  FailWrite,   // pretend the temp-file write failed halfway
  FailRename,  // pretend the rename over the target failed
};

inline bool atomic_write_file(
    const std::filesystem::path& target,
    const void* data,
    size_t size,
    AtomicWriteFault fault = AtomicWriteFault::None) {
  if (target.empty() || (data == nullptr && size != 0))
    return false;

  std::filesystem::path dir = target.parent_path();
  if (dir.empty())
    dir = ".";
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec))
    return false;

  // Unique temp name in the same directory: pid + counter + random,
  // so concurrent saves and leftover temps never collide.
  static std::atomic<uint64_t> counter{ 0 };
  uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
  std::random_device rd;
  uint64_t rnd = ((uint64_t)rd() << 32) | (uint64_t)rd();
#ifdef WB_PLATFORM_WINDOWS
  uint64_t pid = (uint64_t)GetCurrentProcessId();
#else
  uint64_t pid = (uint64_t)getpid();
#endif
  std::filesystem::path temp = dir / (target.filename().string() + ".tmp-" + std::to_string(pid) + "-" +
                                      std::to_string(n) + "-" + std::to_string(rnd));

  auto cleanup = [&]() {
    std::error_code remove_ec;
    std::filesystem::remove(temp, remove_ec);
  };

#ifdef WB_PLATFORM_WINDOWS
  FILE* file = _wfopen(temp.c_str(), L"wb");
#else
  FILE* file = std::fopen(temp.c_str(), "wb");
#endif
  if (file == nullptr)
    return false;

  bool ok = true;
  if (fault == AtomicWriteFault::FailWrite) {
    // Write only part of the payload, then fail like a full disk.
    if (size > 1)
      (void)std::fwrite(data, 1, size / 2, file);
    ok = false;
  } else if (size != 0 && std::fwrite(data, 1, size, file) != size) {
    ok = false;
  }
  if (ok && std::fflush(file) != 0)
    ok = false;
  if (ok) {
#ifdef WB_PLATFORM_WINDOWS
    if (_commit(_fileno(file)) != 0)
      ok = false;
#else
    if (::fsync(::fileno(file)) != 0)
      ok = false;
#endif
  }
  if (std::fclose(file) != 0)
    ok = false;
  if (!ok) {
    cleanup();
    return false;
  }

  if (fault == AtomicWriteFault::FailRename) {
    cleanup();
    return false;
  }

#ifdef WB_PLATFORM_WINDOWS
  if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    cleanup();
    return false;
  }
#else
  if (std::rename(temp.c_str(), target.c_str()) != 0) {
    cleanup();
    return false;
  }
  // Best-effort directory fsync so the rename itself is durable.
  // Failure here does not undo a completed rename.
  if (FILE* dir_file = std::fopen(dir.c_str(), "rb")) {
    (void)::fsync(::fileno(dir_file));
    std::fclose(dir_file);
  }
#endif
  return true;
}

}  // namespace wb

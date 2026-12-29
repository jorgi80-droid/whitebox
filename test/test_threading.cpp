#include "catch_amalgamated.hpp"

#include <atomic>
#include <thread>
#include <vector>

#include "core/queue.h"
#include "core/thread.h"
#include "engine/audio_record.h"

using namespace wb;

TEST_CASE("ConcurrentRingBuffer push never blocks when full", "[threading]") {
  ConcurrentRingBuffer<int> queue;
  REQUIRE(queue.set_capacity(4));  // 3 usable slots

  REQUIRE(queue.push(1));
  REQUIRE(queue.push(2));
  REQUIRE(queue.push(3));
  // Full: dropped and counted, not spun on. If push() ever blocks
  // again this test hangs instead of failing, which is the point.
  REQUIRE_FALSE(queue.push(4));
  REQUIRE_FALSE(queue.try_push(5));
  REQUIRE(queue.dropped_count() == 2);

  int value = 0;
  REQUIRE(queue.pop(value));
  REQUIRE(value == 1);
  REQUIRE(queue.push(6));
  REQUIRE(queue.pop(value));
  REQUIRE(value == 2);
  REQUIRE(queue.pop(value));
  REQUIRE(value == 3);
  REQUIRE(queue.pop(value));
  REQUIRE(value == 6);
  REQUIRE_FALSE(queue.pop(value));
}

TEST_CASE("ConcurrentRingBuffer set_capacity validates and resets", "[threading]") {
  ConcurrentRingBuffer<int> queue;

  // No storage yet: push/pop fail safely instead of modulo zero.
  REQUIRE_FALSE(queue.push(1));
  REQUIRE(queue.dropped_count() == 1);
  int value = 0;
  REQUIRE_FALSE(queue.pop(value));

  REQUIRE_FALSE(queue.set_capacity(0));
  REQUIRE_FALSE(queue.set_capacity(1));
  REQUIRE(queue.set_capacity(8));
  REQUIRE(queue.push(10));
  REQUIRE(queue.push(11));

  // Resize restarts positions: stale indices must not survive into
  // the new allocation, and old contents are gone.
  REQUIRE(queue.set_capacity(4));
  REQUIRE_FALSE(queue.pop(value));
  REQUIRE(queue.push(20));
  REQUIRE(queue.pop(value));
  REQUIRE(value == 20);

  // Invalid resize keeps the previous storage usable.
  REQUIRE_FALSE(queue.set_capacity(1));
  REQUIRE(queue.push(21));
  REQUIRE(queue.pop(value));
  REQUIRE(value == 21);
}

TEST_CASE("ConcurrentRingBuffer SPSC stress keeps order", "[threading]") {
  ConcurrentRingBuffer<uint32_t> queue;
  REQUIRE(queue.set_capacity(1024));

  constexpr uint32_t total = 200000;
  std::atomic_bool producer_done{ false };
  uint64_t received = 0;
  uint32_t expected = 0;
  bool order_ok = true;

  std::thread consumer([&] {
    uint32_t value = 0;
    while (!producer_done.load(std::memory_order_acquire) || received + queue.dropped_count() < total) {
      if (queue.pop(value)) {
        if (value < expected)
          order_ok = false;
        expected = value + 1;
        received++;
      } else {
        std::this_thread::yield();
      }
    }
  });

  for (uint32_t i = 0; i < total; i++)
    queue.push(i);  // drops are counted, producer never blocks
  producer_done.store(true, std::memory_order_release);
  consumer.join();

  REQUIRE(order_ok);
  REQUIRE(received + queue.dropped_count() == total);
  REQUIRE(received > 0);
}

TEST_CASE("RingBuffer bounds and size accounting", "[threading]") {
  RingBuffer<int> buffer(3);
  REQUIRE(buffer.push(1));
  REQUIRE(buffer.push(2));
  REQUIRE(buffer.push(3));
  REQUIRE_FALSE(buffer.push(4));

  int value = 0;
  REQUIRE(buffer.pop(value));
  REQUIRE(value == 1);
  REQUIRE(buffer.push(4));
  REQUIRE(buffer.pop(value));
  REQUIRE(value == 2);
  REQUIRE(buffer.pop(value));
  REQUIRE(value == 3);
  REQUIRE(buffer.pop(value));
  REQUIRE(value == 4);
  REQUIRE_FALSE(buffer.pop(value));

  RingBuffer<int> empty(0);
  REQUIRE_FALSE(empty.push(1));
  REQUIRE_FALSE(empty.pop(value));
}

TEST_CASE("Spinlock try_lock reports contention", "[threading]") {
  Spinlock lock;
  REQUIRE(lock.try_lock());
  REQUIRE_FALSE(lock.try_lock());
  lock.unlock();
  REQUIRE(lock.try_lock());
  lock.unlock();
}

TEST_CASE("AudioRecordQueue drops instead of blocking the writer", "[threading]") {
  AudioRecordQueue queue;
  std::vector<TrackInputGroup> groups;
  groups.emplace_back(TrackInput{ TrackInputType::ExternalStereo, 0 }.as_packed_u32(), nullptr);
  queue.start(AudioFormat::F32, 16, groups);

  REQUIRE(queue.begin_write(16));
  queue.end_write();
  REQUIRE(queue.size() == 16);

  // Full: the audio thread gets a refusal and a drop count, not a wait.
  REQUIRE_FALSE(queue.begin_write(16));
  REQUIRE(queue.dropped_frames() == 16);
  queue.end_write();  // no-op after a refused begin_write
  REQUIRE(queue.size() == 16);

  // Oversized writes are dropped whole.
  REQUIRE_FALSE(queue.begin_write(17));
  REQUIRE(queue.dropped_frames() == 33);

  REQUIRE(queue.begin_read(16));
  queue.end_read();
  REQUIRE(queue.size() == 0);
  REQUIRE(queue.begin_write(8));
  queue.end_write();
  REQUIRE(queue.size() == 8);

  queue.stop();
}

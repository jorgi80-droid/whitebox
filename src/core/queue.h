#pragma once

#include "common.h"
#include "thread.h"
#include "types.h"

#include <cstring>

namespace wb {

template<typename T, size_t LocalBufferSize>
  requires std::is_trivial_v<T>
struct LocalQueue {
  T local_storage[LocalBufferSize]{};
  size_t capacity = LocalBufferSize;
  T* data;
  T* read_ptr;
  T* write_ptr;

  LocalQueue() : data(local_storage), read_ptr(data), write_ptr(data) {
  }

  ~LocalQueue() {
    if (data != local_storage)
      std::free(data);
  }

  inline bool push(const T& value) {
    if (num_items_written() == capacity)
      if (!reserve(capacity + (capacity / 2) + 1))
        return false;

    *write_ptr = value;
    write_ptr++;

    return true;
  }

  inline bool push(T&& value) {
    if (num_items_written() == capacity)
      if (!reserve(capacity + (capacity / 2) + 1))
        return false;

    *write_ptr = std::move(value);
    write_ptr++;

    return true;
  }

  inline T* pop() noexcept {
    if (write_ptr == read_ptr)
      return nullptr;

    return read_ptr++;
  }

  inline T* pop_all() noexcept {
    T* tmp = read_ptr;
    read_ptr = write_ptr;
    return tmp;
  }

  inline T& front() {
    return *read_ptr;
  }
  inline const T& front() const {
    return *read_ptr;
  }
  inline T& back() {
    return *(write_ptr - 1);
  }
  inline const T& back() const {
    return *(write_ptr - 1);
  }
  inline size_t size() const noexcept {
    return write_ptr - read_ptr;
  }
  inline size_t num_items_written() const noexcept {
    return write_ptr - data;
  }
  inline size_t num_items_read() const noexcept {
    return read_ptr - data;
  }
  inline bool empty() const noexcept {
    return size() == 0;
  }

  inline void clear() noexcept {
    write_ptr = data;
    read_ptr = data;
  }

  bool reserve(size_t n) noexcept {
    if (n > capacity) {
      T* new_storage = (T*)std::malloc(n * sizeof(T));

      if (new_storage == nullptr)
        return false;

      // Save offsets before replacing data: num_items_read()/written()
      // are computed relative to data, so reading them after the
      // assignment would produce garbage pointers.
      const size_t read_offset = num_items_read();
      const size_t write_offset = num_items_written();

      std::memcpy(new_storage, data, write_offset * sizeof(T));

      if (data != local_storage)
        std::free(data);

      data = new_storage;
      read_ptr = new_storage + read_offset;
      write_ptr = new_storage + write_offset;
      capacity = n;
    }

    return true;
  }
};

template<Trivial T>
struct RingBuffer {
  uint32_t write_pos_{};
  uint32_t read_pos_{};
  uint32_t capacity_{};
  uint32_t size_{};
  T* data_{};

  explicit RingBuffer(uint32_t capacity) : capacity_{ capacity } {
    if (capacity_ > 0)
      data_ = (T*)std::malloc(sizeof(T) * capacity_);
  }

  ~RingBuffer() {
    std::free(data_);
  }

  RingBuffer(const RingBuffer&) = delete;
  RingBuffer& operator=(const RingBuffer&) = delete;

  bool push(const T& value) {
    if (data_ == nullptr || size_ >= capacity_)
      return false;
    data_[write_pos_] = value;
    write_pos_ = (write_pos_ + 1) % capacity_;
    size_++;
    return true;
  }

  bool pop(T& value) {
    if (data_ == nullptr || size_ == 0)
      return false;
    value = data_[read_pos_];
    read_pos_ = (read_pos_ + 1) % capacity_;
    size_--;
    return true;
  }
};

// Single-producer / single-consumer ring buffer for UI -> audio
// messages. push() NEVER blocks: when the queue is full the value is
// dropped and counted, because a producer spinning here can hang the
// UI (or a plugin editor thread) forever if the audio thread stops
// consuming. Callers that must not lose the final value (track
// parameters) keep a coalesced pending copy, see Track.
template<Trivial T>
struct ConcurrentRingBuffer {
  static constexpr auto cache_size_ = 64;

  alignas(cache_size_) std::atomic<uint32_t> write_pos_{};
  alignas(cache_size_) std::atomic<uint32_t> read_pos_{};
  alignas(cache_size_) std::atomic<uint64_t> dropped_{};
  T* data_{};
  uint32_t capacity_{};

  ~ConcurrentRingBuffer() {
    if (data_)
      std::free(data_);
  }

  ConcurrentRingBuffer() = default;
  ConcurrentRingBuffer(const ConcurrentRingBuffer&) = delete;
  ConcurrentRingBuffer& operator=(const ConcurrentRingBuffer&) = delete;

  // Not thread-safe: call only while neither producer nor consumer
  // is running (construction / audio stopped). Capacity is the
  // storage size; usable slots are capacity - 1 so full and empty
  // stay distinguishable. Invalid or unallocatable capacities are
  // rejected without touching the previous storage, and positions
  // always restart at zero so a resize cannot leave stale indices
  // pointing outside the new allocation.
  bool set_capacity(size_t capacity) {
    if (capacity < 2 || capacity > 0xFFFFFFFFull)
      return false;
    T* new_data = (T*)std::malloc(sizeof(T) * capacity);
    if (new_data == nullptr)
      return false;
    std::free(data_);
    data_ = new_data;
    capacity_ = (uint32_t)capacity;
    write_pos_.store(0, std::memory_order_relaxed);
    read_pos_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    return true;
  }

  inline bool try_push(const T& value) {
    if (data_ == nullptr || capacity_ < 2) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    uint32_t write_pos = write_pos_.load(std::memory_order_relaxed);
    uint32_t read_pos = read_pos_.load(std::memory_order_acquire);
    uint32_t next_write_pos = (write_pos + 1) % capacity_;

    if (next_write_pos == read_pos) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }

    data_[write_pos] = value;
    write_pos_.store(next_write_pos, std::memory_order_release);
    return true;
  }

  // Non-blocking by design (see above). Returns false when dropped.
  inline bool push(const T& value) {
    return try_push(value);
  }

  inline bool pop(T& value) {
    if (data_ == nullptr || capacity_ < 2)
      return false;
    uint32_t write_pos = write_pos_.load(std::memory_order_acquire);
    uint32_t read_pos = read_pos_.load(std::memory_order_relaxed);

    if (write_pos == read_pos)
      return false;

    value = data_[read_pos];
    read_pos = (read_pos + 1) % capacity_;
    read_pos_.store(read_pos, std::memory_order_release);
    return true;
  }

  inline uint64_t dropped_count() const {
    return dropped_.load(std::memory_order_relaxed);
  }
};

}  // namespace wb

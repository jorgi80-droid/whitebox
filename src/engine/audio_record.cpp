#include "audio_record.h"

#include "track_input.h"

namespace wb {

void AudioRecordQueue::start(AudioFormat format, uint32_t buffer_size, std::vector<TrackInputGroup>& input_groups) {
  // A restarted queue starts empty: stale positions/size from the
  // previous session would corrupt the first blocks.
  writer_.pos.store(0, std::memory_order_relaxed);
  reader_.pos.store(0, std::memory_order_relaxed);
  writer_.should_signal.store(0, std::memory_order_relaxed);
  reader_.should_signal.store(0, std::memory_order_relaxed);
  size_.store(0, std::memory_order_relaxed);
  dropped_frames_.store(0, std::memory_order_relaxed);
  write_in_progress_ = false;
  current_write_pos = current_write_size = next_write_pos = next_write_size = 0;
  current_read_pos = current_read_size = next_read_pos = next_read_size = 0;
  uint32_t idx = 0;
  buffer_capacity_ = buffer_size;
  sample_size_ = get_audio_format_size(format);
  buffers_.resize(input_groups.size());
  for (auto& [type, attr] : input_groups) {
    auto input = TrackInput::from_packed_u32(type);
    uint32_t channel_count = (input.type == TrackInputType::ExternalMono) ? 1 : 2;
    buffers_[idx].init(channel_count, buffer_size, format);
    idx++;
  }
  reader_mtx_.lock();
  running_ = true;
  reader_mtx_.unlock();
  reader_cv_.notify_one();
}

void AudioRecordQueue::stop() {
  reader_mtx_.lock();
  running_ = false;
  reader_mtx_.unlock();
  reader_cv_.notify_all();
  size_.notify_all();
}

bool AudioRecordQueue::begin_write(uint32_t write_size) {
  write_in_progress_ = false;
  if (buffer_capacity_ == 0 || write_size == 0 || write_size > buffer_capacity_) {
    dropped_frames_.fetch_add(write_size, std::memory_order_relaxed);
    return false;
  }
  uint32_t size = size_.load(std::memory_order_acquire);
  if (buffer_capacity_ - size < write_size) {
    // Reader is behind: drop this block and record it. The audio
    // thread must never wait here (it used to size_.wait()).
    dropped_frames_.fetch_add(write_size, std::memory_order_relaxed);
    return false;
  }
  uint32_t write_pos = writer_.pos.load(std::memory_order_relaxed);
  current_write_pos = write_pos;
  current_write_size = write_size;
  next_write_pos = (write_pos + write_size) % buffer_capacity_;
  next_write_size = size + write_size;
  write_in_progress_ = true;
  return true;
}

void AudioRecordQueue::end_write() {
  if (!write_in_progress_)
    return;
  write_in_progress_ = false;
  writer_.pos.store(next_write_pos, std::memory_order_release);
  size_.store(next_write_size, std::memory_order_release);
  if (writer_.should_signal.exchange(0, std::memory_order_release))
    reader_cv_.notify_all();  // Notify reader thread
}

bool AudioRecordQueue::begin_read(uint32_t read_size) {
  for (;;) {
    uint32_t size = size_.load(std::memory_order_acquire);

    if (size >= read_size) {
      uint32_t read_pos = reader_.pos.load(std::memory_order_relaxed);
      uint32_t write_pos = writer_.pos.load(std::memory_order_acquire);
      current_read_pos = read_pos;
      current_read_size = read_size;
      next_read_pos = (read_pos + read_size) % buffer_capacity_;
      next_read_size = read_size;
      break;
    }

    writer_.should_signal.store(1, std::memory_order_release);
    std::unique_lock<std::mutex> lock(reader_mtx_);
    reader_cv_.wait(lock, [size, this] { return size != size_.load(std::memory_order_relaxed) || !running_; });
    if (!running_)
      return false;
  }
  return true;
}

void AudioRecordQueue::end_read() {
  reader_.pos.store(next_read_pos, std::memory_order_release);
  size_.fetch_sub(next_read_size, std::memory_order_release);
  if (reader_.should_signal.exchange(0, std::memory_order_release))
    size_.notify_one();  // Notify writer thread
}

}  // namespace wb
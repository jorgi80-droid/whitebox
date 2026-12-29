#include "audio_io.h"

#include "core/debug.h"

namespace wb {

AudioIO* g_audio_io;

extern AudioIO* create_audio_io_wasapi();
extern AudioIO* create_audio_io_pulseaudio();
extern AudioIO* create_audio_io_asio();

void init_audio_io(AudioIOType type) {
  Log::info("Initializing audio I/O...");
  switch (type) {
    case AudioIOType::WASAPI: g_audio_io = create_audio_io_wasapi(); break;
    case AudioIOType::ASIO: g_audio_io = create_audio_io_asio(); break;
    case AudioIOType::PulseAudio: g_audio_io = create_audio_io_pulseaudio(); break;
    default:
      // Unimplemented backends fail cleanly so config can fall
      // back instead of asserting in a release build (WB-018).
      Log::error("Audio I/O type not implemented on this platform");
      g_audio_io = nullptr;
      break;
  }
}

void shutdown_audio_io() {
  if (!g_audio_io)
    return;
  g_audio_io->close_device();
  delete g_audio_io;
  g_audio_io = nullptr;
}

}  // namespace wb

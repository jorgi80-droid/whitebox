# CHANGELOG — Whitebox

Catatan update dan perubahan fork `jorgi80-droid/whitebox` (master).
Bug yang masih tersedia dicatat di `BUGS.md`.

Aturan log (keputusan Camila, 2026-12-30):

- Setiap perubahan dicatat di sini dalam commit yang sama dengan
  perubahannya, lengkap tanggal dan jam WIB (Asia/Jakarta), ringkasan,
  file yang disentuh, dan cara verifikasi.
- Bug yang difix ditandai fixed bertanggal di `BUGS.md`, tidak dihapus
  tanpa jejak.

---

## 2026-12-30 02:42 WIB — Driver ASIO Windows + fallback WASAPI (WB-018, WB-022)

Basis: master `b5372a1`. Laporan Camila 2026-12-30 02:42 WIB: paket sebelumnya
dicoba play lagu di Windows masih patah-patah, minta driver ASIO
terbaik untuk DAW dengan widest compatibility, ringan, fungsi oke.

### Keputusan driver

- ASIO primer untuk DAW: driver vendor, ASIO4ALL, dan FlexASIO
  berbagi interface latency rendah, kontrol buffer/sample rate,
  multi-channel, dan control panel yang sama.
- WASAPI exclusive/shared tetap fallback otomatis bila ASIO tidak
  ada atau gagal init/start, supaya tetap jalan di semua Windows.
- WDM-KS ditolak (rapuh antar-device), DirectSound ditolak (tidak
  ada jalur monitoring latency rendah yang layak dipertahankan).
- Lisensi: tidak ada kode/header/binary Steinberg ASIO SDK yang
  dipakai atau didistribusikan; deklarasi ABI host minimal ditulis
  sendiri di `src/engine/audio_io_asio.cpp`, driver dimuat dari
  sistem user.

### Ditambah / diperbaiki

- WB-018 backend ASIO Windows nyata
  (`src/engine/audio_io_asio.cpp`, `src/engine/asio_logic.h`):
  enumerasi driver terdaftar `HKLM\SOFTWARE\ASIO` (termasuk
  ASIO4ALL/FlexASIO), init COM, getChannels, getBufferSize
  min/max/preferred/granularity, can/get/setSampleRate,
  createBuffers input+output stereo, callback
  bufferSwitch/bufferSwitchTimeInfo, sampleRateDidChange,
  reset/buffer-size/resync request ditangani lewat restart event,
  latenciesChanged, outputReady bila driver mendukung,
  start/stop/disposeBuffers, control panel driver, latency
  input/output dilaporkan. Format Int16/24/32, Float32/64,
  Int32 valid-bit 16/18/20/24, LSB dan MSB dikonversi ke engine.
- WB-018 Settings Audio: Type ASIO muncul di Windows berlabel
  recommended, combo ASIO Driver, tombol ASIO Control Panel,
  sample rate yang didukung driver, buffer hanya ukuran valid
  driver (preferred ditandai), latency ms ditampilkan. Ganti
  driver/type berlaku tanpa restart aplikasi.
  File: `src/ui/settings.cpp`, `src/config.cpp`,
  `src/engine/audio_io.h`, `src/engine/audio_io.cpp`,
  `CMakeLists.txt` (link `advapi32`/`ole32`).
- WB-018/WB-022 default Windows: settings lama (< 0.0.3) sekali
  dimigrasi WASAPI -> ASIO bila driver terdaftar, pilihan tersimpan
  sesudahnya dan bisa dikembalikan manual; settings baru memilih
  ASIO bila ada. ASIO gagal/tidak ada jatuh ke WASAPI dengan pesan
  error jelas, tidak crash, tidak senyap.
- WB-022 jalur patah-patah: buffer ASIO mulai dari preferred
  driver dan di-snap ke ukuran valid sebelum engine dikonfigurasi
  (block engine = block driver); callback ASIO tanpa alokasi,
  lock, logging, atau polling; makro log parameter track yang
  masih bisa aktif di Debug diperbaiki (`#ifdef` -> `#if ... &&`)
  di `src/engine/track.cpp`.

### Verifikasi

- Test terisolasi ASan+UBSan: asio_logic + audio_io_logic
  155 assertions/12 test cases lulus; suite gabungan
  asio/vector/queue/threading/plugin-lifecycle/project
  621 assertions/33 test cases lulus.
- Cross-build Windows x86-64 Release MinGW exit 0, paket testable
  baru dibuat dari build ini (hash di laporan pengiriman).
- Belum teruji: ASIO nyata di Windows Camila (driver vendor/
  ASIO4ALL/FlexASIO, play tidak patah, control panel, cabut
  device) — itu tujuan paket ujicoba ini. Routing masih stereo
  2 in/2 out; CoreAudio/ALSA/JACK/PipeWire tetap belum ada.

## 2026-12-30 01:50 WIB — Build Windows siap ujicoba: portabilitas MinGW (WB-021)

Basis: master `2adc6e3` (P1 WASAPI selesai). Tetap kode yang ada
(C++/ImGui/Vulkan), tanpa TypeScript/WebView2/QML.

### Diperbaiki

- WB-021 kapitalisasi header/library Windows dinormalkan ke
  lowercase agar cross-build MinGW di Linux jalan (MSVC tidak
  terpengaruh, filesystem Windows case-insensitive):
  `windows.h`, `audioclient.h`, `functiondiscoverykeys_devpkey.h`,
  `psapi.h`, `shlobj.h`, `shobjidl.h`, link `avrt`/`dwmapi`.
  File: `src/core/fs.cpp`, `src/core/fs_win32.cpp`,
  `src/core/memory.cpp`, `src/core/mem_info.cpp`,
  `src/core/timing.cpp`, `src/core/thread.cpp`,
  `src/engine/audio_io_wasapi.cpp`, `src/engine/project_atomic.h`,
  `src/gfx/vsync_provider.cpp`, `src/window_manager.cpp`,
  `CMakeLists.txt`.
- WB-021 `src/gfx/vsync_provider.cpp`: `d3dkmthk.h` hanya dipakai
  bila tersedia (`__has_include`); MinGW memakai fallback
  `DwmFlush()`. MSVC tetap jalur D3DKMT.
- WB-021 `src/core/thread.cpp`: SEH `__try/__except` penamaan
  thread hanya untuk MSVC; MinGW melewatinya.
- WB-021 `CMakeLists.txt`: link `ksuser` untuk GUID
  `KSDATAFORMAT_SUBTYPE_*` di MinGW; runtime MinGW di-static-link
  (`-static-libgcc -static-libstdc++`) agar paket ujicoba tidak
  membawa DLL runtime lepas selain `libwinpthread-1.dll`.
- Label versi terlihat: judul jendela `whitebox 0.1.0`
  (`WB_VERSION_STRING` dari versi CMake,
  `src/window_manager.cpp`), dan `taskbar_list->Release()` di
  shutdown kini dicek null.

### Verifikasi

- Cross-build Windows x86-64 Release sungguhan di Linux:
  MinGW-w64 GCC 13 posix + Ninja + glslc, configure CPM semua
  dependensi terunduh, build selesai exit 0.
- Hasil `whitebox.exe` PE32+ x86-64; imports hanya DLL sistem
  Windows plus `libwinpthread-1.dll` yang disertakan di paket.
- Belum teruji: menjalankan exe di Windows Camila (WASAPI,
  Vulkan/D3D11, VST3) — itu tujuan paket ujicoba ini.

---

## 2026-12-30 01:16 WIB — P1 WB-013/WB-015/WB-014: driver WASAPI dan settings audio

Basis: master `fc5e20d`. Tetap kode yang ada (C++/ImGui/Vulkan),
tanpa TypeScript/WebView2/QML.

### Diperbaiki

- WB-013 `src/engine/audio_io_wasapi.cpp`: channel input/output
  tidak lagi tertukar di probing format, mask, dan max channel.
  Exclusive mode channel_count diset dari stream yang dibuka
  (stereo), UI exclusive diaktifkan karena jalurnya lengkap, dan
  kegagalan exclusive jatuh ke shared dengan log, bukan diam.
- WB-013 close tidak hang: thread dibangunkan lewat stop event
  sebelum join dan wait memakai timeout, bukan INFINITE. Tanpa
  input atau tanpa output device tidak null-deref; stream
  output-only dan input-only ditangani. Semua HRESULT penting
  dicek: EnumAudioEndpoints, GetCount, Item, GetId,
  OpenPropertyStore, GetDefaultAudioEndpoint (tidak ada default
  adalah keadaan normal), Activate, GetMixFormat,
  GetSharedModeEnginePeriod (fallback periode device),
  GetDevicePeriod, Initialize, SetEventHandle, GetBufferSize,
  GetService, Start/Stop, GetBuffer/ReleaseBuffer,
  GetCurrentPadding.
- WB-013 format shared dideteksi dari container + valid bits
  (`src/engine/audio_io_logic.h`), bukan GUID SubFormat saja yang
  tidak bisa membedakan I16/I24/I24_X8/I32. Sample rate shared
  input/output berbeda ditolak eksplisit sebelum start (belum ada
  resampler), lalu config mencoba output-only agar playback tetap
  jalan. Device ditambah/dicabut/default berubah me-rescan dan
  me-restart engine bila device aktif hilang.
- WB-014 input non-F32 sekarang dikonversi benar
  (`src/core/audio_format_conv.*`, `src/core/audio_buffer.h`:
  I16/I24/I24_X8 left-justified/I32), format tak dikenal jadi
  silence, bukan assert yang hilang di Release. Interleave I24
  menulis tiap channel di offsetnya sendiri. Buffer audio dan
  queue capture dialokasikan di `start()` sebelum thread dibuat;
  tidak ada alokasi, logging, atau assert format di thread audio.
  `AudioBuffer` move semantics benar (sebelumnya assign menyalin
  pointer lalu temporary membebaskannya), dan
  `allocate_aligned` Linux membulatkan ukuran ke alignment.
- WB-015 `src/config.cpp` + `src/ui/settings.cpp`:
  `input_device_id` tersimpan dari device input (sebelumnya dari
  output), ID device FNV-1a stabil antar-build (pilihan lama
  sekali jatuh ke default), exclusive mode dan format input/output
  tersimpan dan termuat, nilai settings salah tipe jatuh ke
  fallback bukan throw, buffer size di-align ke atas dengan guard
  alignment 0, daftar buffer UI selalu aligned dan naik, dan
  pause/stop audio engine benar-benar menghentikan stream/device.

### Verifikasi

- Test baru `test/test_audio_io_logic.cpp`: device ID stabil,
  deteksi format dari bit depth, channel mask, buffer alignment,
  nama format settings, konversi input non-F32, offset interleave
  I24. Suite terisolasi ASan+UBSan (vector, queue, threading,
  plugin lifecycle, audio_io_logic): 473 assertions dalam 29
  test cases, semua lulus (89 assertions baru).
- `audio_io_wasapi.cpp`, `config.cpp`, dan `settings.cpp` lulus
  syntax-check dengan stub header Windows/ImGui/fmt/spdlog.
- Belum terverifikasi: build MSVC dan WASAPI nyata di Windows
  Camila, termasuk exclusive mode, cabut device saat bunyi, dan
  tutup aplikasi saat playback. Sisa WB-014/WB-015 dicatat di
  BUGS.md (routing channel tetap stereo, belum ada latency
  compensation, plugin pihak ketiga di luar kendali host).


## 2026-12-30 01:07 WIB — P0 WB-009: save atomik dan field project lengkap

Basis: master `04a4b6f`. Tetap C++, master fork saja. Format project
tetap versi 1; field baru opsional, file v1 lama tetap terbaca dan
pembaca lama mengabaikan kunci baru.

### Diperbaiki

- WB-009 `src/engine/project_atomic.h` (baru) dan
  `src/engine/project.cpp`: project diserialisasi penuh ke memori
  dulu, lalu ditulis ke file sementara di direktori yang sama,
  di-flush dan di-fsync, kemudian di-rename atomik menggantikan
  file lama (Windows `MoveFileExW` replace + write-through).
  Gagal tulis/flush/rename membersihkan file sementara dan file
  lama tidak berubah. `src/app.cpp`: save gagal saat keluar tidak
  lagi `assert(false)` dan aplikasi tidak jadi ditutup.
- WB-009 field yang sekarang tersimpan dan termuat kembali: clip
  `speed`, `main_vol` nyata (`Engine::main_volume_db`, diterapkan
  ke output di `Engine::process`), track input
  (`input_type`/`input_index`/`armed`, didaftarkan ulang saat
  load), dan referensi plugin per track (format, UID 16 byte,
  nama, nilai parameter ternormalisasi). Solo/active memang sudah
  tersimpan sebelumnya dan tetap begitu.
- WB-009 plugin dibuka ulang saat load lewat
  `Engine::add_plugin_to_track` dan nilai parameternya
  diterapkan. Plugin yang tidak bisa dibuka (tidak ada di DB atau
  audio belum terkonfigurasi) referensinya tetap disimpan di track
  (`Track::saved_plugin_ref`) dan ditulis kembali pada save
  berikutnya, tidak hilang diam-diam.
- WB-009 asset null/tak terdaftar dan clip type tak dikenal saat
  save sekarang error eksplisit, bukan indeks 0 diam-diam dan
  bukan `WB_UNREACHABLE`. Clip kosong placeholder tetap tersimpan
  tanpa data.
- `src/plughost/plugin_interface.h`: instance mengingat UID DB-nya
  dan ada API `get/set_param_normalized_value`;
  `src/plughost/vst3host.cpp` mengimplementasikannya lewat
  controller VST3. State blob opaque belum ada API-nya, jadi yang
  dipersist adalah nilai parameter, dicatat apa adanya di BUGS.md.
- `src/engine/project_validate.h`: validasi field opsional baru
  (input, plugin UID/params) dengan batas sanity; validasi WB-002
  tetap berlaku. `src/core/serdes.h`: `MsgpackWriter` kini template
  atas writer, bisa menulis ke buffer memori.

### Verifikasi

- Test terisolasi ASan+UBSan `test_project`: 171 assertions dalam
  6 test cases lulus (sebelumnya 144/4), termasuk atomic write
  create/replace, fault injection gagal tulis dan gagal rename
  yang membuktikan file lama utuh dan tidak ada sisa file
  sementara, serta round-trip byte field WB-009.
- Test lama vector/queue/threading/plugin-lifecycle tetap lulus:
  384 assertions dalam 22 test cases.
- `src/engine/project.cpp` dan `src/engine/engine.cpp` lulus
  syntax-check terisolasi dengan stub header.
- Belum teruji: build penuh CMake/MSVC, VST3 SDK nyata, dan di
  Windows Camila — save/load project berplugin, plugin hilang
  dari DB, dan main volume harus dibuktikan di mesinnya.

---

## 2026-12-30 00:58 WIB — P0 WB-005/WB-007: disiplin threading UI vs audio

Basis: master `6094cc2`. Tetap C++, master fork saja.

### Diperbaiki

- WB-005 `src/engine/engine.h`: aturan threading didokumentasikan di
  kode — satu `editor_lock` untuk UI/editor dan audio thread; mutasi
  struktur hanya saat audio stop atau di bawah lock itu; objek
  di-unpublish di bawah lock dan dihancurkan sesudah unlock; pesan
  UI ke audio non-blocking; tidak ada logging/alokasi/wait di thread
  audio.
- WB-005 `src/engine/engine.cpp`: `set_audio_channel_config` (resize
  mixing/effect buffer), `solo_track`, `arm_track_recording`,
  `set_track_input`, `move_track`, dan `get_song_length` kini di
  bawah `editor_lock` dengan cek bounds; helper
  `set_track_input_locked_` mencegah deadlock dari `delete_track`
  yang sudah memegang lock. `update_audio_visualization` mengambil
  snapshot daftar track di bawah lock. New/Open project sudah
  menghentikan audio sebelum clear/load dan tetap begitu.
  `record()` men-join recorder thread lama sebelum menggantinya.
- WB-007 `src/engine/engine.cpp`: `Engine::process` memakai
  `try_lock` — bila edit struktural sedang berjalan, block itu
  dibuang sebagai silence dan dihitung di `dropped_process_blocks`,
  thread realtime tidak lagi spin menunggu editor. Lock tetap
  dipegang selama block (itu yang membuat track yang di-unpublish
  lalu dihapus aman tanpa refcount/epoch); clipping output dipindah
  ke luar lock. Sample rate/beat duration tidak valid menghasilkan
  silence, bukan division by zero.
- WB-007 `src/core/queue.h`: `ConcurrentRingBuffer::push` tidak lagi
  spin tanpa batas; queue penuh berarti drop yang dihitung
  (`dropped_count()`). `set_capacity` memvalidasi kapasitas,
  menolak alokasi gagal tanpa merusak storage lama, dan me-reset
  posisi baca/tulis. `RingBuffer` yang rusak diperbaiki (pop
  mengembalikan bool, size berkurang, destructor, kapasitas 0 aman).
- WB-007 `src/engine/track.cpp/.h`: nilai volume/pan/mute terakhir
  dan edit parameter plugin terakhir disimpan sebagai pending
  coalesced atomik, jadi nilai final tetap sampai ke audio thread
  walau pesan queue-nya ter-drop. Makro log diperbaiki
  `_NDEBUG` -> `NDEBUG` dan semua log debug jalur audio dimatikan
  default; log MidiNoteOn/Off tanpa syarat dihapus.
- WB-014 sebagian `src/engine/audio_record.cpp/.h`:
  `AudioRecordQueue::begin_write` tidak lagi memblokir thread audio
  (`size_.wait` dihapus); queue penuh atau write kegedean di-drop
  dan dihitung di `dropped_frames()`. `start()` me-reset posisi,
  size, dan hitungan drop; buffer channel lama dibebaskan sebelum
  alokasi ulang; `stop()` membangunkan semua waiter.
- WB-014 sebagian `src/engine/audio_io_wasapi.cpp`,
  `src/engine/audio_io_pulseaudio.cpp`: malloc queue input WASAPI
  dicek dan gagal sebelum stream start, bukan assert di thread
  realtime; assert format F32 dihapus (deinterleave mengonversi
  format hasil negosiasi); makro thread-name `NDEBUG`; log di
  callback PulseAudio dihapus.
- `src/engine/clip.h`: tambah `#include <utility>` untuk
  `std::exchange` yang selama ini bergantung include transitif.
- Test baru `test/test_threading.cpp` (terdaftar di
  `test/CMakeLists.txt`): queue penuh drop terhitung, set_capacity,
  stress SPSC 200 ribu pesan, RingBuffer, Spinlock try_lock, dan
  record queue drop.

### Verifikasi

- Compile terisolasi ASan+UBSan (`-fno-sanitize-recover=all`):
  test_threading + test_queue + test_vector +
  test_plugin_lifecycle lulus **384 assertions dalam 22 test
  cases** (sebelumnya 316 assertions dalam 16 test cases).
- Stress SPSC, spinlock, dan record queue juga lulus di bawah
  ThreadSanitizer (`setarch -R`, karena TSan menolak mapping
  memori VM ini dengan ASLR aktif).
- `track.cpp` dan `engine.cpp` lulus syntax-check dengan stub
  header spdlog/fmt/SDL buatan sendiri.
- Belum terverifikasi: build penuh CMake/MSVC, WASAPI nyata, dan
  perilaku dropout saat edit berat di Windows Camila.

### Sisa yang tetap open

- WB-005 sebagian: UI masih memegang pointer Track/Clip mentah
  antar-frame (timeline/mixer/command); snapshot/refcount penuh
  belum dibuat.
- WB-007 sebagian: lock masih dipegang selama satu block proses;
  edit lama berarti block silence terhitung, bukan lock-free.
- WB-014 sebagian: alokasi buffer sekali di awal thread WASAPI dan
  alokasi di dalam plugin pihak ketiga di luar kendali host.

---

## 2026-12-30 00:47 WIB — P0 WB-008: siklus hidup plugin

Basis: master `7a8175b`. Tetap C++, master fork saja.

### Diperbaiki

- WB-008 `src/plughost/plugin_lifecycle.h` (baru) +
  `src/engine/engine.cpp`: kandidat plugin disetup penuh sebelum
  commit ke track. Gagal init, query/aktivasi bus, init_processing,
  atau start_processing menutup kandidat saja dan plugin lama tetap
  jalan; sukses menukar di bawah editor_lock lalu menutup plugin
  yang diganti. Handler dipasang sebelum init. Penutupan terpusat
  melepas handler, menutup editor window, stop, shutdown, close.
- WB-008 `src/engine/engine.cpp`: `delete_track` tunggal dan range
  (stub lama) kini benar dengan bounds dan menutup plugin sebelum
  track dihapus; `clear_all` melepas semua track di bawah lock lalu
  menutup plugin di luar lock.
- WB-008 `src/engine/track.cpp/.h`: pesan param-change antrean untuk
  plugin yang sudah diganti/dihapus dibuang; callback edit menolak
  userdata/plugin null dan plugin yang bukan instance aktif/kandidat.
- WB-008 `src/plughost/vst3host.cpp/.h`,
  `src/plughost/plugin_interface.h`: state lifecycle eksplisit,
  shutdown/stop idempoten dan aman dari partial init, handler
  default null, process clamp input+output bus, ProcessData
  zero-init dengan outputParameterChanges, transfer_param cek queue
  null + clamp nilai + offset awal block, getEvent bounds benar,
  resizeView/queryInterface/handler guard null, param cache milik
  wrapper, modul cache verifikasi path dan refcount, controller
  gagal dibuat = gagal open, plugin kSample64-only ditolak bersih.
  `restartComponent` ditunda ke UI thread lewat
  `Engine::update_audio_visualization`: latency/IO/routing restart
  processing dan refresh param; reload component tetap
  kNotImplemented dan dicatat di BUGS.md.
- WB-008 `src/plughost/plugin_manager.cpp`: scan try/catch per
  modul/kelas, terminate hanya sesudah initialize sukses, validasi
  bus count, DB RAII, dan jurnal crash blacklist
  (`plugin_scan_in_progress.txt` -> `plugin_scan_blacklist.txt`)
  agar modul yang menjatuhkan scan tidak crash-loop di rescan
  berikutnya. Scan masih in-process; sandbox belum ada.
- WB-011 `BUGS.md`: baris basi test_project kosong dibersihkan.
- `CMakeLists.txt`, `test/CMakeLists.txt`: daftarkan header dan test
  baru.

### Ditambah

- `test/test_plugin_lifecycle.cpp`: transaksi install gagal
  (plugin lama utuh) dan sukses (lama ditutup sekali sesudah
  commit), range delete track, bounds bus/offset param,
  klasifikasi restart, jurnal scan blacklist sesudah crash simulasi.

### Verifikasi

- Compile terisolasi ASan+UBSan
  `test/catch_amalgamated.cpp + test/test_plugin_lifecycle.cpp +
  test/test_vector.cpp + test/test_queue.cpp` lulus:
  **316 assertions dalam 16 test cases, semua passed**
  (267 assertions lama + 49 baru).
- `test/test_project.cpp` tidak diubah ronde ini dan tidak
  dijalankan ulang; verifikasi sebelumnya 144 assertions tetap
  tercatat di entri WB-002. Build penuh CMake dan VST3 SDK nyata
  tidak tersedia terpasang di mesin ini, jadi engine/VST3 host
  belum compile-verified di sini.
- Windows Camila belum teruji: build MSVC, ganti/hapus track
  berplugin, editor resize, restart latency plugin, dan scan
  dengan plugin rusak masih harus dibuktikan di mesinnya.

### Masih open sesudah ronde ini

WB-005, WB-007, WB-008 (sebagian: sandbox scan + reload component),
WB-009 (sebagian), WB-010, WB-011 (sebagian), WB-012 s/d WB-019.
Detail di `BUGS.md`.

Langkah P0 berikutnya yang disarankan: WB-009 save atomik, terakhir
WB-005/WB-007 threading.

---

## 2026-12-30 00:34 WIB — P0 WB-002/WB-006: validasi project file dan plugin DB

Basis: master `e332aad`. Tetap C++, master fork saja.

### Diperbaiki

- WB-002 `src/core/serdes.h`: MsgpackReader menangkap exception
  unpack (file garbage sebelumnya terminate), menolak input kosong,
  trailing garbage, dan input >256 MiB. `array_get`/`map_find` pada
  tipe salah atau indeks di luar batas mengembalikan nil, bukan
  assert/union read. `as_number` tanda diperbaiki (POSITIVE_INTEGER
  via.u64, NEGATIVE_INTEGER via.i64; -5 sebelumnya jadi ~1,8e19
  sebagai double), nilai di luar rentang di-clamp, non-finite jadi
  default, dan `is_num` kini mencakup FLOAT32.
- WB-002 `src/engine/project_validate.h` (baru) +
  `src/engine/project.cpp`: seluruh pohon project divalidasi sebelum
  engine disentuh — key `wbpr`, versi format 1 (versi asing =
  ErrIncompatibleVersion), tipe/rentang field, batas jumlah
  sample/MIDI/note/track/clip, `asset_id` audio/MIDI di dalam tabel,
  clip type dikenal. Load mengecek null Track/Clip/MIDI asset,
  membangun track lokal lalu menerbitkan utuh, tidak meninggalkan
  nullptr hole, sample/MIDI hilang jadi placeholder dengan indeks
  tetap dan clip kosong, note MIDI invalid diskip kompak (key
  0-132, velocity 0-1, waktu valid, flags dikenal, flag privat
  dibuang). Format lama versi 1 yang valid tetap terbaca.
- WB-002 `src/ui/control_bar.cpp`: membuka file rusak tidak lagi
  `assert(false)`; error dilog dan aplikasi lanjut. Save gagal tidak
  lagi menandai project bersih.
- WB-006 `src/plughost/plugin_info_codec.h` (baru),
  `src/plughost/plugin_manager.cpp/.h`, `src/plughost/vst3host.cpp`,
  `src/core/stream.h`, `src/core/byte_buffer.h`: decode record DB
  v1 jadi bool yang menolak kosong/terpotong/garbage, versi asing,
  format asing, length string >1 MiB, dan trailing byte, tanpa
  mengubah output saat gagal; PluginInfo punya default initializer.
  Semua pemanggil DB menangani gagal buka (tidak null-deref),
  status Get dicek, fetch melewati key bukan 16 byte dan entri
  rusak, update menolak descriptor/format tidak valid, notify
  hanya saat sukses, descriptor VST3 bukan 16 byte ditolak.
  Format record DB tidak berubah, DB lama tetap valid.
- `CMakeLists.txt`: daftarkan dua header baru.

### Ditambah

- `test/test_project.cpp` ditulis ulang (sebelumnya kosong/TODO):
  msgpack garbage/terpotong/trailing, project tanpa wbpr, versi
  asing, asset_id audio/MIDI di luar batas, clip type asing, note
  invalid per baris, codec DB roundtrip dan semua truncasi record.

### Verifikasi

- Baseline sebelum fix (harness terisolasi, ASan+UBSan): byte garbage
  msgpack terminate lewat exception tak tertangkap; `array_get`
  pada integer UB; -5 terbaca 1,8e19 sebagai double.
- Sesudah fix: compile terisolasi ASan+UBSan
  `test/catch_amalgamated.cpp + test/test_project.cpp` lulus:
  **144 assertions dalam 4 test cases, semua passed**. Test lama
  vector/queue tetap lulus: **267 assertions dalam 9 test cases**.
- Build penuh CMake, jalur LevelDB nyata, dan Windows Camila
  (build MSVC, buka project valid/rusak, scan/buka plugin) belum
  terverifikasi; dependensi CPM/VST3 SDK/LevelDB tidak tersedia
  terpasang di mesin ini.

### Masih open sesudah ronde ini

WB-005, WB-007, WB-008, WB-009 (sebagian), WB-010, WB-011
(sebagian), WB-012 s/d WB-019. Detail di `BUGS.md`.

Langkah P0 berikutnya yang disarankan: WB-009 save atomik, lalu
WB-008 siklus hidup plugin, terakhir WB-005/WB-007 threading.

---

## 2026-12-30 00:18 WIB — Ronde pertama P0: log repo, urutan plugin, container

Basis: master `5eb0fa2`. Tetap C++, bukan refactor, bukan Rust.

### Ditambah

- `CHANGELOG.md` dan `BUGS.md` di root repo: log terlihat di repo
  untuk semua perubahan dan bug yang masih tersedia (WB-001 s/d WB-020),
  sesuai aturan log di atas.
- `test/test_queue.cpp`: test regresi LocalQueue (tumbuh melewati local
  storage dengan read offset non-nol, front/back, reserve).
- Test lifetime counting di `test/test_vector.cpp` (emplace tengah,
  emplace saat grow untuk tipe copy-only, erase tengah dan range sampai
  akhir, resize default, copy-assign dari kosong, reserve).
- `test/CMakeLists.txt`: daftarkan `test_queue`.

### Diperbaiki

- WB-001 `src/engine/track.cpp`: urutan `Track::process` dibalik ke
  urutan benar — effect_buffer dibersihkan, sampler render clip ke
  effect_buffer, baru plugin memproses effect_buffer ke output.
  Sebelumnya plugin jalan dari buffer kosong dan clip hilang di track
  berplugin. Gain/meter tetap diterapkan di output.
- WB-003 `src/core/queue.h`: `LocalQueue::reserve` menyimpan offset
  read/write sebelum mengganti pointer data; `back()` mengembalikan
  elemen terakhir, bukan past-the-end; pertumbuhan kapasitas selalu
  minimal +1.
- WB-004 `src/core/vector.h`: lifetime Vector diperbaiki — destroy
  sebelum placement-new pada shift emplace/erase, destructor objek
  lama saat grow/reserve, copy-grow tidak lagi double-construct,
  `resize(size, default)` menetapkan size, copy-assign dari kosong
  mengosongkan tujuan, `erase(begin, end)` menerima end di akhir,
  count erase di-clamp, `expand_capacity` hanya tumbuh.
- WB-020 `src/core/algorithm.h` + `test/test_vector.cpp`: typo makro
  `WB_BUIlTIN_MEMMOVE` menjadi `WB_BUILTIN_MEMMOVE`; test memakai
  `erase_at(...)` sesuai API.

### Verifikasi

- Baseline sebelum fix: compile terisolasi `test/test_vector.cpp`
  gagal — `vec.erase(3)` invalid conversion int ke int*, dan
  `WB_BUILTIN_MEMMOVE` tidak terdefinisi di GCC/Linux.
- Sesudah fix: compile terisolasi dengan ASan+UBSan
  (`-fsanitize=address,undefined -fno-sanitize-recover=all`)
  `test/catch_amalgamated.cpp + test/test_vector.cpp + test/test_queue.cpp`
  lulus: **267 assertions dalam 9 test cases, semua passed**.
- Build penuh CMake belum terverifikasi di Linux ronde ini:
  `libpulse` tidak tersedia di mesin audit dan dependensi CPM belum
  diunduh; `src/engine/track.cpp` terisolasi terhalang header spdlog.
  Perubahan track.cpp adalah pemindahan blok dalam scope yang sama,
  ditinjau lewat diff.
- Windows Camila belum teruji: dengar clip dengan/tanpa VST3, build
  MSVC, dan WASAPI masih harus dibuktikan di mesinnya.

### Masih open sesudah ronde ini

WB-002, WB-005, WB-006, WB-007, WB-008, WB-009, WB-010, WB-011
(sebagian), WB-012, WB-013, WB-014, WB-015, WB-016, WB-017, WB-018,
WB-019. Detail di `BUGS.md`.

Langkah P0 berikutnya yang disarankan: WB-002 validasi project/plugin
DB, lalu WB-009 save atomik, WB-006/008 plugin, WB-005/007 threading.

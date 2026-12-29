# BUGS — Whitebox

Daftar bug yang diketahui di fork `jorgi80-droid/whitebox` (master).
Sumber awal: audit kode 2026-12-29 terhadap head `5eb0fa2`.

Aturan log (keputusan Camila, 2026-12-30):

- Setiap bug punya ID stabil `WB-xxx`, severity, status, dan file terkait.
- Bug yang selesai **ditandai fixed dengan tanggal dan jam WIB**, tidak
  dihapus tanpa jejak.
- Setiap perubahan kode juga dicatat di `CHANGELOG.md` dalam commit yang
  sama, dengan tanggal, jam WIB, file yang disentuh, dan cara verifikasi.
- Status fixed hanya bila verifikasi lulus. Belum terverifikasi di
  Windows Camila ditulis apa adanya.

Terakhir diperbarui: 2026-12-30 02:42 WIB

## Ringkasan status

- Fixed: WB-001, WB-002, WB-003, WB-004, WB-006, WB-009, WB-013,
  WB-020, WB-021.
- Sebagian: WB-005, WB-007, WB-008 (sandbox scan + reload
  component), WB-011, WB-014, WB-015, WB-018 (ASIO Windows ada,
  CoreAudio/routing lebar belum), WB-022 (ASIO + fallback ada,
  play nyata di Windows Camila belum terverifikasi).
- Masih open: WB-005, WB-007, WB-008, WB-010, WB-012, WB-014,
  WB-015, WB-016, WB-017, WB-018, WB-019, WB-022.

Catatan koreksi audit: dugaan `Track::query_clip_by_range` deref
`clips.end()` tidak terbukti (lower_bound custom clamp ke elemen
terakhir), jadi tidak didaftarkan sebagai bug.

---

## P0 — crash, kehilangan data, bunyi hilang

### WB-001 — Audio clip hilang bila track punya plugin
- Severity: kritis. Status: **fixed 2026-12-30 00:18 WIB**.
- File: `src/engine/track.cpp` (`Track::process`).
- Masalah: plugin diproses dari effect_buffer kosong ke output sebelum
  sampler merender clip ke effect_buffer, jadi clip tidak pernah sampai
  output dan efek menerima silence.
- Fix: effect_buffer dibersihkan dulu, sampler render clip ke
  effect_buffer, baru plugin memproses effect_buffer ke output;
  gain/meter tetap di output.
- Verifikasi: diff urutan blok ditinjau; test container lulus (lihat
  CHANGELOG). Build penuh dan dengar clip dengan VST3 di Windows Camila
  **belum terverifikasi**.

### WB-002 — File project rusak bisa crash
- Severity: kritis. Status: **fixed 2026-12-30 00:34 WIB**.
- File: `src/engine/project.cpp`, `src/engine/project_validate.h`,
  `src/core/serdes.h`, `src/ui/control_bar.cpp`.
- Masalah: `asset_id` tanpa cek bounds, alokasi null tak dicek, clip
  nullptr tertinggal, type asing `WB_UNREACHABLE()`, msgpack unpack
  tanpa try/catch, assert tipe hilang di Release.
- Fix: MsgpackReader menangkap exception unpack, menolak input kosong,
  trailing garbage, dan >256 MiB; array_get/map_find tipe salah
  mengembalikan nil; as_number tanda dan clamp benar (termasuk
  FLOAT32 yang dulu terlewat is_num). Validator memeriksa seluruh
  pohon sebelum engine disentuh: key wbpr, versi format 1, tipe dan
  rentang field, batas jumlah, asset_id audio/MIDI dalam tabel,
  clip type dikenal. Load: alokasi Track/Clip/MIDI dicek null, clip
  dan track dibangun lokal lalu diterbitkan utuh, tidak ada nullptr
  hole, sample/MIDI hilang jadi placeholder indeks tetap dan clip
  kosong, note invalid diskip kompak dengan validasi key 0-132,
  velocity 0-1, waktu, dan flags. Pemanggil UI tidak lagi assert
  pada file rusak.
- Verifikasi: `test/test_project.cpp` ASan+UBSan lulus (lihat
  CHANGELOG). Build penuh dan buka project di Windows Camila belum
  terverifikasi.

### WB-003 — LocalQueue::reserve mengacaukan pointer, back() salah
- Severity: tinggi. Status: **fixed 2026-12-30 00:18 WIB**.
- File: `src/core/queue.h`.
- Masalah: offset read/write dihitung ulang sesudah pointer data
  diganti sehingga garbage; `back()` mengembalikan past-the-end;
  pertumbuhan kapasitas 1 tidak pernah membesar.
- Fix: simpan offset sebelum ganti data, `back()` = elemen terakhir,
  pertumbuhan selalu minimal +1.
- Verifikasi: `test/test_queue.cpp` baru, lulus ASan/UBSan.

### WB-004 — wb::Vector melanggar lifetime objek
- Severity: tinggi. Status: **fixed 2026-12-30 00:18 WIB**.
- File: `src/core/vector.h`.
- Masalah: placement-new di atas objek hidup saat emplace/erase,
  destructor objek lama dilewati saat grow/reserve, copy-grow
  double-construct, `resize(size, default)` tidak mengubah size,
  copy-assign dari kosong meninggalkan data basi,
  `erase(begin, end)` tidak bisa sampai akhir, count erase tak divalidasi,
  `expand_capacity` bisa realloc menyusut.
- Fix: destroy sebelum placement-new di semua jalur shift/grow/erase,
  copy-grow hanya menyalin dua potong yang benar, resize menetapkan
  size, copy-assign kosong mengosongkan tujuan, erase range menerima
  end == akhir, count di-clamp, expand_capacity hanya tumbuh.
- Verifikasi: test lifetime counting di `test/test_vector.cpp`,
  lulus ASan/UBSan.

### WB-005 — Race UI vs audio thread
- Severity: tinggi. Status: sebagian fixed 2026-12-30 00:58 WIB.
- File: `src/engine/engine.cpp`, `src/engine/engine.h`,
  `src/engine/project.cpp`.
- Masalah awal: `clear_all`, `set_audio_channel_config`, dan load
  project mengubah tracks/buffer tanpa lock yang sama dengan audio
  thread.
- Fix: disiplin satu `editor_lock` didokumentasikan di `engine.h`.
  `clear_all` melepas track di bawah lock lalu menghapus di luar
  lock (WB-008); New/Open project menghentikan audio sebelum
  clear/load; `set_audio_channel_config`, `solo_track`,
  `arm_track_recording`, `set_track_input`, `move_track`,
  `get_song_length`, dan snapshot `update_audio_visualization`
  kini di bawah lock dengan cek bounds.
- Sisa open: UI masih memegang pointer Track/Clip mentah
  antar-frame (timeline/mixer/command) tanpa snapshot/refcount;
  menghapus track yang sedang dirujuk UI di frame yang sama belum
  dijamin aman oleh arsitektur saat ini.

### WB-006 — Plugin DB kosong/rusak bisa crash/overflow
- Severity: tinggi. Status: **fixed 2026-12-30 00:34 WIB**.
- File: `src/plughost/plugin_manager.cpp`,
  `src/plughost/plugin_info_codec.h`, `src/plughost/plugin_manager.h`,
  `src/plughost/vst3host.cpp`, `src/core/stream.h`,
  `src/core/byte_buffer.h`.
- Masalah: status `db->Get` diabaikan, decode tanpa bounds/versi,
  memcpy UID/descriptor 16 byte tanpa cek ukuran, DB gagal dibuka
  berujung null deref di Release.
- Fix: codec DB v1 diekstrak dan decode jadi bool yang menolak
  buffer kosong/terpotong/garbage, versi asing, format asing,
  length string >1 MiB, dan trailing byte, tanpa mengubah output
  saat gagal. Semua pemanggil open_plugin_db menangani nullptr;
  Get NotFound/error dibedakan dan return nullptr; fetch melewati
  key bukan 16 byte dan entri rusak, info segar per entri, status
  iterator dicek; update menolak descriptor bukan 16 byte dan
  format asing; notify hanya saat operasi sukses; vst3_open_plugin
  menolak descriptor bukan 16 byte; pm_close_plugin guard null.
  io_read string tidak lagi resize dari length sampah.
- Verifikasi: test codec di `test/test_project.cpp` termasuk semua
  truncasi record valid, ASan+UBSan lulus. Jalur LevelDB nyata dan
  Windows Camila belum terverifikasi.

### WB-007 — Spinlock, logging, dan queue hang di jalur audio/UI
- Severity: sedang-tinggi. Status: sebagian fixed 2026-12-30 00:58 WIB.
- File: `src/engine/engine.cpp`, `src/engine/track.cpp`,
  `src/engine/track.h`, `src/core/queue.h`.
- Masalah awal: spinlock dipegang selama seluruh proses audio;
  makro `_NDEBUG` salah sehingga debug log selalu aktif termasuk di
  audio thread; queue pesan track kapasitas 64 push spin tanpa
  batas, UI bisa hang bila audio thread berhenti.
- Fix: `Engine::process` try-lock dan membuang block sebagai
  silence terhitung (`dropped_process_blocks`) bila edit berjalan,
  thread realtime tidak spin; clipping output di luar lock. Makro
  `NDEBUG` benar dan log jalur audio mati default, log note tanpa
  syarat dihapus. `ConcurrentRingBuffer::push` non-blocking, drop
  dihitung; nilai volume/pan/mute dan edit plugin terakhir
  di-coalesce atomik agar tidak hilang saat queue penuh.
  `set_capacity` memvalidasi dan me-reset posisi.
- Sisa open: lock masih dipegang selama satu block proses, jadi
  edit struktural lama menyebabkan block silence; snapshot
  lock-free/refcount penuh belum dibuat.
- Verifikasi: `test/test_threading.cpp`, ASan+UBSan dan TSan
  lulus; dropout nyata di Windows belum terverifikasi.

### WB-008 — Siklus hidup plugin bocor dan kegagalan ditelan
- Severity: sedang-tinggi. Status: sebagian fixed 2026-12-30 00:47 WIB;
  sisa sandbox scan dan reload component masih open (lihat bawah).
- File: `src/engine/engine.cpp`, `src/engine/track.cpp`,
  `src/plughost/plugin_lifecycle.h`, `src/plughost/plugin_interface.h`,
  `src/plughost/vst3host.cpp`, `src/plughost/plugin_manager.cpp`.
- Masalah awal: plugin lama ditimpa tanpa ditutup, hapus track tidak
  menutup plugin, gagal init/activate hanya di-log lalu plugin tetap
  dipasang, VST3 output bus tanpa bounds, `transfer_param` tanpa cek
  null, `restartComponent` kNotImplemented, scan plugin in-process
  tanpa sandbox/blacklist.
- Fix 2026-12-30 00:47 WIB: kandidat plugin disetup penuh sebelum commit ke track;
  gagal init/bus/init_processing/start_processing menutup kandidat
  saja dan plugin lama tetap jalan, sukses menutup plugin yang
  diganti sesudah swap di bawah editor_lock. Penutupan terpusat:
  handler dilepas dulu, editor window ditutup, stop, shutdown, close.
  `delete_track` (tunggal dan range, dengan bounds) dan `clear_all`
  menutup plugin sebelum track dihapus; pesan param-change antrean
  untuk plugin yang sudah diganti/dihapus dibuang, handler userdata
  tidak lagi menunjuk track mati. VST3: state lifecycle eksplisit,
  shutdown/stop idempoten dan aman dari partial init, refcount
  single-component tetap terminate sekali + release per interface,
  process clamp kedua arah bus + ProcessData zero-init +
  outputParameterChanges, transfer_param cek queue null dan clamp
  nilai, getEvent bounds, handler/resizeView/queryInterface guard
  null, param cache milik wrapper sendiri, modul cache verifikasi
  path + refcount guard, controller gagal dibuat = gagal open.
  `restartComponent` ditunda ke UI thread: latency/IO/routing
  restart processing, param refresh cache; reload component
  dikembalikan kNotImplemented dan dilog, belum diimplementasikan.
  Scan: try/catch per modul/kelas, terminate hanya sesudah
  initialize sukses, bus count divalidasi, dan jurnal crash
  (`plugin_scan_in_progress.txt` -> `plugin_scan_blacklist.txt`)
  mem-blacklist modul yang menjatuhkan scan sebelumnya agar tidak
  crash-loop tiap rescan; hapus file blacklist untuk mencoba lagi.
- Sisa open: scan masih in-process, jadi crash pertama dari modul
  rusak tetap menjatuhkan host (sandbox proses terpisah belum ada);
  reload component belum diimplementasikan; entri DB basi tidak
  di-prune otomatis. Karena itu WB-008 belum fixed penuh.
- Verifikasi: `test/test_plugin_lifecycle.cpp` baru (transaksi
  install gagal/sukses, range delete, bounds bus/offset, klasifikasi
  restart, jurnal blacklist) + test vector/queue lama, ASan+UBSan
  lulus (lihat CHANGELOG). VST3 nyata dan Windows Camila belum
  terverifikasi.

### WB-009 — Project save tidak atomik dan kehilangan data
- Severity: tinggi. Status: **fixed 2026-12-30 01:07 WIB**.
- File: `src/engine/project.cpp`, `src/engine/project_atomic.h`.
- Masalah awal: file di-truncate sebelum serialisasi dan error
  tulis diabaikan; speed clip, solo/active, main volume,
  plugin/input track tidak tersimpan benar; asset tak terdaftar
  diam-diam jadi indeks 0; note MIDI invalid saat load
  menggeser/menghilangkan note valid (bagian note fixed
  2026-12-30 00:34 WIB bersama WB-002).
- Fix: serialisasi ke memori, tulis file sementara di direktori
  sama, flush+fsync, rename atomik; gagal di tahap mana pun file
  lama utuh dan file sementara dibersihkan. Speed, main_vol nyata,
  input track, dan referensi plugin (format/UID/nama/nilai
  parameter) tersimpan dan termuat; plugin dibuka ulang saat load,
  yang gagal dibuka referensinya tetap disimpan untuk save
  berikutnya. Asset tak terdaftar = error eksplisit. Format tetap
  v1 dengan field opsional, file lama tetap terbaca.
- Sisa terkait, bukan WB-009: state blob opaque plugin belum ada
  API-nya di PluginInterface, yang dipersist nilai parameter
  ternormalisasi. Build MSVC dan save/load berplugin di Windows
  belum terverifikasi.

### WB-010 — Bounds API engine dan kandidat crash runtime
- Severity: sedang. Status: open (sebagian kandidat, perlu runtime).
- File: `src/engine/engine.cpp`, `src/engine/track.cpp`,
  `src/core/queue.h`.
- Masalah: indeks track/clip hanya assert atau tanpa cek; record thread
  bisa menimpa thread joinable; `recorded_samples` deref tanpa cek
  null; BPM/sample-rate 0 division by zero; RingBuffer lama rusak
  (pop mengembalikan tipe salah, size naik saat pop, tanpa destructor).

### WB-011 — Test tipis dan CI tanpa sanitizer
- Severity: sedang. Status: sebagian fixed 2026-12-30 00:18 WIB,
  test_project diisi 2026-12-30 00:34 WIB, test lifecycle plugin
  ditambah 2026-12-30 00:47 WIB.
- File: `test/`, `.github/workflows/cmake-multi-platform.yml`.
- Sudah: test_vector compile lagi (WB-020), test lifetime Vector,
  test LocalQueue, test project/DB validation, dan test logika
  lifecycle plugin (transaksi install, jurnal scan) ditambah.
- Masih: tidak ada test engine end-to-end, project round-trip penuh,
  plugin host dengan VST3 nyata, audio callback, threading;
  CI tanpa ASan/UBSan dan macOS.

### WB-020 — test_vector tidak compile, typo makro memmove
- Severity: tinggi (memblokir test). Status: **fixed 2026-12-30 00:18 WIB**.
- File: `test/test_vector.cpp`, `src/core/algorithm.h`.
- Masalah: test memanggil `vec.erase(3)` padahal API `erase(T*)`;
  makro non-MSVC tertulis `WB_BUIlTIN_MEMMOVE` sehingga
  `WB_BUILTIN_MEMMOVE` tidak terdefinisi di Linux/GCC.
- Fix: test memakai `erase_at(...)`, typo makro diperbaiki.
- Verifikasi: baseline gagal compile dengan error tersebut; sesudah
  fix test container compile dan lulus ASan/UBSan.

## P1 — Driver audio

### WB-012 — PulseAudio Linux output-only dan belum selesai
- Severity: tinggi (Linux). Status: open.
- File: `src/engine/audio_io_pulseaudio.cpp`.
- Masalah: tidak ada stream record sehingga recording tidak berfungsi;
  `start()` selalu return false dan pemanggil mengabaikannya;
  sample rate 48000 salah dipetakan ke 44100; default device diasumsikan
  index-1 dan rescan menduplikat daftar; write callback mengabaikan
  nbytes (risiko overrun); prioritas thread dan disconnect diabaikan.

### WB-013 — WASAPI Windows: channel tertukar, close bisa hang
- Severity: tinggi (Windows). Status: **fixed 2026-12-30 01:16 WIB**.
- File: `src/engine/audio_io_wasapi.cpp`, `src/engine/audio_io_logic.h`,
  `src/config.cpp`, `src/ui/settings.cpp`.
- Masalah awal: max input/output channel tertukar; exclusive
  channel_count tidak diset dan exclusive dimatikan di UI; close
  menunggu event INFINITE tanpa sinyal bangun sehingga join bisa
  hang; deteksi format shared hanya dari GUID SubFormat; banyak
  HRESULT diabaikan termasuk default device yang bisa null-deref;
  input beda sample rate tidak ditangani.
- Fix: probing/mask/max channel input dan output dipisah benar;
  exclusive membuka stream stereo dengan channel_count diset, UI
  diaktifkan, pilihan tersimpan, gagal exclusive jatuh ke shared
  dengan log. Close membangunkan thread lewat stop event dan wait
  timeout. Tanpa input/output tidak null-deref, stream satu arah
  ditangani. HRESULT enumerasi/default/activate/mix format/periode/
  initialize/event/service/start/stop/buffer dicek dan gagal
  bersih. Format shared dari container + valid bits. Rate shared
  input/output berbeda ditolak eksplisit sebelum start (belum ada
  resampler), config lalu mencoba output-only. Device
  ditambah/dicabut/default berubah me-rescan dan me-restart bila
  device aktif hilang.
- Sisa terkait, bukan WB-013: belum ada resampler antar-device,
  exclusive hanya stereo, dan build MSVC/WASAPI nyata di Windows
  Camila belum terverifikasi.

### WB-014 — Realtime-unsafe di thread audio
- Severity: sedang. Status: sebagian fixed 2026-12-30 00:58 WIB, dilanjutkan
  2026-12-30 01:16 WIB.
- File: `src/engine/engine.cpp`, `src/engine/audio_record.cpp`,
  `src/engine/audio_record.h`, `src/engine/audio_io_wasapi.cpp`,
  `src/engine/audio_io_pulseaudio.cpp`.
- Masalah awal: record queue bisa memblokir thread audio, malloc
  dan assert format di thread WASAPI, format non-F32 tetap diproses
  salah di Release.
- Fix: `AudioRecordQueue::begin_write` non-blocking, overflow
  di-drop dan dihitung (`dropped_frames()`), state di-reset saat
  start. Malloc queue WASAPI dicek sebelum stream start, assert
  F32 dihapus, log callback PulseAudio dihapus.
- Fix lanjutan 2026-12-30 01:16 WIB: buffer audio dan queue capture
  dialokasikan di `start()` sebelum thread dibuat, input non-F32
  dikonversi benar, format tak dikenal jadi silence, tidak ada
  alokasi/logging/assert format di thread audio sesudah start.
- Sisa open: alokasi/logging di dalam plugin VST3 pihak ketiga di
  luar kendali host; perilaku di Windows nyata belum
  terverifikasi.

### WB-015 — Settings audio tidak round-trip dengan benar
- Severity: sedang. Status: sebagian fixed 2026-12-30 01:16 WIB.
- File: `src/config.cpp`, `src/ui/settings.cpp`,
  `src/engine/audio_io_logic.h`.
- Masalah awal: `input_device_id` tersimpan dari ID output; ID
  device hasil `std::hash` tidak dijamin stabil antar-build;
  exclusive dan format tidak disimpan; pause/stop audio engine
  kosong; engine hardcode 2 in / 2 out tanpa routing channel;
  tidak ada latency compensation.
- Fix: input ID tersimpan dari device input; ID FNV-1a stabil
  antar-build (pilihan lama sekali jatuh ke default); exclusive
  mode dan format input/output tersimpan/termuat; nilai settings
  salah tipe jatuh ke fallback; buffer size align ke atas dengan
  guard alignment 0 dan daftar UI selalu aligned; pause/stop
  menghentikan stream dan device.
- Sisa open: routing channel tetap stereo 2 in / 2 out, belum ada
  latency compensation/round-trip measurement.

## Stub / fitur belum ada

### WB-016 — Export audio masih stub
- Severity: sedang. Status: open.
- File: `src/ui/export_audio_dlg.cpp`.
- Masalah: dialog menawarkan WAV/AIFF/MP3/Ogg/FLAC tetapi Start hanya
  mengubah flag, progress selalu 0, tidak ada renderer.

### WB-017 — MIDI device/controller belum ada
- Severity: sedang. Status: open.
- File: `src/ui/settings.cpp`.
- Masalah: tab Settings MIDI hanya tombol TODO; tidak ada MIDI device
  I/O di semua platform.

### WB-018 — ASIO dan CoreAudio belum diimplementasikan
- Severity: sedang. Status: sebagian fixed 2026-12-30 02:42 WIB (ASIO Windows).
- File: `src/engine/audio_io_asio.cpp`, `src/engine/asio_logic.h`,
  `src/engine/audio_io.h`, `src/engine/audio_io.cpp`,
  `src/config.cpp`, `src/ui/settings.cpp`.
- Masalah awal: enum bertanda Unimplemented, tipe lain kena assert;
  macOS tidak punya backend dan default type tak terinisialisasi.
  ALSA/JACK/PipeWire juga tidak ada di master.
- Fix: backend ASIO Windows nyata tanpa Steinberg SDK (deklarasi
  ABI host ditulis sendiri): enumerasi registry
  `HKLM\SOFTWARE\ASIO` termasuk ASIO4ALL/FlexASIO, init COM,
  channels/buffer size/sample rate, createBuffers stereo in/out,
  callback bufferSwitch/timeInfo, reset/sample-rate-change
  ditangani, outputReady, control panel, latency dilaporkan,
  format Int16/24/32 Float32/64 LSB/MSB. ASIO primer di Windows,
  WASAPI exclusive/shared fallback otomatis bila ASIO tidak ada
  atau gagal. Backend tak terimplementasi kini gagal bersih,
  bukan assert.
- Sisa: CoreAudio macOS, ALSA/JACK/PipeWire Linux, routing
  multi-channel di luar stereo 2 in/2 out, driver ASIO 32-bit
  tidak bisa dimuat aplikasi 64-bit, ASIO nyata di Windows
  Camila belum terverifikasi.
- Verifikasi: test asio_logic ASan+UBSan dan cross-build Windows
  Release lulus (angka di CHANGELOG 2026-12-30 02:42 WIB).

### WB-019 — CLAP, automation, dan stub UI lain
- Severity: rendah-sedang. Status: open.
- File: `src/plughost/`, `src/ui/env_editor.cpp`, `src/ui/settings.cpp`,
  `src/ui/mixer.cpp`.
- Masalah: tidak ada CLAP host; automation/envelope belum terbukti
  end-to-end; General settings hanya tombol Test; menu Open/Save mixer
  state tanpa handler terbukti.

### WB-021 — Build Windows hanya jalan di MSVC (header/library case, SEH, D3DKMT)
- Severity: sedang. Status: fixed 2026-12-30 01:50 WIB.
- File: `CMakeLists.txt`, `src/core/fs.cpp`, `src/core/fs_win32.cpp`,
  `src/core/memory.cpp`, `src/core/mem_info.cpp`, `src/core/timing.cpp`,
  `src/core/thread.cpp`, `src/engine/audio_io_wasapi.cpp`,
  `src/engine/project_atomic.h`, `src/gfx/vsync_provider.cpp`,
  `src/window_manager.cpp`.
- Masalah: cross-build MinGW gagal 10 error header kapital
  (`Windows.h`, `Audioclient.h`, `ShlObj_core.h`, `shobjidl_core.h`),
  SEH `__try/__except` tanpa guard MSVC, `d3dkmthk.h` tidak ada di
  MinGW, link `-lAvrt/-lDwmapi` case salah, GUID KSDATAFORMAT
  tanpa `ksuser`.
- Fix: header/library lowercase, `shlobj.h`/`shobjidl.h`, SEH hanya
  `_MSC_VER`, D3DKMT via `__has_include` dengan fallback `DwmFlush`,
  link `ksuser`, runtime MinGW static.
- Verifikasi: cross-build Windows x86-64 Release exit 0,
  `whitebox.exe` PE32+ x86-64, imports DLL sistem +
  `libwinpthread-1.dll`. Menjalankan di Windows Camila belum teruji.

### WB-022 — Play lagu patah-patah di WASAPI (laporan Camila)
- Severity: tinggi (Windows). Status: sebagian fixed 2026-12-30 02:42 WIB.
- File: `src/engine/audio_io_asio.cpp`, `src/config.cpp`,
  `src/ui/settings.cpp`, `src/engine/track.cpp`.
- Masalah: paket `Whitebox-0.1.0-b5372a1` dicoba Camila play lagu
  di Windows-nya, suara masih patah-patah di jalur WASAPI.
- Fix: ASIO jadi driver primer DAW (preferred buffer driver,
  callback tanpa alokasi/lock/logging/polling, latency
  dilaporkan), WASAPI tetap fallback otomatis; settings lama
  sekali dimigrasi ke ASIO bila driver ada; makro log parameter
  track di Debug diperbaiki agar tidak logging dari audio thread.
- Sisa: bukti play tidak patah harus dari Windows Camila dengan
  driver ASIO-nya; bila masih patah, data yang dibutuhkan:
  nama driver, buffer size, sample rate, dan apakah patah juga
  di buffer 512. Dropped block karena editor_lock (WB-005/007)
  dan CPU plugin tetap kandidat terpisah.
- Verifikasi: test terisolasi dan cross-build di CHANGELOG
  2026-12-30 02:42 WIB; runtime Windows belum teruji di sini.

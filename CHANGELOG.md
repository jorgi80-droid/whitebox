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

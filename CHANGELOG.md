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

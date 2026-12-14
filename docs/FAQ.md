# ❓ Frequently Asked Questions / Pertanyaan yang Sering Diajukan

## ⚖️ Legal & Download / Legalitas & Unduhan

**Do I need to own the original game?**
**EN:** Yes, 100%. You must legally own *Sengoku Basara 2: Heroes* for PlayStation 2 (`SLPM-66848`, Japan) and supply your own extracted game files.
**ID:** Ya, wajib. Kamu harus memiliki salinan legal *Sengoku Basara 2: Heroes* versi PlayStation 2 (`SLPM-66848`, region Jepang) dan menyiapkan file gamenya sendiri.

**Where can I download the ISO or game files?**
**EN:** Nowhere here. We do **NOT** host, share, or link to ISO downloads or copyrighted game assets. You must rip your own physical disc or use your own legal backup.
**ID:** Kami **TIDAK** menyediakan maupun menautkan situs download ISO atau file game berhak cipta. Kamu wajib mengambil file dari disc atau backup legal milikmu sendiri.

**Is this project legal?**
**EN:** Yes. Only original fan-made wrapper tools, launcher code, documentation, and empty mod templates are distributed. Zero Capcom copyrighted files are included in the repository or releases.
**ID:** Ya. Hanya launcher, wrapper buatan penggemar, dokumentasi, dan templat kosong yang didistribusikan. Tidak ada file berhak cipta milik Capcom di repositori maupun ZIP rilis.

**Will this work with pirated copies?**
**EN:** Pirated copies are completely unsupported. Any support request or GitHub Issue involving pirated files will be closed immediately without assistance.
**ID:** Salinan bajakan tidak didukung sama sekali. Permintaan bantuan atau Issue yang menggunakan file bajakan akan langsung ditolak dan ditutup.

---

## 💻 Compatibility / Kompatibilitas

**Which version of the game is required?**
**EN:** PlayStation 2 **Sengoku Basara 2: Heroes** (`SLPM-66848`, Japan region). The earlier base release *Sengoku Basara 2* (`SLPM-66447`) and the Wii/PS3 *HD Collection* versions are not compatible.
**ID:** Versi PlayStation 2 **Sengoku Basara 2: Heroes** (`SLPM-66848`, region Jepang). Versi awal *Sengoku Basara 2* (`SLPM-66447`) maupun versi Wii/PS3 tidak kompatibel.

**Does this work on Linux, macOS, or Android?**
**EN:** Not yet. Version 1.1 officially supports Windows 10 and Windows 11 (64-bit) only.
**ID:** Belum. Versi 1.1 saat ini hanya mendukung sistem operasi Windows 10 dan Windows 11 (64-bit).

**Is the game translated into English and Indonesian?**
**EN:** Yes! Version 1.1.0 includes a full non-destructive localization covering menus, Basara Shop, equipment, skills, Conquest mode, and Story/Free/Conquest battle dialogues, plus live battle subtitles. You can also download the optional `Basara2_UI_Texture_Packs.zip` from Releases for localized 2D menu graphics.
**ID:** Ya! Versi 1.1.0 menyertakan terjemahan penuh bahasa Inggris dan Indonesia (menu, Basara Shop, senjata/item/skill, Conquest, dialog pertempuran, dan subtitle suara). Kamu juga dapat mengunduh `Basara2_UI_Texture_Packs.zip` untuk grafis menu 2D terlokalisasi.

**Does this work with RecompLauncher?**
**EN:** Yes! `v1.1.0` includes `recomplauncher.json` for one-click Easy Setup, ISO detection, graphics/language presets, save tracking, and quick mod/shader-cache actions inside RecompLauncher.
**ID:** Ya! `v1.1.0` menyertakan `recomplauncher.json` untuk instalasi otomatis satu klik, pengaturan grafis & bahasa, manajemen save, serta akses cepat folder mod lewat RecompLauncher.

**Can I use my existing PS2 memory card saves?**
**EN:** Yes! Open `Basara2_Launcher.exe`, go to the **Save Data** tab, and use the `.ps2` memory card importer to copy your `SLPM-66848` saves into the port's `mc0/` folder.
**ID:** Bisa! Buka `Basara2_Launcher.exe` → tab **Save Data** → gunakan fitur impor `.ps2` untuk menyalin data save `SLPM-66848` ke folder `mc0/`.

**What GPU do I need?**
**EN:** Any GPU supporting OpenGL 4.3+ works, with a GTX 1050 / RX 560 or newer recommended for 1080p–4K upscaling at 60 FPS. Enabling `6x–8x` SSAA plus high SSAO and HDR Bloom works best on mid-to-high GPUs (e.g., RTX 3060 or better). *(Optional external Vulkan add-on support is planned for a future release; see [VULKAN-OPTIONAL.md](VULKAN-OPTIONAL.md).)*
**ID:** GPU dengan dukungan OpenGL 4.3+, disarankan GTX 1050 / RX 560 ke atas untuk 60 FPS mulus. Untuk `6x–8x` SSAA dengan SSAO dan HDR Bloom penuh, disarankan GPU kelas menengah ke atas seperti RTX 3060+. *(Dukungan add-on Vulkan opsional direncanakan di rilis mendatang.)*

---

## 🎮 Gameplay / Permainan

**How do I change controls?**
**EN:** You can remap keyboard, mouse (`WASD + Mouse`), and gamepad buttons anytime in the Launcher's **Controls** tab, in the live `F1` menu, or by editing `controls.ini`. See [Controls & Remapping](CONTROLS.md).
**ID:** Kamu bisa mengubah tombol keyboard, mouse, maupun gamepad langsung lewat tab **Controls** di Launcher, menu `F1` saat bermain, atau mengedit `controls.ini`. Lihat [CONTROLS.md](CONTROLS.md).

**How do I install mods?**
**EN:** Place the unpacked mod folder (containing `mod.toml`) inside `mods/`, then turn it on in the Launcher's **Mods** tab and restart or click **Reload Mods** in `F1`. See [Mod Installation Guide](MODS.md).
**ID:** Letakkan folder mod yang berisi `mod.toml` ke dalam folder `mods/`, lalu aktifkan lewat tab **Mods** di Launcher. Panduan lengkap ada di [MODS.md](MODS.md).

**Can I play 2-player local co-op or VS?**
**EN:** Yes! Local 2-player works with two gamepads, or with Keyboard/Mouse as Player 1 and Gamepad #1 as Player 2 (`P2 Uses First Gamepad` option in Controls).
**ID:** Bisa! Mode 2-player lokal (Co-op maupun VS) mendukung dua gamepad sekaligus, atau Player 1 pakai Keyboard/Mouse sementara Player 2 memakai Gamepad #1.

**Where are save files stored?**
**EN:** All game saves live inside the `mc0/` folder inside your port directory. You can back them up directly from the **Save Data** tab in the Launcher.
**ID:** Seluruh file save disimpan di dalam folder `mc0/` di direktori port kamu, dan bisa di-backup langsung dari tab **Save Data** di Launcher.

---

## 🔧 Troubleshooting / Pemecahan Masalah

**The game crashes or shows a black screen on startup**
**EN:** Make sure your graphics driver is up to date and your extracted `SLPM_668.48` + `.AFS` files are complete. Try launching with the default **OpenGL** backend and `2x` upscale first.
**ID:** Pastikan driver GPU sudah versi terbaru dan seluruh file `SLPM_668.48` serta `.AFS` terekstrak sempurna. Coba jalankan dengan backend default **OpenGL** dan resolusi `2x` terlebih dahulu.

**My controller is not detected**
**EN:** Check that your controller uses XInput or is plugged in before launching the game, try reconnecting it, and verify buttons inside the Launcher's **Controls** tab.
**ID:** Pastikan controller terhubung dengan baik (atau gunakan mode XInput), coba cabut-pasang ulang, lalu uji inputnya di tab **Controls** pada Launcher.

**Audio crackles or cuts out briefly**
**EN:** Moving your extracted game folder onto an **SSD** resolves slow-drive streaming stalls; closing heavy background downloads or disabling extra post-FX if FPS drops below 60 also helps keep audio locked. See [Known Issues](KNOWN_ISSUES.md).
**ID:** Memindahkan folder file game ke **SSD** sangat membantu mencegah jeda baca pada audio; pastikan juga FPS tetap di kisaran 60 FPS. Lihat [KNOWN_ISSUES.md](KNOWN_ISSUES.md).

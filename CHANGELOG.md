# 📜 Changelog / Catatan Rilis

All notable changes to **Basara2-NativePort** are documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

*(Seluruh perubahan penting pada **Basara2-NativePort** dicatat pada dokumen ini.)*

---

## [1.4.0] - 2026-12-23

### ✨ Added & Improved / Fitur Baru & Peningkatan

- **Full Open-Source Release (GPL-3.0):** Published the complete `PS2Recomp` engine/runtime modifications, Windows GUI launcher (`launcher/windows/`), Linux GUI launcher (`launcher/linux/`), `config/recomp.toml`, and GitHub Actions Linux CI workflow directly in the repository.
  *(Rilis Open-Source penuh di bawah lisensi **GPL-3.0**: seluruh kode sumber runtime/recompiler, launcher GUI Windows & Linux, `recomp.toml`, dan workflow CI Linux kini tersedia langsung di repositori.)*
- **Native Linux x64 & Steam Deck Support (`Basara2_Heroes_Linux_x64_Portable.tar.gz`):**
  - New native Linux GUI launcher (`Basara2_Launcher`, Dear ImGui + Raylib) with EN/ID UI, `SLPM_668.48` / `.iso` picker, OpenGL GPU Auto-Detect, 1-click presets, `controls.ini` editor, save backups (`backups/*.tar.gz`), `Basara2_Heroes.desktop`, and `Play_Basara2_Linux.sh`.
  - Linux runtime parity: Raylib `AudioStream` audio backend, Unix-socket Discord Rich Presence, and Raylib `Music` stream Custom Soundtrack player.
  *(Dukungan native Linux x64 & Steam Deck lengkap dengan launcher GUI `Basara2_Launcher`, `Play_Basara2_Linux.sh`, shortcut `.desktop`, audio Raylib, Discord RPC Unix socket, dan Custom Soundtrack.)*

### 🔧 Fixed / Perbaikan

- **OpenGL `shuffleVbo` Ring Buffer (`gs_hw_backend.cpp`):** Replaced per-draw `glBufferData(..., GL_STREAM_DRAW)` in `flushShuffle()` with a persistent-mapped ring buffer (`glBufferStorage` + `glFenceSync`), eliminating the Stage 59 driver hang on Mesa `GALLIUM_DRIVER=d3d12` while keeping Windows OpenGL rendering identical.
  *(Mengganti `glBufferData` per-draw pada `flushShuffle()` menjadi ring buffer persisten sehingga mengatasi hang Stage 59 pada driver Mesa D3D12 dan menjaga stabilitas OpenGL Windows.)*

---

## [1.3.0] - 2026-12-21

### ✨ Added & Improved / Fitur Baru & Peningkatan

- **Simpler `F1` Menu (`Player Mode` by default):** Only 3 clean tabs (`Settings`, `Controls`, `Features & Mods`), one-click **`Light (iGPU / 1x)`**, **`Balanced (2x)`**, and **`HD Remaster (3x)`** presets, and clearer descriptions. Debug tabs stay hidden behind **`Developer Mode`**.
  *(Menu `F1` kini hanya menampilkan 3 tab utama, tombol preset satu klik, serta keterangan yang mudah dipahami. Tab teknis disembunyikan di balik `Mode Developer`.)*
- **GPU-Aware Auto-Detect in Launcher:** `Basara2_Launcher.exe` now detects GPU adapter/VRAM automatically and selects **`Light (1x, smooth 60 FPS)`** on integrated laptop GPUs.
  *(Launcher kini mendeteksi tipe GPU/VRAM otomatis dan memilih preset **`Ringan (1x)`** untuk laptop iGPU.)*
- **Optional `Features & Mods`:** Photo Mode, One-Hit & No-Healing challenges, Speedrun Timer, 8 local achievements, Sengoku Codex (EN/ID), Randomizer Run Generator, Shader Preset Loader, Balance Mod Loader, Custom Soundtrack player, and optional stylized visual toggles (all default `OFF`).
  *(Fitur opsional baru di tab `Fitur & Mod`; semua default `OFF`.)*

### 🔧 Fixed / Perbaikan

- **Graphical Glitches at `1x` Scale & Auxiliary Targets:** Automatically skips `SSAO` and depth-normal effects on `1x` scale and small offscreen auxiliary buffers.
  *(Melewati otomatis `SSAO` dan efek turunan depth-normal pada skala `1x` maupun buffer bantu kecil.)*
- **100% EN/ID Battle Parity & `F1` Polish:** Completed the remaining 8 Indonesian battle lines and fixed the clipped `Internal GS Scale` hint in `F1`.
  *(Melengkapi 8 baris dialog battle Indonesia yang tersisa dan merapikan hint `Internal GS Scale` di `F1`.)*

---

## [1.2.2] - 2026-12-20

### 🔧 Fixed & Improved / Perbaikan & Peningkatan

- **Audio Stability During Heavy Crowd Battles:** Widened dynamic audio buffer recovery during temporary frame-rate dips so sound stays smoother and resists crackling/stuttering when many enemies fill the screen on lower-powered GPUs. *(For integrated graphics, lowering internal scale to `1x`–`2x` and disabling `SSAO` / `HDR Bloom` is also recommended.)*
  *(Meningkatkan pemulihan buffer audio dinamis saat FPS turun sementara di kerumunan musuh agar suara lebih mulus dan tidak mudah crackle/patah-patah pada GPU hemat daya. Untuk grafis terintegrasi, disarankan juga menurunkan internal scale ke `1x`–`2x` dan mematikan `SSAO` / `HDR Bloom`.)*
- **Oichi English Naming Consistency:** Fixed 197 English dialogue and subtitle lines where Oichi's name appeared as `"Ichi"`, keeping `"Oichi"` consistent throughout the campaign and menus (while preserving `"Niten Ichi"`).
  *(Memperbaiki 197 baris dialog dan subtitle bahasa Inggris agar nama Oichi konsisten tertulis `"Oichi"`, bukan `"Ichi"`, dengan tetap menjaga istilah `"Niten Ichi"`.)*
- **Oichi & Nagamasa Cutscene Subtitle Re-Timing:** Re-synced English and Indonesian subtitles directly against the original voice audio for all 9 Oichi and Azai Nagamasa story cutscenes (opening anime scenes, chapter narration scrolls, Nagamasa's ending, and Oichi's full ending theme & credits), fixing offsets that were previously 2–18 seconds off.
  *(Menyinkronkan ulang subtitle bahasa Inggris dan Indonesia langsung mengikuti audio suara asli pada seluruh 9 cutscene cerita Oichi dan Azai Nagamasa—mulai dari adegan anime pembuka, narasi antar-bab, ending Nagamasa, hingga ending penuh Oichi beserta kredit—yang sebelumnya meleset 2–18 detik.)*

---

## [1.2.1] - 2026-12-17

### 🔧 Fixed & Improved / Perbaikan & Peningkatan

- **HD & Vector Texture Pack Performance:** Expanded the replacement texture cache budget (128 MB → 512 MB), added per-frame upload pacing, and enabled dual-thread background image decoding to eliminate menu/stage hitches when using texture packs.
  *(Meningkatkan cache tekstur replacement menjadi 512 MB, membatasi laju upload per frame, serta memakai dua thread decoder asinkron agar paket tekstur HD/UI berjalan ringan tanpa patah-patah.)*
- **Smooth Analog Stick Movement & Camera:** Switched XInput thumbsticks to direct low-latency polling with a radial deadzone, continuous rescaling, and smooth diagonal reach compensation so analog controls feel fluid like the D-pad.
  *(Memperbaiki respon stik analog dengan polling XInput langsung serta radial deadzone, rescaling kontinu, dan kompensasi jangkauan diagonal agar gerakan analog sehalus D-pad.)*
- **Borderless Fullscreen Default:** Enabled **Borderless Fullscreen** by default in 
ecomplauncher.json and runtime fallback settings (toggle anytime via F11 or Alt+Enter).
  *(Menyetel **Borderless Fullscreen** sebagai bawaan di 
ecomplauncher.json maupun pengaturan default runtime; tekan F11 atau Alt+Enter untuk beralih mode jendela.)*
- **Keyboard `Esc` Key Fix:** Disabled the default `Esc`-to-exit shortcut so pressing `Esc` works cleanly as **Circle / Back** and menu cancel without closing the game.
  *(Mematikan pintasan keluar instan pada tombol `Esc` agar `Esc` berfungsi normal sebagai **Circle / Back** di menu tanpa menutup game secara mendadak.)*

---
## [1.2.0] - 2026-12-17

### ✨ Added / Fitur Baru

- **Direct `.ISO` Disc Play:** Launch and play directly from your PS2 `.iso` file via `Basara2_Launcher.exe` or `Play_Basara2.bat` without mandatory 4.6 GB folder extraction first.
  *(Mendukung main langsung dari file `.iso` PS2 lewat `Basara2_Launcher.exe` maupun `Play_Basara2.bat` tanpa wajib ekstrak folder 4,6 GB terlebih dahulu.)*
- **Remastered Atmospheric Visuals:** Added toggleable per-stage `Depth Fog`, character `Rim Light`, `Contact & Water Sheen`, and `VFX Bloom Boost` options across the Launcher, RecompLauncher, and the live `F1` menu.
  *(Menambahkan efek visual remaster yang bisa diatur on/off di Launcher, RecompLauncher, dan menu `F1`: `Depth Fog` adaptif per-stage, `Rim Light` karakter, kilap & bayangan kontak permukaan, serta penguatan pendar efek `VFX Bloom Boost`.)*
- **Fast-Forward Turbo (`2x–4x` / Hold `Tab`):** Speed up menus, score screens, and repeated transitions with a configurable `2x–4x` toggle or by holding `Tab` in-game.
  *(Mode percepatan **Fast-Forward** `2x–4x` atau tahan tombol `Tab` in-game untuk melewati layar skor dan transisi berulang dengan cepat.)*
- **Camera FOV Slider (`85%–135%`) & One-Click Presets:** Customize battle camera field of view and switch instantly between `PS2 Classic`, `HD Remastered`, and `Max Performance` presets in `F1`.
  *(Pengaturan sudut pandang kamera (**Camera FOV** `85%–135%`) dan pilihan preset sekali klik `PS2 Classic`, `HD Remastered`, serta `Max Performance` di menu `F1`.)*
- **Blurred `4:3` Cutscene Sidebars & Rumble Strength (`10%–100%`):** Ambient-blurred sidebars keep `4:3` video cutscenes proportional on `16:9` / `21:9` displays, paired with adjustable controller vibration intensity.
  *(Bingkai samping blur ambien untuk menjaga cutscene video `4:3` tetap proporsional di layar `16:9` / `21:9`, dilengkapi pengatur intensitas getaran gamepad `10%–100%`.)*

### 🔧 Fixed & Improved / Perbaikan & Peningkatan

- **Save File Integrity & Recovery:** Fixed an issue where automatic backup files inside `mc0/` could make the game flag valid saves as corrupted after multiple plays. Backups are now stored safely outside `mc0/`, and previously affected saves load cleanly again without losing progress.
  *(Memperbaiki bug file backup otomatis di dalam folder `mc0/` yang membuat save terbaca rusak setelah beberapa kali bermain. Backup kini disimpan di luar `mc0/`, dan save lama yang sudah terdampak otomatis terbaca normal kembali.)*
- **Hybrid-GPU Laptop Selection & Frame Pacing (`59.94 Hz`):** Added dedicated high-performance GPU hints for dual-GPU laptops, removed periodic save polling hitches during gameplay, aligned NTSC `59.94 Hz` frame pacing, and improved distant depth stability to reduce Z-fighting flicker.
  *(Menambahkan prioritas pemilihan GPU diskret pada laptop dual-GPU, menghilangkan beban polling penyimpanan saat bermain, menyelaraskan frame pacing NTSC `59.94 Hz`, serta mengurangi kedipan geometri kejauhan (`Z-fighting`).)*

---
## [1.1.0] - 2026-12-15

### ✨ Added / Fitur Baru

- **Full English & Indonesian In-Game Translation:** Complete non-destructive translation across menus, Basara Shop, weapons, armor, items, skills, character profiles, Conquest mode, battle objectives, and Story / Free / Conquest battle dialogues.
  *(Terjemahan lengkap bahasa Inggris & Indonesia untuk seluruh menu, Basara Shop, senjata, armor, item, skill, profil karakter, mode Conquest, objektif pertempuran, serta seluruh dialog Story, Free, dan Conquest.)*
- **Sharp Proportional SDF Font Rendering:** Crisp proportional **Barlow** fonts with automatic text-box wrapping, vertical centering, and steady interlaced alignment so dialogue banners and Camp/Shop info boxes stay legible without overflow.
  *(Rendering font proporsional **Barlow** berbasis SDF yang tajam dengan penyesuaian ukuran & pemusatan otomatis di dalam kotak dialog maupun menu tanpa meluber atau bergetar.)*
- **Optional Localized 2D UI Texture Packs (`Basara2_UI_Texture_Packs.zip`):** Clean-vector procedural English (`english_ui`) and Indonesian (`indonesia_ui`) 2D HUD and menu packs that match your selected in-game language automatically.
  *(Paket tekstur grafis menu 2D berbahasa Inggris (`english_ui`) dan Indonesia (`indonesia_ui`) opsional yang otomatis mengikuti pilihan bahasa game.)*
- **Official RecompLauncher Integration (`recomplauncher.json`):** One-click Easy Setup, ISO check, graphical settings menu, save backup paths, and **Open Mods Folder** / **Clear GL Shader Cache** quick actions.
  *(Integrasi resmi **RecompLauncher** untuk instalasi mudah, pengaturan grafis & bahasa, pelacakan save, serta aksi cepat folder mod dan cache shader.)*
- **In-Game Text & Menu Language Switcher:** Switch anytime between `English`, `Bahasa Indonesia`, and `Original Japanese` inside `Basara2_Launcher.exe`, RecompLauncher settings, or the live `F1` menu.
  *(Pemilih bahasa teks in-game (`English`, `Bahasa Indonesia`, atau `Original Japanese`) melalui Launcher, RecompLauncher, maupun menu `F1`.)*

### 🔧 Fixed & Improved / Perbaikan & Peningkatan

- **HD & Vector Texture Pack Performance:** Expanded the replacement texture cache budget (128 MB → 512 MB), added per-frame upload pacing, and enabled dual-thread background image decoding to eliminate menu/stage hitches when using texture packs.
  *(Meningkatkan cache tekstur replacement menjadi 512 MB, membatasi laju upload per frame, serta memakai dua thread decoder asinkron agar paket tekstur HD/UI berjalan ringan tanpa patah-patah.)*
- **Smooth Analog Stick Movement & Camera:** Switched XInput thumbsticks to direct low-latency polling with a radial deadzone, continuous rescaling, and smooth diagonal reach compensation so analog controls feel fluid like the D-pad.
  *(Memperbaiki respon stik analog dengan polling XInput langsung serta radial deadzone, rescaling kontinu, dan kompensasi jangkauan diagonal agar gerakan analog sehalus D-pad.)*
- **Borderless Fullscreen Default:** Enabled **Borderless Fullscreen** by default in ecomplauncher.json and runtime fallback settings (toggle anytime via F11 or Alt+Enter).
  *(Menyetel **Borderless Fullscreen** sebagai bawaan di ecomplauncher.json maupun pengaturan default runtime; tekan F11 atau Alt+Enter untuk beralih mode jendela.)*
- **Keyboard `Esc` Key Fix:** Disabled the default `Esc`-to-exit shortcut so pressing `Esc` works cleanly as **Circle / Back** and menu cancel without closing the game.
  *(Mematikan pintasan keluar instan pada tombol `Esc` agar `Esc` berfungsi normal sebagai **Circle / Back** di menu tanpa menutup game secara mendadak.)*

---
## [1.2.0] - 2026-12-17

### ✨ Added / Fitur Baru

- **Direct `.ISO` Disc Play:** Launch and play directly from your PS2 `.iso` file via `Basara2_Launcher.exe` or `Play_Basara2.bat` without mandatory 4.6 GB folder extraction first.
  *(Mendukung main langsung dari file `.iso` PS2 lewat `Basara2_Launcher.exe` maupun `Play_Basara2.bat` tanpa wajib ekstrak folder 4,6 GB terlebih dahulu.)*
- **Remastered Atmospheric Visuals:** Added toggleable per-stage `Depth Fog`, character `Rim Light`, `Contact & Water Sheen`, and `VFX Bloom Boost` options across the Launcher, RecompLauncher, and the live `F1` menu.
  *(Menambahkan efek visual remaster yang bisa diatur on/off di Launcher, RecompLauncher, dan menu `F1`: `Depth Fog` adaptif per-stage, `Rim Light` karakter, kilap & bayangan kontak permukaan, serta penguatan pendar efek `VFX Bloom Boost`.)*
- **Fast-Forward Turbo (`2x–4x` / Hold `Tab`):** Speed up menus, score screens, and repeated transitions with a configurable `2x–4x` toggle or by holding `Tab` in-game.
  *(Mode percepatan **Fast-Forward** `2x–4x` atau tahan tombol `Tab` in-game untuk melewati layar skor dan transisi berulang dengan cepat.)*
- **Camera FOV Slider (`85%–135%`) & One-Click Presets:** Customize battle camera field of view and switch instantly between `PS2 Classic`, `HD Remastered`, and `Max Performance` presets in `F1`.
  *(Pengaturan sudut pandang kamera (**Camera FOV** `85%–135%`) dan pilihan preset sekali klik `PS2 Classic`, `HD Remastered`, serta `Max Performance` di menu `F1`.)*
- **Blurred `4:3` Cutscene Sidebars & Rumble Strength (`10%–100%`):** Ambient-blurred sidebars keep `4:3` video cutscenes proportional on `16:9` / `21:9` displays, paired with adjustable controller vibration intensity.
  *(Bingkai samping blur ambien untuk menjaga cutscene video `4:3` tetap proporsional di layar `16:9` / `21:9`, dilengkapi pengatur intensitas getaran gamepad `10%–100%`.)*

### 🔧 Fixed & Improved / Perbaikan & Peningkatan

- **Save File Integrity & Recovery:** Fixed an issue where automatic backup files inside `mc0/` could make the game flag valid saves as corrupted after multiple plays. Backups are now stored safely outside `mc0/`, and previously affected saves load cleanly again without losing progress.
  *(Memperbaiki bug file backup otomatis di dalam folder `mc0/` yang membuat save terbaca rusak setelah beberapa kali bermain. Backup kini disimpan di luar `mc0/`, dan save lama yang sudah terdampak otomatis terbaca normal kembali.)*
- **Hybrid-GPU Laptop Selection & Frame Pacing (`59.94 Hz`):** Added dedicated high-performance GPU hints for dual-GPU laptops, removed periodic save polling hitches during gameplay, aligned NTSC `59.94 Hz` frame pacing, and improved distant depth stability to reduce Z-fighting flicker.
  *(Menambahkan prioritas pemilihan GPU diskret pada laptop dual-GPU, menghilangkan beban polling penyimpanan saat bermain, menyelaraskan frame pacing NTSC `59.94 Hz`, serta mengurangi kedipan geometri kejauhan (`Z-fighting`).)*

---
## [1.1.0] - 2026-12-15

### ✨ Added / Fitur Baru

- **Full English & Indonesian In-Game Translation:** Complete non-destructive translation across menus, Basara Shop, weapons, armor, items, skills, character profiles, Conquest mode, battle objectives, and Story / Free / Conquest battle dialogues.
  *(Terjemahan lengkap bahasa Inggris & Indonesia untuk seluruh menu, Basara Shop, senjata, armor, item, skill, profil karakter, mode Conquest, objektif pertempuran, serta seluruh dialog Story, Free, dan Conquest.)*
- **Sharp Proportional SDF Font Rendering:** Crisp proportional **Barlow** fonts with automatic text-box wrapping, vertical centering, and steady interlaced alignment so dialogue banners and Camp/Shop info boxes stay legible without overflow.
  *(Rendering font proporsional **Barlow** berbasis SDF yang tajam dengan penyesuaian ukuran & pemusatan otomatis di dalam kotak dialog maupun menu tanpa meluber atau bergetar.)*
- **Optional Localized 2D UI Texture Packs (`Basara2_UI_Texture_Packs.zip`):** Clean-vector procedural English (`english_ui`) and Indonesian (`indonesia_ui`) 2D HUD and menu packs that match your selected in-game language automatically.
  *(Paket tekstur grafis menu 2D berbahasa Inggris (`english_ui`) dan Indonesia (`indonesia_ui`) opsional yang otomatis mengikuti pilihan bahasa game.)*
- **Official RecompLauncher Integration (`recomplauncher.json`):** One-click Easy Setup, ISO check, graphical settings menu, save backup paths, and **Open Mods Folder** / **Clear GL Shader Cache** quick actions.
  *(Integrasi resmi **RecompLauncher** untuk instalasi mudah, pengaturan grafis & bahasa, pelacakan save, serta aksi cepat folder mod dan cache shader.)*
- **In-Game Text & Menu Language Switcher:** Switch anytime between `English`, `Bahasa Indonesia`, and `Original Japanese` inside `Basara2_Launcher.exe`, RecompLauncher settings, or the live `F1` menu.
  *(Pemilih bahasa teks in-game (`English`, `Bahasa Indonesia`, atau `Original Japanese`) melalui Launcher, RecompLauncher, maupun menu `F1`.)*

### 🔧 Fixed & Improved / Perbaikan & Peningkatan

- **High-SSAA Performance & HUD Stability:** Improved GPU shader path at `6x–8x` SSAA and fixed HUD layout distortion during intense Basara Arts effects.
  *(Peningkatan performa pada mode `6x–8x` SSAA serta perbaikan posisi/tampilan HUD saat efek Basara Arts aktif.)*
- **UI & Dialogue Box Fitting:** Improved text fitting for Victory/Defeat goal boxes, Battle Info panels, weapon names, Conquest HUD labels, and HUD meters.
  *(Penyempurnaan batas ukuran kotak teks misi, Battle Info, nama senjata, label Conquest, dan meteran HUD.)*
- **Font Licensing Notice:** Added **Barlow** SIL Open Font License 1.1 (`OFL-1.1.txt`) attribution in `THIRD-PARTY-LICENSES.txt` and `licenses/`.
  *(Menambahkan atribusi lisensi SIL OFL 1.1 font **Barlow** di dalam paket rilis.)*

---

## [1.0.0] - 2026-12-10

### ✨ Added / Fitur Baru

- **Native PC Controls & Mouse Look:** Full keyboard, mouse camera look (`WASD + Mouse` preset), and local 1P/2P gamepad support.
  *(Kontrol PC native lengkap dengan mouse look dan dukungan gamepad 1P/2P lokal.)*
- **Full Remapping & Hold-to-Mash Accessibility:** Custom button binding via Launcher or `controls.ini`, plus adjustable auto-fire hold mode (`8–20 Hz`).
  *(Remapping tombol penuh dan fitur aksesibilitas Hold-to-Mash dengan frekuensi 8–20 Hz.)*
- **HD Internal Rendering up to 8x SSAA:** Scale internal resolution from `1x` up to `8x` with Lanczos2 and FSR1 presentation filtering.
  *(Resolusi internal HD hingga 8x SSAA dilengkapi filter presentasi Lanczos2 dan FSR1.)*
- **True Hor+ Widescreen (16:9 / 21:9):** Expanded 3D field of view with an optional centered `4:3` HUD safe zone.
  *(Tampilan widescreen 16:9 / 21:9 Hor+ sejati dengan opsi menjaga HUD tetap di area 4:3.)*
- **Modern GPU Post-Processing:** Optional depth-based SSAO, Dual-Kawase HDR Bloom, ACES / Filmic tone mapping, FXAA, and CAS sharpening.
  *(Efek pasca-proses modern: SSAO, HDR Bloom, tone mapping ACES/Filmic, FXAA, dan CAS sharpening.)*
- **3D Texture Mipmaps & Anisotropic Filtering:** Automatic 3D mipmapping, up to `16x` anisotropic filtering, and optional real-time 2D HUD sharpening.
  *(Auto-mipmap tekstur 3D, filter anisotropik hingga 16x, serta penajaman HUD 2D opsional.)*
- **Locked 60 FPS Performance:** Smooth 60 FPS gameplay across Story, Gaiden, Free Battle, Conquest, and VS modes via the OpenGL 4.3+ renderer (optional external Vulkan add-on planned for v1.1).
  *(Performa stabil 60 FPS di seluruh mode permainan menggunakan renderer OpenGL 4.3+ bawaan; add-on Vulkan opsional direncanakan untuk v1.1.)*
- **Draw Distance & Motion Blur Controls:** Extended enemy/prop visibility presets and an optional toggle to disable PS2 frame ghosting.
  *(Opsi memperjauh jarak pandang musuh/objek serta toggle untuk mematikan efek ghosting bawaan PS2.)*
- **Native Windows Launcher:** Hardware-accelerated bilingual (`ID` / `EN`) launcher with settings editor, game file checker, and quick troubleshooting tools.
  *(Launcher Windows native dwibahasa untuk mengatur profil grafis, kontrol, save data, dan validasi file game.)*
- **In-Game `F1` Settings Menu:** Adjust visuals, audio, controls, and mods live without restarting the game.
  *(Panel pengaturan in-game lewat tombol `F1` tanpa perlu restart.)*
- **PS2 Memory Card & Save Importer:** Persistent saves in `mc0/`, ZIP backup/restore, and one-click `.ps2` memory card import.
  *(Penyimpanan persisten di `mc0/`, backup/restore ZIP, serta impor save `.ps2` dari emulator PS2.)*
- **Bilingual Live Subtitles (`ID` / `EN`):** External JSON subtitle system for stage intros, battle voice lines, and cutscenes.
  *(Sistem subtitle eksternal bahasa Indonesia & Inggris untuk dialog pertempuran dan cutscene.)*
- **Non-Destructive Mod Framework:** Drop custom texture packs or audio/data mods into `mods/` and toggle them in the Launcher (example placeholder mod planned for v1.1).
  *(Dukungan mod tekstur dan data non-destruktif di folder `mods/` melalui Launcher, tanpa merusak file game asli.)*
- **Enhanced Audio & XInput Rumble:** Dual-core stereo audio with reverb, soft peak limiting, independent BGM/SFX sliders, and controller vibration.
  *(Audio stereo jernih dengan efek reverb, kontrol volume BGM/SFX terpisah, serta getaran controller XInput.)*
- **Discord Rich Presence:** Optional live status showing current character and battle stage.
  *(Opsi integrasi Discord Rich Presence untuk menampilkan karakter dan stage yang sedang dimainkan.)*

### 🔧 Fixed / Perbaikan

- **Audio Stability:** Fixed audio crackling and cutouts during heavy battles and scene transitions.
  *(Memperbaiki suara pecah dan putus-putus saat pertempuran padat maupun transisi adegan.)*
- **Terrain Collision:** Fixed character floating behavior after rapid consecutive jump inputs.
  *(Memperbaiki bug karakter melayang setelah melompat berulang kali dengan cepat.)*
- **Storage Streaming:** Eliminated intermittent stutter during dialogue and voice playback on slower drives.
  *(Menghilangkan stutter sesaat saat pemutaran dialog dan suara karakter pada media penyimpanan lambat.)*
- **Widescreen Culling:** Fixed diagonal terrain clipping on open stages when using 16:9 and 21:9 aspect ratios.
  *(Memperbaiki terrain terpotong di tepi layar saat menggunakan aspek rasio 16:9 dan 21:9.)*
- **Controller Vibration Cleanup:** Fixed controller rumble getting stuck active when exiting or pausing the game.
  *(Memperbaiki getaran gamepad yang terkadang tetap menyala saat game dijeda atau ditutup.)*

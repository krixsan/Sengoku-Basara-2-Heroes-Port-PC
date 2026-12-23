# ⚔️ Sengoku Basara 2: Heroes — Native PC Port

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

![Title Screen](screenshots/01_title_screen.png)

> ⚠️ **Legal Notice / Pemberitahuan Legal**
>
> **EN:** This project is an unofficial, fan-made native PC port wrapper. **No copyrighted game files are included.** You MUST own a legal copy of *Sengoku Basara 2: Heroes* (PS2, Japan, `SLPM-66848`) and provide your own game files. See [DISCLAIMER.md](DISCLAIMER.md).
>
> **ID:** Proyek ini adalah wrapper port PC native tidak resmi buatan penggemar. **Tidak ada file game berhak cipta yang disertakan.** Kamu WAJIB memiliki salinan legal *Sengoku Basara 2: Heroes* (PS2, region Jepang, `SLPM-66848`) dan menyiapkan file game sendiri. Lihat [DISCLAIMER.md](DISCLAIMER.md).

---

## ✨ Features / Fitur Utama

- 🎮 **Native PC Controls & Remapping:** Full keyboard, mouse look (`WASD + Mouse`), and gamepad support with XInput vibration and Hold-to-Mash accessibility.
  *(Kontrol PC native lengkap: keyboard, mouse look, dan gamepad XInput beserta getaran serta fitur Hold-to-Mash.)*
- 🖥️ **True Widescreen & HD Resolution:** Native 16:9 / 21:9 Hor+ camera with optional 4:3 centered HUD, plus internal resolution scaling up to 8x SSAA.
  *(Widescreen 16:9 / 21:9 Hor+ sejati dengan opsi HUD 4:3 di tengah, serta resolusi HD hingga 8x SSAA.)*
- 🎨 **Modern GPU Post-Processing:** Optional depth-based SSAO, Dual-Kawase HDR Bloom, ACES/Filmic tone mapping, FXAA, CAS sharpening, anisotropic filtering, and smooth present filters (Lanczos / FSR1).
  *(Efek GPU modern opsional: SSAO, HDR Bloom, tone mapping ACES/Filmic, FXAA, penajaman CAS, filter anisotropik, dan upscaling halus.)*
- 🌐 **Full English & Indonesian Localization:** Complete non-destructive translation covering menus, Basara Shop, weapons, armor, items, skills, Conquest mode, battle objectives, and Story/Free/Conquest dialogues rendered with a crisp proportional SDF font, plus live battle subtitles and optional clean-vector 2D UI texture packs (`Basara2_UI_Texture_Packs.zip`).
  *(Terjemahan penuh bahasa Inggris & Indonesia tanpa merusak file game asli: seluruh menu, Basara Shop, senjata/armor/item/skill, Conquest, serta dialog pertempuran dengan font SDF tajam, ditambah subtitle suara dan paket tekstur UI 2D opsional.)*
- ⚡ **Locked 60 FPS Performance:** Smooth 60 FPS gameplay on modern Windows 10/11 PCs using the OpenGL 4.3+ renderer (optional external Vulkan add-on planned for a future release — see [Vulkan Info](docs/VULKAN-OPTIONAL.md)).
  *(Performa stabil 60 FPS di Windows 10/11 dengan renderer OpenGL 4.3+ bawaan; add-on Vulkan opsional direncanakan untuk rilis mendatang.)*
- 🪟 **RecompLauncher Easy Setup & Native `Basara2_Launcher.exe`:** Install directly through **RecompLauncher** (`recomplauncher.json` included) or use the standalone Windows launcher and live `F1` menu to manage graphics, language, audio, controls, mods, and PS2 memory card saves.
  *(Dukungan penuh RecompLauncher Easy Setup serta launcher Windows mandiri dan menu cepat in-game `F1` untuk mengatur grafis, bahasa, audio, kontrol, mod, dan save PS2.)*

![Gameplay Showcase](screenshots/03_stage1_bridge_4x_16x9.png)

---

## 📚 Documentation / Dokumentasi

| Guide / Panduan | Description / Deskripsi |
|---|---|
| 📥 [Installation Guide](docs/INSTALL.md) | Setup via RecompLauncher or portable ZIP with your legal game copy *(Panduan instalasi via RecompLauncher maupun ZIP portabel)* |
| 🎮 [Controls & Remapping](docs/CONTROLS.md) | Default keyboard, mouse look, gamepad bindings, & accessibility *(Kontrol default, mouse, & remapping)* |
| ⚙️ [Settings Reference](docs/SETTINGS.md) | User-facing graphics, localization, post-FX, audio, & advanced options *(Referensi lengkap pengaturan)* |
| 🧩 [Mod Installation Guide](docs/MODS.md) | How to install `Basara2_UI_Texture_Packs.zip` and custom mods *(Cara memasang paket tekstur UI & mod)* |
| 🌋 [Optional: Vulkan Backend](docs/VULKAN-OPTIONAL.md) | Notes on the default OpenGL renderer and planned optional Vulkan add-on *(Info renderer OpenGL & rencana add-on Vulkan)* |
| ❓ [FAQ](docs/FAQ.md) | Common legal, localization, compatibility, & gameplay questions *(Pertanyaan yang sering diajukan)* |
| ⚠️ [Known Issues](docs/KNOWN_ISSUES.md) | Current v1.1 limitations & bug reporting template *(Limitasi versi 1.1 & cara lapor bug)* |
| 🏆 [Credits](docs/CREDITS.md) | Project lead, open-source libraries, & community acknowledgments *(Kredit & ucapan terima kasih)* |
| 📜 [Changelog](CHANGELOG.md) | Release history *(Catatan rilis)* |
| 🐧 [Steam Deck & Linux Guide](docs/STEAM_DECK_GUIDE.md) | Linux x64 & Steam Deck setup *(Panduan Linux & Steam Deck)* |
| ⚖️ [Disclaimer](DISCLAIMER.md) & [License (GPL-3.0)](LICENSE.md) | Legal terms & GPL-3.0 source license *(Ketentuan legal & lisensi GPL-3.0)* |

---

## 🚀 Quick Start / Mulai Cepat

1. **Via RecompLauncher (Recommended):** Open **RecompLauncher**, search for this project, provide your legal `SLPM-66848` PS2 `.iso` or extracted folder when prompted, and click **Play**.
2. **Manual Portable Setup:**
   - Download **`Basara2_Heroes_NativePC_Portable.zip`** (and optionally **`Basara2_UI_Texture_Packs.zip`** for localized 2D menu graphics) from the [Releases](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/releases) tab.
   - Extract to a clean folder such as `C:\Games\Basara2PC\`.
   - Prepare your own legal extracted files of *Sengoku Basara 2: Heroes* (`SLPM-66848`) in a separate folder (e.g., `C:\Games\Basara2Game\`).
   - Double-click `Basara2_Launcher.exe`, choose your game folder (or extract ISO) and language (`English` / `Bahasa Indonesia` / `Original JP`), and click **PLAY**.
3. Follow the full instructions in [docs/INSTALL.md](docs/INSTALL.md).

*(Pilih cara tercepat lewat **RecompLauncher** atau unduh **`Basara2_Heroes_NativePC_Portable.zip`** (serta opsional **`Basara2_UI_Texture_Packs.zip`**) dari tab Releases, ekstrak ke `C:\Games\Basara2PC\`, siapkan salinan legal `SLPM-66848` milikmu di folder terpisah, lalu buka `Basara2_Launcher.exe` dan klik **PLAY**. Lihat panduan lengkap di [docs/INSTALL.md](docs/INSTALL.md).)*

---

## 🐧 Linux x64 & Steam Deck Setup / Instalasi Linux x64 & Steam Deck

1. Download **`Basara2_Heroes_Linux_x64_Portable.tar.gz`** from [Releases](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/releases) and extract it (e.g. `~/Games/Basara2Linux/`).
2. Double-click **`Basara2_Heroes.desktop`** or **`Basara2_Launcher`** (or run `./Play_Basara2_Linux.sh`) to open the native Linux GUI launcher, select your legal `SLPM_668.48` or `.iso`, choose `Auto-Detect GPU`, and click **PLAY**.
3. **System libraries (Ubuntu / Debian / SteamOS):** OpenGL 4.3+, X11 (`libX11`, `libXrandr`, `libXi`, `libXinerama`, `libXcursor`), PulseAudio/PipeWire (`libpulse`, `libasound2`), and FFmpeg (`libavcodec`, `libavformat`, `libavutil`, `libswscale`, `libswresample`). See [docs/STEAM_DECK_GUIDE.md](docs/STEAM_DECK_GUIDE.md).

*(Unduh **`Basara2_Heroes_Linux_x64_Portable.tar.gz`**, ekstrak, lalu buka **`Basara2_Launcher`** atau `./Play_Basara2_Linux.sh` untuk memilih `SLPM_668.48` / `.iso` Anda dan klik **PLAY**.)*

---

## 🛠️ Build from Source (GPL-3.0) / Kompilasi dari Source

> You must supply your own legal `SLPM_668.48` PS2 ELF to generate the game-specific C++ translation files with `ps2xRecomp` before building `ps2EntryRunner`.

- **Linux x64:**
  ```bash
  cmake -S PS2Recomp -B build-linux -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_FLAGS="-msse4.1"
  cmake --build build-linux --target ps2xRecomp -j$(nproc)
  ./build-linux/ps2xRecomp/ps2xRecomp config/recomp.toml
  cmake --build build-linux --target ps2EntryRunner -j$(nproc)
  cmake -S launcher/linux -B build-launcher -DCMAKE_BUILD_TYPE=Release -DPS2_LINUX_BUILD=$PWD/build-linux -DRAYLIB_SRC_DIR=$PWD/build-linux/_deps/raylib-src
  cmake --build build-launcher -j$(nproc)
  ```
- **Windows x64 (VS 2022 Build Tools + CMake):**
  ```powershell
  cmake -S PS2Recomp -B build-win -G "Visual Studio 17 2022" -A x64
  cmake --build build-win --config RelWithDebInfo --target ps2xRecomp
  .\build-win\ps2xRecomp\RelWithDebInfo\ps2xRecomp.exe config\recomp.toml
  msbuild build-win\ps2xRuntime\ps2EntryRunner.vcxproj /m:1 /p:CL_MPCount=1 /p:Configuration=RelWithDebInfo /p:Platform=x64
  .\launcher\windows\build_native_launcher.ps1
  ```

---

## 💬 Community, Credits & Contact / Komunitas & Kontak

- **Translation & Port Lead:** `Translated by krixsan` — 100% Free Fan Project (*Gratis / Dilarang Dijual / Not for Sale*)
- **Discord Server (Discussion, Help & Mods / Diskusi & Bantuan):** [https://discord.gg/xfsFZ8ncz](https://discord.gg/xfsFZ8ncz)
- **Support Creator (Optional Personal Tip Jar / Apresiasi Kreator Pribadi):** [https://trakteer.id/krixsan](https://trakteer.id/krixsan)
  *(All releases, translations, and UI packs are 100% free with zero paywalls. Voluntary personal tips support `krixsan` as an independent creator and never grant or sell game content. / Seluruh rilis, terjemahan, dan mod 100% gratis tanpa konten berbayar; dukungan bersifat pribadi dan sukarela untuk kreator.)*
- **Bug Reports:** [GitHub Issues](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/issues)
- **Legal / Takedown Inquiries:** `krixsan4@gmail.com`

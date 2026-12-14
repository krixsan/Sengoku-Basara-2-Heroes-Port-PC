# 📥 Installation Guide / Panduan Instalasi

Welcome! Choose either **RecompLauncher** (quick automated setup) or the **Standalone Portable ZIP** (`Basara2_Launcher.exe`) to run **Sengoku Basara 2: Heroes — Native PC Port v1.1.0** cleanly on Windows.

*(Selamat datang! Kamu bisa menggunakan **RecompLauncher** untuk instalasi otomatis cepat atau memakai **ZIP Portabel Mandiri** dengan **`Basara2_Launcher.exe`** di Windows.)*

---

## 💻 Requirements / Kebutuhan Sistem

| Component / Komponen | Minimum | Recommended / Rekomendasi |
|---|---|---|
| **OS** | Windows 10 (64-bit) | Windows 10 / Windows 11 (64-bit) |
| **CPU** | Quad-core x64 processor | Intel Core i5-8400 / AMD Ryzen 5 2600 or newer |
| **RAM** | 8 GB | 16 GB (recommended for 4x–8x HD & mods) |
| **GPU** | OpenGL 4.3+ compatible | NVIDIA GTX 1050 / AMD RX 560+ (RTX 3060+ for 6x–8x SSAA & SSAO) |
| **Storage / Penyimpanan** | 5 GB free space | 5 GB free space on an **SSD** *(disarankan SSD untuk streaming audio mulus)* |
| **Controls / Kontrol** | Keyboard + Mouse | Keyboard + Mouse or XInput / community-mapped Gamepad *(opsional)* |

---

## 📦 Step 1 — Choose Setup Method / Pilih Metode Instalasi

### Option A: Quick Install via RecompLauncher (Recommended)
1. Install and open **[RecompLauncher](https://recomplauncher.com)**.
2. Search for **Sengoku Basara 2: Heroes** (or load this repository / `v1.1.0` release).
3. When prompted, select your own legal `SLPM-66848` PS2 `.iso` or extracted game folder — RecompLauncher handles extraction, default settings (including English text), and updates automatically.
4. *(Optional)* Download **`Basara2_UI_Texture_Packs.zip`** from [Releases](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/releases), click **Open Mods Folder** inside RecompLauncher, and extract `english_ui/` & `indonesia_ui/` into `mods/`.

### Option B: Standalone Portable ZIP (`Basara2_Launcher.exe`)
1. Open the **[Releases](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/releases)** page on GitHub.
2. Download **`Basara2_Heroes_NativePC_Portable.zip`** (~45–55 MB) and, optionally, **`Basara2_UI_Texture_Packs.zip`** for localized 2D menu graphics.

*(Opsi A: gunakan **RecompLauncher** untuk instalasi satu klik dan pilih ISO/folder game legalmu. Opsi B: unduh **`Basara2_Heroes_NativePC_Portable.zip`** serta opsional **`Basara2_UI_Texture_Packs.zip`** dari tab Releases.)*

---

## 📂 Step 2 — Extract the Portable ZIP / Ekstrak ZIP Portabel *(Option B)*

Extract **`Basara2_Heroes_NativePC_Portable.zip`** into a **clean, simple folder path** without special characters, avoiding `Program Files`. If you downloaded **`Basara2_UI_Texture_Packs.zip`**, extract it into the same root folder so `mods/english_ui/` and `mods/indonesia_ui/` sit under `mods/`.

- ✅ **Good path / Path bagus:** `C:\Games\Basara2PC\`
- ❌ **Avoid / Hindari:** `C:\Program Files\Basara 2 PC\` (protected write permissions may block saving configs or memory cards)

> 💡 **Note / Catatan:** This is a **portable** package — no Windows installer and no administrator privileges are required.
> *(Paket ini bersifat **portabel** — tidak memerlukan installer dan tidak membutuhkan hak administrator.)*

---

## 💿 Step 3 — Prepare Your Own Game Files / Siapkan File Game Kamu Sendiri

> ⚠️ **MOST IMPORTANT STEP — Please read carefully / BAGIAN PALING PENTING — Baca perlahan**
>
> You **MUST** own a **LEGAL copy** of *Sengoku Basara 2: Heroes* for PlayStation 2 (`SLPM-66848`, Japan region). **This project does NOT include any game files.**
>
> *(Kamu **WAJIB** memiliki salinan **LEGAL** game *Sengoku Basara 2: Heroes* untuk PS2 (`SLPM-66848`, region Jepang). Proyek ini **TIDAK** menyertakan file game apa pun.)*

### How to prepare / Cara menyiapkan (pilih salah satu):

1. **(a) From a physical PS2 disc / Jika punya disc fisik:** Rip an ISO image from your own disc using a disc ripping tool of your choice (such as ImgBurn), then extract that ISO.
2. **(b) From your personal ISO backup / Jika sudah punya ISO legal:** Extract the ISO directly (or use the built-in ISO extractor inside `Basara2_Launcher.exe`).

The extracted game folder must contain at least:
*(Hasil ekstraksi harus berisi minimal file berikut:)*

- `SLPM_668.48` *(main PS2 executable, ~4 MB)*
- `LINKDT01.AFS`
- `LINKDT02.AFS`
- `LINKDATA.AFS`
- `.IRX` module files & `SYSTEM.CNF`

Save your extracted game files into a **separate folder**, for example `C:\Games\Basara2Game\` — **do NOT mix** them randomly into `C:\Games\Basara2PC\` (unless prompted by the launcher's built-in extractor).

> 🚫 **Policy / Kebijakan:** We do **NOT** provide game files and do **NOT** link to any download sites. If you do not own a legal copy, this project is not for you.
> *(Kami **TIDAK** menyediakan file game dan **TIDAK** mengarahkan ke situs download mana pun. Jika kamu tidak punya salinan legal, proyek ini tidak diperuntukkan bagimu.)*

---

## 🚀 Step 4 — First Launch / Jalankan Pertama Kali

1. Open your extracted port folder (`C:\Games\Basara2PC\`) and double-click **`Basara2_Launcher.exe`**.
2. Point the launcher to your game files:
   - Click **Browse** next to the game executable path and select `SLPM_668.48` inside `C:\Games\Basara2Game\`, **or**
   - Use the **Extract PS2 ISO** option inside the launcher if you prefer extracting directly from your personal `.iso` file.
3. The launcher automatically verifies that `SLPM_668.48` is present and valid for `SLPM-66848`. If verification fails:
   - Make sure the ISO extraction completed without errors and all `.AFS` files sit alongside `SLPM_668.48`.
   - Confirm the region matches **Sengoku Basara 2: Heroes (Japan, `SLPM-66848`)** — the original *Sengoku Basara 2* (`SLPM-66447`) is a different title.
4. *(Optional)* Adjust your preferred settings in the launcher:
   - **In-Game Text Language:** `English`, `Bahasa Indonesia`, or `Original JP`
   - **Upscale:** `1x` to `8x` (`2x` or `4x` recommended to start)
   - **Aspect Ratio:** `16:9` (True Hor+ Widescreen), `21:9`, `4:3`, or `Fill`
   - **VSync:** `On` for smooth 60 FPS
   - **Subtitles:** `EN`, `ID`, or `Off`
   - **GPU Backend:** `OpenGL` (default in v1.1.0 with full Post-FX support; optional external Vulkan add-on planned for a future release — see [VULKAN-OPTIONAL.md](VULKAN-OPTIONAL.md))
5. Click **PLAY** *(or **MAIN SEKARANG**)*.

*(Buka folder port, double-click **`Basara2_Launcher.exe`**, pilih file `SLPM_668.48` di folder game terpisah (atau ekstrak dari ISO legalmu via launcher), atur opsi grafis/subtitle bila diinginkan, lalu klik **PLAY**.)*

---

## 🎮 Step 5 — Play / Mainkan

The game boots directly to the Capcom / title screen and is immediately playable. Check [Controls & Remapping](CONTROLS.md) for default keybindings.

### Quick Hotkeys / Hotkey Cepat

| Key / Tombol | Action / Fungsi |
|---|---|
| **`F1`** *(or `Select + Start`)* | Open live in-game **Settings** panel *(buka panel pengaturan tanpa restart)* |
| **`F2`** | Cycle Aspect Ratio quickly (`4:3` / `16:9` / `Fill` / `21:9`) *(ganti aspek rasio cepat)* |
| **`F11`** or **`Alt + Enter`** | Toggle Fullscreen / Windowed *(masuk/keluar mode layar penuh)* |
| **`Esc`** | Pause game / Cancel in menus *(jeda / batal di menu)* |
| **`F9`** | Capture diagnostic report bundle in the logs folder *(rekam laporan diagnostik jika ada bug untuk GitHub Issues)* |

---

## 💾 Step 6 — Save & Mods / Save Data & Mod

- **Automatic Saves / Save Otomatis:** In-game saves are stored persistently inside the `mc0/` folder in your port directory. *(Save game otomatis tersimpan di folder `mc0/`.)*
- **Import Old PS2 Saves / Impor Save Lama:** Open `Basara2_Launcher.exe` → **Save Data** tab → click **Import `.ps2`** to bring over existing `SLPM-66848` saves. You can also create/restore ZIP backups there.
- **Install Mods / Pasang Mod:** Place unpacked mod packs into `mods/` and enable them in the launcher's **Mods** tab (or press **Reload Mods** inside `F1`). See [Mod Installation Guide](MODS.md) for details.

---

## 🛠️ Troubleshooting / Pemecahan Masalah

| Symptom / Gejala | Solution / Solusi |
|---|---|
| **Game won't start / Black screen** *(Game tidak jalan / layar hitam)* | Update your GPU drivers to the latest version and confirm OpenGL 4.3+ support; keep **GPU Backend** set to **OpenGL** (`v1.1.0` default). |
| **Controller not detected** *(Controller tidak terdeteksi)* | Check XInput / controller connection, unplug and replug the gamepad, then restart the launcher. |
| **Low FPS** *(FPS rendah)* | Lower **Upscale** to `2x`, set **Draw Distance** to `Normal`, and disable **SSAO** / **HDR Bloom** in the `F1` menu. |
| **Audio crackle or stutter** *(Audio kresek-kresek / putus-putus)* | Check [Known Issues](KNOWN_ISSUES.md); place your extracted game files on an **SSD** rather than a slow mechanical HDD. |
| **Save won't load** *(Save tidak terbaca)* | Verify the port folder (outside `Program Files`) has write access to `mc0/`, or re-import your save via the **Save Data** tab. |
| **Mod does not appear** *(Mod tidak muncul)* | Make sure `mods/<pack_name>/mod.toml` exists, then refresh/enable it in the launcher's **Mods** tab or press **Reload Mods** in `F1`. |
| **Launcher fails to launch game** *(Launcher gagal menjalankan game)* | Check your paths in the launcher Tools/Diagnostics tab, and report issues on GitHub with your GPU model and Windows version. |
| **Game file verification failed** *(Verifikasi file game gagal)* | Confirm your files come from **Sengoku Basara 2: Heroes (`SLPM-66848`, Japan)** and that the ISO extraction completed cleanly. |

---

## ➡️ Next Steps / Langkah Selanjutnya

- Read [Controls & Remapping](CONTROLS.md) to customize keyboard, mouse look, or gamepad bindings.
- Read [Settings Reference](SETTINGS.md) for all user-facing visual, localization, audio, and gameplay settings.
- Read [Mod Installation Guide](MODS.md) to install texture packs or create your own mods.
- Read [Known Issues](KNOWN_ISSUES.md) before reporting bugs on [GitHub Issues](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/issues).

# 🧩 Mod Installation Guide / Panduan Instalasi Mod

## 💡 What is a Mod? / Apa itu Mod?

**EN:** Mods let you customize visuals, HUD graphics, audio clips, and translation subtitles in *Sengoku Basara 2: Heroes* without modifying or damaging your original extracted game files.

**ID:** Mod memungkinkan kamu mengganti tekstur HD, antarmuka HUD, suara, maupun subtitle terjemahan secara aman tanpa mengubah atau merusak file game aslimu.

---

## ⚙️ How Mods Work / Cara Kerja Mod

**EN:** Drop compatible mod packs into the `mods/` directory inside your port folder, then toggle them on or off inside `Basara2_Launcher.exe`. Your original game folder remains completely untouched, so you can disable any mod in one click.

**ID:** Cukup taruh folder mod yang kompatibel ke dalam direktori `mods/` di folder port, lalu aktifkan atau nonaktifkan lewat `Basara2_Launcher.exe`. Folder file game aslimu tetap bersih tanpa modifikasi.

---

## 📥 Installing a Mod / Memasang Mod

1. **Download or prepare** a community mod package that follows the `mod.toml` structure.
2. **Extract** the mod folder into `mods/` inside your port directory, so it looks like:
   `C:\Games\Basara2PC\mods\my_custom_pack\mod.toml`
3. **Open `Basara2_Launcher.exe`** → go to the **Mods** tab → click **Refresh** and check the box next to the mod pack.
4. **Launch the game** (or press `F1` → **Reload Mods** if the game is already running).

*(Ekstrak folder mod ke `mods/<nama_mod>/` sehingga berisi `mod.toml`, buka tab **Mods** di `Basara2_Launcher.exe`, centang mod tersebut, lalu jalankan game.)*

---

## 🔘 Enabling & Disabling Mods / Mengaktifkan & Menonaktifkan Mod

You can toggle mods visually in the Launcher's **Mods** tab, or manage them manually via `mods/mods_state.ini` (2-line format example):

```ini
# pack_folder = 1 (enabled) or 0 (disabled)
my_custom_pack = 1
```

*(Gunakan tab **Mods** pada Launcher atau atur `1`/`0` di `mods/mods_state.ini` seperti contoh di atas.)*

---

## 🎨 Official Localized 2D UI Texture Packs (`Basara2_UI_Texture_Packs.zip`)

**EN:** Available as an optional download alongside `v1.1.0`, **`Basara2_UI_Texture_Packs.zip`** bundles two clean-vector 2D UI packs (`mods/english_ui/` and `mods/indonesia_ui/`). Both packs automatically match your selected **In-Game Text Language** (`English` or `Bahasa Indonesia`):

1. Download **`Basara2_UI_Texture_Packs.zip`** from the [Releases](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/releases) page.
2. **If using RecompLauncher:** Click **Open Mods Folder** in RecompLauncher and extract `english_ui/` and `indonesia_ui/` inside it (or extract the ZIP into your install directory; **Load Replacement Textures** is already enabled by default in RecompLauncher).
3. **If using Portable ZIP (`Basara2_Launcher.exe`):** Extract `Basara2_UI_Texture_Packs.zip` directly into your port folder (`C:\Games\Basara2PC\`), enable **Load Replacement Textures** and **Mods Enabled**, then click **PLAY** (or press `F1` → **Reload Mods**).

**ID:** Paket opsional **`Basara2_UI_Texture_Packs.zip`** di halaman Releases berisi paket tekstur menu 2D vektor bersih (`mods/english_ui/` dan `mods/indonesia_ui/`) yang otomatis menyesuaikan pilihan **In-Game Text Language**:

1. Unduh **`Basara2_UI_Texture_Packs.zip`** dari tab Releases.
2. **Pengguna RecompLauncher:** Klik **Open Mods Folder** lalu ekstrak `english_ui/` dan `indonesia_ui/` ke dalamnya.
3. **Pengguna ZIP Portabel:** Ekstrak `Basara2_UI_Texture_Packs.zip` langsung ke folder port (`C:\Games\Basara2PC\`), pastikan **Load Replacement Textures** aktif di Launcher / `F1`, lalu klik **PLAY**.

---

## 🛠️ Creating Your Own Mod / Membuat Mod Sendiri

**EN:** Check [mods/README.md](../mods/README.md) for the exact folder layout, `mod.toml` template, and asset naming rules. Only distribute original artwork, custom audio, or translations that you created or have permission to share — never redistribute copyrighted Capcom assets.

**ID:** Lihat [mods/README.md](../mods/README.md) untuk templat `mod.toml` dan aturan penamaan aset. Distribusikan hanya karya orisinal atau terjemahan yang kamu miliki haknya — jangan pernah membagikan ulang aset berhak cipta milik Capcom.

---

## 🔧 Troubleshooting / Pemecahan Masalah

| Problem / Masalah | Solution / Solusi |
|---|---|
| **Mod not showing in Launcher** *(Mod tidak muncul)* | Check that `mod.toml` is directly inside `mods/<pack_name>/` (not nested an extra folder deep) and click **Refresh**. |
| **Textures not changing in-game** *(Tekstur belum berubah)* | Ensure **Mods Enabled** and **HD Texture Replacement** are both `On` in Settings, then click **Reload Mods** in `F1`. |
| **Game crashes after adding a mod** *(Crash setelah pasang mod)* | Disable the new pack in `Basara2_Launcher.exe` → **Mods** tab (or set `= 0` in `mods/mods_state.ini`) and test again. |
| **Does a mod break my save files?** *(Apakah mod merusak save?)* | No — mods only alter presentation assets safely at runtime without corrupting `mc0/` save data. |

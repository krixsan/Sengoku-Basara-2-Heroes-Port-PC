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

## 📦 Example Mod / Contoh Mod (v1.1)

**EN:** No pre-built texture packs are bundled in `v1.0.0`. A lightweight example mod using original placeholder assets is planned for `v1.1` to demonstrate the folder structure. In the meantime, you can install community-created packs or build your own original packs under `mods/`.

**ID:** Paket rilis `v1.0.0` tidak menyertakan paket tekstur tambahan. Contoh mod ringan beraset orisinal rencananya akan ditambahkan di versi `v1.1`. Saat ini kamu sudah bisa memasang paket mod komunitas atau membuat mod orisinal sendiri di dalam folder `mods/`.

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

# 🧩 Mod Format Reference / Referensi Format Mod

## 📁 Folder Structure / Struktur Folder

```text
mods/
├── mods_state.ini
└── <pack_name>/
    ├── mod.toml
    ├── textures/
    │   └── <id>-<palette>-<meta>.png
    └── afs/
        └── LINKDT02/
```

---

## 📄 `mod.toml` Format / Format `mod.toml`

Place a `mod.toml` manifest inside `mods/<pack_name>/` (8-line example):

```toml
[mod]
name = "My Custom Pack"
author = "AuthorName"
version = "1.0.0"
description = "Custom UI or audio pack"
language = "en" # Optional: "*", "en", or "id"
target = "SLPM-66848"
enabled = true

[assets]
textures = "textures/"
afs = "afs/"
```

---

## 🏷️ Asset Naming Convention / Aturan Penamaan Aset

- **Textures (`textures/`):** Name custom PNG replacements using `<id>-<palette>-<meta>.png` or `<id>-<meta>.png` — consult your extraction tool output for the exact target texture identifiers.
- **Audio / Data (`afs/`):** Place compatible replacement files under `afs/<ARCHIVE_NAME>/<file_id>.<ext>` within the original slot allocation size.

*(Untuk tekstur di `textures/`, gunakan pola `<id>-<palette>-<meta>.png` atau `<id>-<meta>.png` sesuai keluaran alat ekstraksi teksturmu. Untuk pengganti data/audio di `afs/`, sesuaikan dengan ID sub-file dan pastikan ukurannya tidak melebihi slot asli.)*

---

## 🔘 Enabling via `mods_state.ini`

```ini
# Toggle packs (1 = enabled, 0 = disabled)
my_custom_pack = 1
```

---

## ⚠️ Legal Notes / Catatan Penting

- **Do NOT distribute original Capcom assets** (textures, voice clips, music, or game data) in shared mod packages.
- Only share original artwork, fan translations, or community-created assets.

*(**DILARANG mendistribusikan aset asli milik Capcom** di dalam paket mod yang dibagikan ke publik. Bagikan hanya aset buatan sendiri atau terjemahan komunitas.)*

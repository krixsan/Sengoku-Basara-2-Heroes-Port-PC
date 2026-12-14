# ⚠️ Known Issues / Masalah yang Diketahui

## 📋 Current Limitations (v1.1.0) / Limitasi Versi 1.1.0

| Issue / Masalah | Workaround / Solusi Sementara | Status |
|---|---|---|
| **Windows Only:** Linux, macOS, and Android builds are not supported in v1.1. *(Belum mendukung Linux, macOS, atau Android di v1.1.)* | Run on Windows 10/11 64-bit PCs. | **Planned** |
| **Slow Storage Audio Hiccup:** Story mode voice lines may occasionally crackle or hiccup if the extracted game files sit on a slow 5400 RPM mechanical HDD. *(Dialog di Story mode bisa tersendat sesaat bila file game ditaruh di HDD lambat.)* | Place your extracted game folder on an **SSD** for instant streaming. | **Investigating** |
| **Borderless Fullscreen Only:** Exclusive hardware fullscreen mode is not available; fullscreen uses borderless window mode. *(Mode layar penuh masih borderless, belum exclusive fullscreen.)* | Press `F11` or `Alt + Enter` for seamless borderless fullscreen. | **Planned** |
| **Vulkan Backend Not Bundled:** Releases bundle the permissive OpenGL backend only; an optional Vulkan add-on is planned separately for a future release. *(Backend Vulkan tidak disertakan di rilis ini; add-on opsional terpisah direncanakan di rilis mendatang.)* | Use the default **OpenGL** backend (see [VULKAN-OPTIONAL.md](VULKAN-OPTIONAL.md)). | **Planned** |
| **Mod Texture Reload Timing:** Newly toggled texture packs may need a scene transition or clicking **Reload Mods** in `F1` to refresh all cached textures. *(Paket tekstur baru terkadang baru terlihat penuh setelah pindah layar atau menekan Reload Mods di `F1`.)* | Press `F1` → **Reload Mods** or restart the stage. | **Workaround Available** |
| **Non-XInput Gamepad Mapping Differences:** Some older DirectInput / HID controllers may use custom button orderings until mapped. *(Beberapa controller non-XInput mungkin butuh penyesuaian tombol awal.)* | Rebind any swapped buttons in the Launcher's **Controls** tab. | **Workaround Available** |

---

## 🐛 Reporting a Bug / Cara Melaporkan Bug

Before opening an issue, please ensure you are running a **legitimate copy** of *Sengoku Basara 2: Heroes* (`SLPM-66848`). **Issues involving pirated copies will be closed.**

*(Sebelum membuat laporan bug, pastikan kamu menggunakan salinan game legal `SLPM-66848`. Laporan dari salinan bajakan tidak akan diproses.)*

Please include the following template when posting to [GitHub Issues](https://github.com/krixsan/Sengoku-Basara-2-Heroes-Port-PC/issues):

```markdown
**System Information:**
- GPU Model & Driver Version: (e.g., NVIDIA RTX 3060 / 566.xx)
- Windows Version: (e.g., Windows 11 23H2 x64)
- Storage Type for Game Files: (SSD / HDD)
- GPU Backend & Upscale: (e.g., OpenGL 4x, 16:9)

**Steps to Reproduce:**
1. ...
2. ...

**Expected Behavior:**
...

**Actual Behavior:**
...
```

> 💡 **Tip / Tips:** If the issue happens in-game, you can press **`F9`** to save a diagnostic bundle inside the logs folder and describe what happened (please check that no personal info is attached before sharing screenshots).

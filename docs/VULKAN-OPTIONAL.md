# 🌋 Optional: Vulkan Backend / Opsional: Backend Vulkan

**EN:** Version `1.0.0` of **Sengoku Basara 2: Heroes — Native PC Port** ships with the **OpenGL 4.3+** renderer enabled by default. The OpenGL backend uses permissive open-source dependencies, runs at a locked **60 FPS** on modern NVIDIA, AMD, and Intel GPUs, and supports all built-in visual enhancements (up to 8x SSAA, Lanczos/FSR1 scaling, depth-based SSAO, Dual-Kawase HDR Bloom, ACES/Filmic tone mapping, and 2D HUD sharpening).

**ID:** Versi `1.0.0` menggunakan renderer **OpenGL 4.3+** secara bawaan. Backend OpenGL ini menjaga lisensi tetap bersih, berjalan stabil di **60 FPS** pada GPU modern NVIDIA/AMD/Intel, serta mendukung seluruh fitur grafis penuh (hingga 8x SSAA, filter Lanczos/FSR1, SSAO, HDR Bloom, tone mapping ACES/Filmic, dan penajaman HUD 2D).

---

## 📦 Why Vulkan Is Not Bundled in v1.0.0 / Mengapa Vulkan Belum Disertakan di v1.0.0

- **Licensing Separation / Pemisahan Lisensi:** Keeping the `v1.0.0` portable release focused on the OpenGL backend ensures clean, minimal open-source licensing for the core launcher and wrapper package.
- **Planned Add-On (v1.1) / Add-On Opsional (v1.1):** Support for a separate optional external Vulkan add-on package is planned for `v1.1` under its own independent open-source license, completely separate from the MIT-licensed launcher and wrapper.

---

## 💻 Using v1.0.0 Today / Menggunakan v1.0.0 Saat Ini

- Leave **GPU Backend** set to **OpenGL** (default).
- If you experience low FPS on integrated or older GPUs, set **Upscale** to `2x`, set **Draw Distance** to `Normal`, and disable **SSAO** and **HDR Bloom** in the `F1` menu.
- For hardware requirements and troubleshooting, see [INSTALL.md](INSTALL.md) and [KNOWN_ISSUES.md](KNOWN_ISSUES.md).

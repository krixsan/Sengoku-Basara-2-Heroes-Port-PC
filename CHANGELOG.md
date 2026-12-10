# 📜 Changelog / Catatan Rilis

All notable changes to **Basara2-NativePort** are documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

*(Seluruh perubahan penting pada **Basara2-NativePort** dicatat pada dokumen ini.)*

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

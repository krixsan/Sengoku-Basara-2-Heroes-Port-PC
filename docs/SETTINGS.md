# ⚙️ Settings Reference / Referensi Pengaturan

All settings below can be changed through **`Basara2_Launcher.exe`**, **RecompLauncher**, inside the live **`F1`** in-game menu, or in `basara2.ini`.

*(Seluruh pengaturan di bawah dapat diubah lewat **`Basara2_Launcher.exe`**, **RecompLauncher**, menu **`F1`** langsung di dalam game, maupun file `basara2.ini`.)*

---

## 🖼️ Graphics / Grafis

| Setting / Nama | Values / Nilai | Description / Deskripsi | Default |
|---|---|---|---|
| **GPU Backend** | `OpenGL` *(Vulkan via optional add-on later)* | Default OpenGL 4.3+ rendering API with full Post-FX; see [VULKAN-OPTIONAL.md](VULKAN-OPTIONAL.md) | `OpenGL` |
| **Upscale (Internal Resolution)** | `1x` – `8x` | Internal 3D render scale (`4x` crisp 1440p+; `6x–8x` SSAA for high-end GPUs) | `2x` |
| **Aspect Ratio** | `4:3`, `16:9`, `21:9`, `Fill` | Screen aspect mode (`16:9` & `21:9` widen 3D view) | `16:9` |
| **True 3D Widescreen (Hor+)** | `On` / `Off` | Expands horizontal 3D field of view without stretching characters | `On` |
| **Keep 2D HUD 4:3** | `On` / `Off` | Centers 2D portraits, text, and minimap inside a clean 4:3 safe zone | `On` |
| **Fullscreen** | `On` / `Off` | Borderless fullscreen display mode (toggle anytime with `F11` / `Alt+Enter`) | `On` |
| **VSync** | `On` / `Off` | Locks frame pacing to 60 Hz display sync to prevent tearing | `On` |
| **Present Filter** | `Bilinear`, `Lanczos`, `FSR1` | Screen presentation scaling filter (`FSR1` gives crisp edges) | `Lanczos` |
| **2D HUD Upscale** | `Off`, `Super-xBR` | Real-time edge-directed sharpening for 2D sprites and HUD fonts | `Off` |
| **3D Mipmaps** | `On` / `Off` | Automatic mipmapping & trilinear filtering to reduce distant texture shimmer | `On` |
| **Anisotropic Filtering** | `Off`, `2x`, `4x`, `8x`, `16x` | Improves ground and armor texture sharpness at oblique camera angles | `8x` |
| **Draw Distance** | `Normal`, `Extended (1.25x)`, `Far (1.5x)` | Extends enemy squad and stage prop visibility distance | `Normal` |
| **Disable Motion Blur** | `On` / `Off` | Removes PS2 frame ghosting and radial blur for sharper motion clarity | `Off` |

---

## 🎨 Post-FX / Efek Visual

| Setting / Nama | Values / Nilai | Description / Deskripsi | Default |
|---|---|---|---|
| **SSAO** | `Off`, `Low`, `High` | Screen-space contact shadows around armor, feet, and architecture (3D scene only) | `Off` |
| **HDR Bloom** | `On` / `Off` | Smooth glow around lightning, fire, and Basara Arts (3D scene only) | `Off` |
| **Tone Mapping** | `Off`, `ACES`, `Filmic` | Cinematic highlight compression to prevent bright effects from washing out | `Off` |
| **Color Preset** | `Default`, `Contrast`, `CRT`, `Classic` | Quick visual mood filter (`CRT` adds subtle scanlines) | `Default` |
| **FXAA** | `On` / `Off` | Fast post-process edge smoothing | `Off` |
| **CAS Sharpening** | `0.00` – `1.00` | Contrast Adaptive Sharpening intensity | `0.25` |
| **ShadeBoost** | `On` / `Off` | Enables custom Brightness, Contrast, Saturation, and Gamma sliders (`50` neutral) | `Off` |

---

## 🔊 Audio

| Setting / Nama | Values / Nilai | Description / Deskripsi | Default |
|---|---|---|---|
| **Master Volume** | `0%` – `100%` | Overall output volume | `100%` |
| **BGM Volume** | `0%` – `100%` | Background music volume slider | `100%` |
| **SFX Volume** | `0%` – `100%` | Sound effects and voice line volume slider | `100%` |

---

## 🎮 Controls / Kontrol

| Setting / Nama | Values / Nilai | Description / Deskripsi | Default |
|---|---|---|---|
| **Rumble (Vibration)** | `On` / `Off` | Enables XInput controller vibration on hits and attacks | `On` |
| **Mouse Look** | `On` / `Off` | Maps mouse movement to camera control | `Off` |
| **Mouse Sensitivity** | `0.10` – `3.00` | Camera rotation speed multiplier for Mouse Look *(plus Invert Y toggle)* | `1.00` |
| **Stick Deadzone / Scale** | `0.00–0.40` / `0.50–2.00` | Analog stick center deadzone and sensitivity multiplier | `0.08` / `1.00` |
| **P2 Uses First Gamepad** | `On` / `Off` | Lets you play Player 1 on Keyboard/Mouse while Player 2 uses Gamepad #1 | `Off` |

---

## 🌐 Language & Localization / Bahasa & Terjemahan

| Setting / Nama | Values / Nilai | Description / Deskripsi | Default |
|---|---|---|---|
| **In-Game Text Language** | `Original JP`, `English`, `Bahasa Indonesia` | Translates in-game menus, Basara Shop, equipment, Conquest, and battle dialogues | `Bahasa Indonesia` / `English` *(RecompLauncher)* |
| **UI / F1 Menu Language** | `English`, `Bahasa Indonesia` | Language for Launcher and `F1` overlay controls | `Bahasa Indonesia` / `English` *(RecompLauncher)* |
| **Subtitle Language** | `Off`, `EN` (English), `ID` (Indonesian) | Shows live stage intro and battle voice subtitles from `translations/` | `Off` / `EN` *(RecompLauncher)* |
| **Mods Enabled** | `On` / `Off` | Loads active texture/data packs from the `mods/` folder | `On` |
| **Load Replacement Textures** | `On` / `Off` | Activates localized 2D UI packs (`english_ui`, `indonesia_ui`) and custom PNG replacements | `Off` / `On` *(RecompLauncher)* |

---

## 🛠️ Advanced / Lanjutan

| Setting / Nama | Values / Nilai | Description / Deskripsi | Default |
|---|---|---|---|
| **Pause While Menu Open** | `On` / `Off` | Pauses gameplay simulation and audio when `F1` menu is open | `On` |
| **Discord Rich Presence** | `On` / `Off` | Displays active character and stage in Discord status | `Off` |
| **Half-Pixel Bloom Offset** | `On` / `Off` | Aligns upscaled post-effects to keep bright bloom centered cleanly | `On` |

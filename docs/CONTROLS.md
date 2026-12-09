# 🎮 Controls & Remapping / Kontrol & Remapping

All controls can be customized freely for keyboard, mouse, and gamepads without editing code.

*(Seluruh tombol kontrol dapat diatur ulang secara bebas untuk keyboard, mouse, maupun gamepad.)*

---

## ⌨️ Keyboard Default / Default Keyboard

| In-Game Action / Aksi | PS2 Equivalent | Primary Key | Secondary Key |
|---|---|---|---|
| **D-Pad Up / Down / Left / Right** | D-Pad | `Arrow Keys` | `W` / `S` / `A` / `D` |
| **Move (Left Stick)** | Left Analog | `W` / `S` / `A` / `D` | — |
| **Camera (Right Stick)** | Right Analog | `I` / `K` / `J` / `L` | Mouse *(when Mouse Look is On)* |
| **Normal Attack** | Square (`□`) | `Z` | `Numpad 0` |
| **Special Art / Skill** | Triangle (`△`) | `V` | `Numpad 1` |
| **Jump / Confirm** | Cross (`✕`) | `X` | `Space` |
| **Basara Art / Cancel** | Circle (`○`) | `C` | `Esc` |
| **Guard / Center Camera** | `L1` | `Q` | — |
| **Unique Skill / Dash** | `R1` | `E` | — |
| **Sengoku Drive** | `L2` | `Left Shift` | — |
| **Evade / Taunt** | `R2` | `Right Shift` | — |
| **Pause** | `Start` | `Enter` | — |
| **Tactical Map** | `Select` | `Tab` | — |

---

## 🎮 Gamepad Default / Default Gamepad

| In-Game Action / Aksi | XInput Button (Xbox Layout) | PS2 Equivalent |
|---|---|---|
| **Move** | Left Stick | Left Analog |
| **Camera** | Right Stick | Right Analog |
| **Menu Navigation** | D-Pad | D-Pad |
| **Normal Attack** | `X` | Square (`□`) |
| **Special Art / Skill** | `Y` | Triangle (`△`) |
| **Jump / Confirm** | `A` | Cross (`✕`) |
| **Basara Art / Cancel** | `B` | Circle (`○`) |
| **Guard / Center Camera** | `LB` (Left Bumper) | `L1` |
| **Unique Skill / Dash** | `RB` (Right Bumper) | `R1` |
| **Sengoku Drive** | `LT` (Left Trigger) | `L2` |
| **Evade / Taunt** | `RT` (Right Trigger) | `R2` |
| **Pause** | `Menu` / `Start` | `Start` |
| **Tactical Map** | `View` / `Back` | `Select` |
| **Left / Right Stick Click** | `LS` / `RS` | `L3` / `R3` |

> 💡 Community controller database (`resources/game_controller_db.txt`) is loaded automatically on startup to support many non-XInput gamepads.

---

## 🖱️ Mouse Look (`WASD + Mouse`)

**EN:** Enable **Mouse Look** in the Launcher (**Controls** tab) or press the **`WASD + Mouse`** quick preset button. When enabled:
- Mouse movement smoothly rotates the camera (Right Stick).
- Default preset binds `Left Click` = Normal Attack, `Right Click` = Special Art, `Space` = Jump, `Left Shift` = Dash, `Q` / `Mouse 4` = Guard, `E` = Basara Art.
- You can adjust **Mouse Sensitivity** (`0.10–3.00`) and **Invert Y**, and the cursor automatically releases whenever you open the `F1` menu or alt-tab.

**ID:** Aktifkan **Mouse Look** di tab **Controls** pada Launcher (atau klik preset cepat **`WASD + Mouse`**). Pergerakan mouse mengendalikan kamera secara halus, klik mouse dapat dipakai untuk menyerang, dan kursor otomatis lepas saat kamu membuka menu `F1` atau Alt-Tab.

---

## ⚙️ Settings Panel / Panel Pengaturan In-Game

- **Keyboard:** Press **`F1`** at any time during gameplay.
- **Gamepad:** Press **`Select + Start`** together.

*(Tekan **`F1`** di keyboard atau **`Select + Start`** bersamaan di gamepad untuk membuka panel pengaturan langsung di dalam game.)*

---

## 🔧 How to Remap / Cara Mengatur Ulang Tombol

1. **Launcher UI (Recommended):** Open `Basara2_Launcher.exe` → **Controls** tab → click any action slot and press your desired keyboard key, mouse button (`Mouse1–5` / `Wheel`), or gamepad button.
2. **In-Game:** Press **`F1`** → **Controls** tab.
3. **Manual `controls.ini` Edit:** You can also edit `controls.ini` directly in any text editor. Format example:

```ini
square = 90, 320, 8
cross = 88, 32, 7
mouse_camera = 1
```

*(Kamu dapat mengatur ulang tombol langsung dari tab **Controls** di Launcher atau menu `F1`, maupun mengedit `controls.ini` secara manual sesuai contoh di atas.)*

---

## ♿ Hold-to-Mash Accessibility / Fitur Hold-to-Mash

**EN:** Designed to reduce repetitive strain and improve accessibility during rapid combo strings or clashes:
- Enable **Hold-to-Mash** in the Launcher or `F1` **Controls** tab.
- Select which face buttons trigger rapid repeat (`Square`, `Triangle`, `Cross`, `Circle`).
- Customize **Mash Speed (`8–20 Hz`)** and **Hold Delay (`50–400 ms`)** so short taps remain single presses while holding triggers auto-repeat.

**ID:** Dirancang agar jari tidak cepat lelah saat kombo panjang atau adu pedang: aktifkan **Hold-to-Mash** di Launcher / menu `F1`, pilih tombol aksi (`Kotak`, `Segitiga`, `Silang`, `Lingkaran`), lalu atur kecepatan (`8–20 Hz`) dan jeda tahan (`50–400 ms`).

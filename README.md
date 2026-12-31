# Be Passenger — Native PengVIn Mod & ViceHook/VISE Plugin (`1.0.2.1`)

Board **any nearby vehicle as a passenger** in single-player story mode (title build `1.0.2.1`) with the real door-opening animation.

Built from a single shared C++20 core for two targets:
- **PengVIn Native Linux (`.so` ABI v1)**: native integration in the PengVIn Launcher with live settings and rebindable hotkeys in **Pause → Settings → PengVIn → Mods**.
- **ViceHook / VISE Windows (`.asi`)**: compatible with ViceHook and VISE (via the ViceHook compatibility bridge), configured through `BePassenger.ini`.

---

## Features

- **Any Vehicle**: parked cars, occupied NPC traffic, motorcycles, emergency vehicles, boats, helicopters, and planes — on locked parked front passenger doors, pulses native Enter so the title tries the handle and displays its built-in **Lockpick / Key Cloner / Smash Window** prompt while keeping you in the passenger seat.
- **Friendly Vehicle NPCs**: configurable NPC behavior (*Friendly — Reacts to World* keeps occupants reliably calm while you ride peacefully and immediately restores their full AI if police, gunshots, explosions, weapon aiming, or crashes happen; *Ignore Everything*; or *Off*).
- **Nearest Free Passenger Seat**: picks the closest free passenger seat based on which side and door you are standing next to (front passenger, rear-left, rear-right, or extra seats on vans/buses), with options for *Front First* or *Rear First*.
- **Cancel Anytime**: move the left stick (or WASD/ZQSD/B/Space) to cancel boarding immediately — and automatically aborts if the vehicle drives away (never teleports you into a fleeing car).
- **Menu & Phone Safe**: automatically pauses when the Pause Menu, Map, Settings, Shop Menu, Cutscenes, or Phone are open (with an optional 0.3s controller hold mode that respects custom rebinds).
- **Stay in Passenger Seat**: prevents automatically shuffling across to the driver seat in empty vehicles (toggleable live).
- **Adaptive Boarding Speed**: walks to close stationary vehicles and runs to farther or moving vehicles (with *Walk*, *Run*, and *Instant Warp* options).

---

## Default Controls

| Platform | Default Control | Notes |
| :--- | :--- | :--- |
| **Keyboard** | **`G`** (single press) | Rebindable in **Settings → PengVIn → Mods** or `BePassenger.ini`. May overlap with mods that bind `G` on foot in specific contexts (e.g. Real Florida Overhaul, Real Garages VI, Game DeVIce, Brutal Combat). |
| **Controller (Xbox / PlayStation)** | **`D-Pad Left`** (single press) | Rebindable directly in **Pause → Settings → PengVIn → Mods → Controller Hotkeys** (optional 0.3s hold mode available). May overlap with mods that bind `D-Pad Left` on foot (e.g. ViceNet double-tap, Ofhorse, Better Crims, Non-Lethal Rounds weapon wheel). |

---

## Installation

### 1. PengVIn (Native Linux)

#### Option A — PengVIn Mod Browser (1-Click Install & Updates)

1. Open **PengVIn Launcher → Mods → Browse → Sources**.
2. Paste this source link and click **Add**:

   ```text
   git.gtahub.st/AxelF/be-passenger
   ```

3. Select **Be Passenger** and click **Install**, then enable it in **Mods**.

#### Option B — Manual Install

1. Download `be-passenger-1.0.9-pengvin-linux-x86_64.zip` from the [latest release](https://git.gtahub.st/AxelF/be-passenger/releases/tag/v1.0.9).
2. Extract the `be-passenger/` folder into your PengVIn mods directory (typically `~/.local/share/PengVIn/mods/` or `[title] mods` in `~/.config/PengVIn/config.toml`).
   The folder contains:
   - `mod.toml`
   - `libbe_passenger.so`
   - `icon.svg`
   - `README.md`
   - `LICENSE`
3. Open **PengVIn Launcher → Mods** and enable **Be Passenger**.
4. In-game, open **Pause → Settings → PengVIn → Mods** to rebind hotkeys or tweak settings live.

### 2. ViceHook / VISE (Windows)

1. Download `be-passenger-1.0.9-vicehook-windows.zip` from the [latest release](https://git.gtahub.st/AxelF/be-passenger/releases/tag/v1.0.9).
2. Copy `BePassenger.asi` and `BePassenger.ini` into:
   - **ViceHook**: your `mods/` folder next to `ViceHook.dll`.
   - **VISE**: your `plugins/` folder (with VISE's `ViceHook.dll` compatibility bridge).
3. Edit `BePassenger.ini` to customize `keyboard_key`, `gamepad_mode` (`dpad_left`, `hold_y`, `lb_y`, `disabled`), `controller_hold`, `hold_ms`, `seat_mode`, `npc_calm_mode`, `max_distance`, `enter_speed`, `prevent_shuffle`, or `show_toasts`.

---

## Building & Testing (Linux)

```bash
make all
make release
```

- `make pengvin` — builds `dist/pengvin/be-passenger/libbe_passenger.so` + manifest/icon/README/LICENSE
- `make vicehook` — cross-compiles standalone `dist/vicehook/BePassenger.asi` (via `x86_64-w64-mingw32-g++`) + `BePassenger.ini`
- `make test` — runs unit tests and a live `dlopen` ABI smoke test against `libbe_passenger.so`
- `make release` — builds release `.zip` archives and prints their SHA-256 checksums

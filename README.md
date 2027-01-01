# Be Passenger — Native PengVIn Mod & ViceHook/VISE Plugin (`1.0.2.1`)

Board a nearby vehicle as a passenger in single-player story mode (title build `1.0.2.1`). The mod normally uses the door-opening animation.

Be Passenger is maintained by [AxelF](https://git.gtahub.st/AxelF/be-passenger). Both editions share the same C++20 core.

- **PengVIn** integrates with the launcher. Change settings and hotkeys in **Pause → Settings → PengVIn → Mods**.
- **ViceHook and VISE** use the ViceHook plugin interface and read settings from `BePassenger.ini`.

---

## Features

- **Seat selection** — With *Nearest Free Seat*, approach from the driver's side to try rear left, then rear right before the front passenger seat. Approach from the right to try the closest row first. *Front Passenger First* and *Rear Seats First* override the default. The mod checks capacity, doors and seat markers to filter out cargo positions.
- **Animated boarding** — *Auto* walks to close stationary vehicles and runs to farther or moving vehicles. *Walk* and *Run* set a fixed pace. Only *Instant Warp* requests direct placement. Animated modes skip seats marked as warp-only except for the motorcycle case below.
- **Driver protection** — Boarding stops if the player starts targeting the driver. *Stay in passenger seat* guards against automatic seat changes and blocks the shuffle control while seated in front or on the pillion. The mod also protects a calm NPC driver against being pulled out. Exit, aim and fire controls remain available. If the title still puts you in control, the passenger session ends without moving either character.
- **Motorcycles** — Stand within 2.5 m of a stopped motorcycle with a free pillion seat. Some two-seat models mark that seat as warp-only. On verified build 1.0.2.1 the mod tries an animated mount if both seat checks confirm it is free. If the title declines the animation, the mod does not switch to *Instant Warp*. Single-seat bikes are excluded.
- **Full cars** — Free seats take priority. For a stopped two-seater, stand beside the passenger door and use *Auto*, *Walk* or *Run*. Your character tries to pull the front passenger out and take the seat in one action. Entry stops if the driver or another occupant becomes the target. With NPC calming enabled, the mod briefly discourages the displaced passenger from pulling you back out. It restores the original flags six seconds after boarding or earlier on cleanup or threat release. In larger full cars the mod asks the front passenger to exit, then waits up to six seconds for a vacancy. Both actions exclude mission passengers and players.
- **Locked doors** — On PengVIn, stand beside the front passenger door of a locked parked car to request the title’s **Lockpick / Key Cloner / Smash Window** prompt.
- **NPC reactions** — *Friendly* keeps occupants calm until a threat such as gunfire, aiming, an explosion, damage or a wanted level increase. *Ignore Everything* maintains calm until exit. *Off* leaves NPC behavior alone, including driver protection.
- **Cancellation** — Move the left stick or press WASD, ZQSD, B or Space to cancel an approach. If already moving when you trigger boarding, release the controls within 0.25 seconds to continue. The mod cancels the approach when the vehicle drives away or after seven seconds. Menus and phone use suppress new requests.

Some cargo vans report rear seats that cannot be reached. For the affected Speedo and Rumpo layouts, animated entry uses the front passenger door unless someone is already riding in the back. Unusual layouts may have fewer available seats. Use the title’s own boarding controls for public transit. Build-specific flags and the shuffle control guard require the host to report the exact title build timestamp.

---

## Default Controls

| Platform | Default Control | Notes |
| :--- | :--- | :--- |
| **Keyboard** | **`G`** (single press) | Rebindable in **Settings → PengVIn → Mods** or `BePassenger.ini`. May overlap with mods that bind `G` on foot in specific contexts (e.g. Real Florida Overhaul, Real Garages VI, Game DeVIce, Brutal Combat). |
| **Controller** | **`D-Pad Left`** (single press) | Rebindable directly in **Pause → Settings → PengVIn → Mods → Controller Hotkeys** (optional 0.3s hold mode available). May overlap with mods that bind `D-Pad Left` on foot (e.g. ViceNet double-tap, Ofhorse, Better Crims, Non-Lethal Rounds weapon wheel). |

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

1. Download `be-passenger-1.0.17-pengvin-linux-x86_64.zip` from the [latest release](https://git.gtahub.st/AxelF/be-passenger/releases/tag/v1.0.17).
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

1. Download `be-passenger-1.0.17-vicehook-windows.zip` from the [latest release](https://git.gtahub.st/AxelF/be-passenger/releases/tag/v1.0.17).
2. Copy `BePassenger.asi` and `BePassenger.ini` into:
   - **ViceHook**: your `mods/` folder next to `ViceHook.dll`.
   - **VISE**: your `plugins/` folder (with VISE's `ViceHook.dll` compatibility bridge).
3. Edit `BePassenger.ini` to customize `keyboard_key`, `gamepad_mode` (`dpad_left`, `hold_y`, `lb_y`, `disabled`), `controller_hold`, `hold_ms`, `seat_mode`, `npc_calm_mode`, `max_distance`, `enter_speed`, `prevent_shuffle`, or `show_toasts`.

---

## Troubleshooting

In PengVIn, check `mods/.pengvin/logs/be-passenger.log` for `Vehicle type=` after a boarding attempt. The entry includes the model ID, vehicle class, reported passenger and seat counts, effective limit, door mask, selected seat and decision. A negative door mask means the layout was unavailable or no door check was needed. Seat -2 means no seat was selected. A request can still be declined by the title.

On an occupied two-seater, look for `player removing front passenger`. This records the request. The `Occupied entry` log shows the time from the request until the title reports the player inside. `passengerTargetSeen=1` means the game identified the original passenger as the target during boarding. A zero means the mod did not observe a target. A later `Passenger seat confirmed` line verifies that you got in.

For a suspected takeover, check the following `Passenger` lines. They show elapsed time, the confirmed seat, whether the original driver is still present, shuffle input, whether the control was blocked, and jacking activity. Seat 0 is shared by the front passenger and pillion. A `driver seat confirmed` line requires both a matching seat index and a matching occupant. The log also reports a cleared player flag 51 before reapplying it.

## Building & Testing (Linux)

```bash
make all
make release
```

- `make pengvin` — builds `dist/pengvin/be-passenger/libbe_passenger.so` + manifest/icon/README/LICENSE
- `make vicehook` — cross-compiles standalone `dist/vicehook/BePassenger.asi` (via `x86_64-w64-mingw32-g++`) + `BePassenger.ini`
- `make test` — runs unit tests and a live `dlopen` ABI smoke test against `libbe_passenger.so`
- `make release` — builds release `.zip` archives and prints their SHA-256 checksums

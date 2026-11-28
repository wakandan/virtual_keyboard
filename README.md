# Mac keyboard

An ESP32-S3 that plugs into your MacBook as a USB keyboard and mouse, joins your
Tailscale network on its own, and serves a control page. From anywhere you can
wake the Mac from sleep, unlock it, type, press shortcuts and move the pointer.

```
phone / laptop ──Tailscale──▶ ESP32-S3 (Wi-Fi, own 100.x address, web page)
                                   │ USB (keyboard + mouse, remote wakeup)
                                   ▼
                               MacBook (asleep, lid open, on power)
```

The board stays online while the Mac sleeps because it has its own Wi-Fi and
Tailscale connection (via [MicroLink](https://github.com/CamM2325/microlink), an
unofficial Tailscale client for ESP32). Waking uses USB remote wakeup, the same
signal a real keyboard sends when you press a key.

## Tested

On a 16" MacBook Pro (M1 Max, macOS 15.7), lid open, on power:

- **Wake from sleep:** the Mac's power log shows
  `Wake from Deep Idle [CDNVA] : due to ATC1.USBWakeup/UserActivity Assertion`.
- **Typing:** an 88-character line with every shifted symbol and Return arrived
  exactly in TextEdit, then ⌘S and ⌘W worked.
- **Tailscale:** the board joins about 10 seconds after power-up. Page loads in
  about 90 ms from this Mac, and firmware updates (1.1 MB) work over the tunnel.

## Hardware

- ESP32-S3 with 8 MB PSRAM (N16R8 or N8R8). This build targets the N16R8 board here:
  16 MB flash, octal PSRAM, CH343 USB-to-serial chip.
- **USB / OTG port → MacBook.** This is the keyboard, and the Mac powers the board through it.
- **COM port → only while developing** (flashing, logs, test commands).
- Keep the MacBook's lid open. A closed MacBook only wakes from a keyboard in
  clamshell mode with an external display attached.

## Setup

1. **Toolchain.** ESP-IDF v5.3.6 lives in `~/esp/esp-idf-v5.3.6` (Python 3.12 env).
   `./vk` loads it for you; `source scripts/env.sh` puts `idf.py` in your shell.
2. **Settings.** Fill in `sdkconfig.credentials` (git-ignored):
   - Wi-Fi name and password. Must be 2.4 GHz.
   - A Tailscale auth key from <https://login.tailscale.com/admin/settings/keys>
     (Reusable off, Ephemeral off). It's only used the first time.
   - The page password (already generated), your Mac's Wi-Fi address for
     Wake-on-LAN, and the Screen Sharing link.
3. **Flash.** With the COM port plugged into the Mac: `./vk flash`, then `./vk monitor`
   to watch it join Wi-Fi and Tailscale (Ctrl+] quits).
4. **Plug the USB port into the Mac.** macOS may ask to allow the accessory (Allow)
   and open Keyboard Setup Assistant (pick ANSI if it asks, or just close it).
5. **Tailscale admin console.** Find `mac-keyboard` under Machines and choose
   **Disable key expiry**, so it doesn't drop off the tailnet after 180 days.
6. **Open the page** at `http://mac-keyboard/` over Tailscale, or
   `http://mac-keyboard.local/` on your home Wi-Fi, and sign in with the page
   password. On an iPhone, Share → Add to Home Screen makes it a full-screen remote.

After changing `sdkconfig.credentials`, run `./vk build` (or `./vk flash`). It
regenerates `sdkconfig` when the settings files change. If you run `idf.py`
directly, delete `sdkconfig` first or your edits won't apply.

### More than one board

Each extra board needs its own name and Tailscale auth key. Put them in
`sdkconfig.board2` (git-ignored); it overrides `sdkconfig.credentials`:

```sh
CONFIG_VK_DEVICE_NAME="mac-keyboard-2"
CONFIG_VK_TS_AUTH_KEY="tskey-auth-..."
```

Then put `BOARD=2` in front of any `./vk` command (`BOARD=2 ./vk ota`,
`BOARD=2 ./vk status`). It builds in `build-2/` and talks to that board's name.
Without `BOARD`, commands build for and talk to the first board, so don't point
them at another one: `ota` would give it the first board's name and settings.

## Using it

| On the page | What happens |
|---|---|
| **Wake** | Sends the USB wake signal, then nudges the pointer so the display turns on. |
| **Unlock** | Wakes the Mac, waits for the lock screen, types your password, presses return. The password is never stored. If the Mac is already awake it asks first, because the password would land in whatever is open. |
| **See screen** | Opens Screen Sharing (`vnc://…`) once the Mac is awake. |
| Text field | Everything you type goes to the Mac as you type it. A real keyboard passes keys straight through, including shortcuts. |
| Keys and shortcuts | Hold arrows and delete to repeat. Tap ⌃ ⌥ ⌘ ⇧ to latch them for the next key. |
| Trackpad | Drag to move, tap to click, two-finger tap to right-click, two-finger drag to scroll. Hold **click** while dragging to drag things. |
| Paste text to type | Types longer text, with a progress bar and Stop. |

### Daily wake

Every day at 06:00 (Asia/Ho_Chi_Minh) the board wakes the Mac, the same as pressing
**Wake**. It only wakes; it never unlocks. The board has no clock of its own, so it gets
the time from NTP over Wi-Fi after every power-up and wakes only once it has it.

Check it with `./vk logs` (`Clock set to …`, `Daily wake queued`) and `./vk status`
(`last_wake`). Change the time, zone or NTP server with `CONFIG_VK_WAKE_HOUR`,
`CONFIG_VK_WAKE_MINUTE`, `CONFIG_VK_TIMEZONE` and `CONFIG_VK_NTP_SERVER` in
`sdkconfig.credentials`, then `./vk ota`.

From this Mac's terminal (over Tailscale):

```sh
./vk status
./vk wake
./vk type "hello"
./vk key cmd+space
./vk logs
./vk ota          # build and update the board over the network
```

### API

Every endpoint takes `Authorization: Bearer <page password>`. That also works
from an iOS Shortcut ("Get contents of URL", method POST) for a one-tap Wake button.

| Method | Path | Body | Does |
|---|---|---|---|
| GET | `/api/status` | | Mac state, typing progress, Wi-Fi, Tailscale |
| POST | `/api/wake` | optional: seconds to wait first (1–120) | Wake the Mac |
| POST | `/api/unlock` | `{"password": "...", "force": false}` | Wake, type password, return |
| POST | `/api/type` | text (up to 16 KB) | Type text |
| POST | `/api/key` | `cmd+space`, `ctrl+cmd+q`, `return`, `f5` ... | Press a shortcut |
| POST | `/api/stop` | | Stop typing and release all keys |
| POST | `/api/wol` | | Send Wake-on-LAN to the Mac |
| GET | `/api/logs` | | Recent log |
| POST | `/api/ota` | firmware `.bin` | Update firmware |
| POST | `/api/reboot` | | Restart the board |

## Updating the firmware

- Over the network: `./vk ota`, or Board details → Update firmware with
  `build/mac_keyboard.bin`.
- Over USB: `./vk flash` with the COM port plugged in.

New firmware has to get online within 3 minutes of booting. If it doesn't, the
board rolls back to the previous version.

## Security

Anyone who can use this page can type on your Mac, so:

- It's only reachable from your tailnet and your home network. Once Tailscale
  works, add `CONFIG_VK_ALLOW_LAN=n` to `sdkconfig.credentials` and rebuild to
  make it Tailscale-only.
- Every action needs the page password. Browser sessions use an HttpOnly,
  SameSite=Strict cookie plus an `X-VK` header, so other websites can't drive it.
- Wrong passwords are rate-limited to one attempt per second.
- The unlock password is typed once and wiped from memory. It is never logged or saved.
- The Tailscale auth key is compiled into the firmware. Use a one-off key, so a
  stolen board can't add new devices with it.
- The COM port accepts test commands (`status`, `wake`, `type …`, `key …`).
  Leave it unplugged in daily use, or set `CONFIG_VK_SERIAL_COMMANDS=n`.

## Limits

- **Typing is US-layout ASCII.** Set the Mac's input source to ABC or U.S. With
  a Vietnamese Telex input source active, typed Telex sequences still turn into
  Vietnamese on the Mac.
- **The board can't see the screen.** Once the Mac is awake, Screen Sharing over
  Tailscale shows it at full quality. To see screens before macOS loads (for
  example FileVault after a restart), use a camera board such as the XIAO
  ESP32S3 Sense pointed at the screen, or an HDMI IP-KVM (GL.iNet Comet, JetKVM).
- After a Mac restart with FileVault on, the board should still be able to type
  the FileVault password at the pre-boot screen (wired USB keyboards work there,
  and the board has its own network connection). Not tested yet.
- MicroLink is IPv4-only. If `http://mac-keyboard/` doesn't load, use its
  `100.x.y.z` address (shown in Board details and the log).
- Right after the board restarts, the first connection from a device can take
  5–15 seconds while Tailscale sets up a fresh tunnel to it.
- Traffic that can't go direct is relayed through Tailscale's Singapore relay
  (`CONFIG_ML_DERP_REGION=3` in `sdkconfig.defaults`). Pick the region nearest you.
- If the board loses power during very long sleeps, turn off deep standby on
  power: `sudo pmset -c standby 0`.
- The daily wake needs the clock, and the clock needs Wi-Fi: after a power-up the
  board waits for NTP, a few seconds after Wi-Fi is up. It wakes only inside the wake
  minute, so if a reboot or update leaves the clock unset until after 06:00:59, that
  day's wake is skipped. If the Mac is already awake at 06:00 it just gets the Wake
  button's pointer nudge.

## Troubleshooting

| Symptom | Fix |
|---|---|
| Log says "Network not found" | Check the Wi-Fi name, and that it's a 2.4 GHz network. |
| Log says "Wi-Fi password rejected" | Fix the password in `sdkconfig.credentials`, rebuild. |
| Page says "Not plugged into your Mac" | Use the board's USB/OTG port, not COM. |
| Mac doesn't wake | Check Board details → Remote wake. Keep the lid open. Try Send Wake-on-LAN. |
| Wrong characters typed | Switch the Mac's input source to ABC/U.S.; pick ANSI in Keyboard Setup Assistant. |
| Stuck on "registering" | The auth key is used up or expired; make a new one, rebuild, flash. |
| Update says the board is checking its new firmware | Wait a minute after the last update, then try again. |
| Mac didn't wake at the daily time | `./vk logs`. No `Clock set to` line: NTP never answered, so check Wi-Fi or set another `CONFIG_VK_NTP_SERVER`. `Daily wake queued` followed by `Wake failed`: the wake itself failed, see the rows above. |

## Code

| Path | What |
|---|---|
| `main/usb_hid.c` | USB descriptors (keyboard + mouse, remote wakeup), wake signalling |
| `main/typer.c` | One ordered queue for typing, keys, mouse and wake |
| `main/keys.c` | ASCII → key codes, shortcut parsing (`cmd+shift+4`) |
| `main/web.c` | Page, API, live control WebSocket, firmware updates |
| `main/net.c` | Wi-Fi, `mac-keyboard.local`, Wake-on-LAN |
| `main/tailnet.c` | Tailscale via MicroLink |
| `main/serial_cmd.c` | COM port test commands |
| `main/schedule.c`, `main/schedule_due.h` | Daily wake: NTP clock, and the once-a-day decision (pure libc, tested on the Mac without a board by `test/host/test_schedule_due.c`) |
| `main/www/index.html` | The control page (gzipped into the firmware at build time) |
| `components/microlink`, `components/wireguard_lwip` | Vendored MicroLink (MIT) and its WireGuard port (BSD-3), with local fixes listed in `components/microlink/UPSTREAM.md` |

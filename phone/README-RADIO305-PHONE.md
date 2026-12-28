# Radio 305 Phone PoC

Experimental in-game phone Spotify UI for GTA VI on PS5 (`PPSA01547` / `PPSA38500`, game `01.003.001`, firmware 14.40–14.42 with kstuff).

Built on the MIT-licensed [OpenLeonidaMenu](https://github.com/jamesst20/OpenLeonidaMenu) base (upstream commit `c53ed3526d9726524ee606b8bbf3da4e702342ba`) by James St-Pierre. The phone-screen idea follows [gabeparra/gta6-phone-menu](https://github.com/gabeparra/gta6-phone-menu) and the Spotify UI is inspired by [LimPack1/Spotify-app-mod-GTVI](https://github.com/LimPack1/Spotify-app-mod-GTVI) (MIT).

## Status

Proof of concept, not yet tested on hardware.

- Detects the phone screen GFx movie by asset path `,1379793,`.
- Renders a 512 x 1024 Spotify panel into that movie's root while the phone is open.
- The payload's loader process connects to the local Soloist WebSocket API at `127.0.0.1:9090` and publishes live Spotify state (track, artist, album, play/pause/idle, Connect active, login and device name) through the shared block.
- Controller while the phone is open:
  - D-pad Left / Right: previous / next track
  - Triangle: play / pause
  - Square: connect / disconnect the Spotify Connect device
  - Circle: passed through to the game (back / close phone)
- Uses only data/vtable hooks (`acquire_slot`, `pad_slot`, `script_slot`, `image_slot`, `sound_slot`); it does not read or write execute-only `.text` pages, so it works with the hidden-code path OpenLeonida uses on firmware 14.40–14.42.

## Build

The payload is built by `.github/workflows/build-phone.yml` with the PS5 Payload SDK v0.50 and LLVM 18:

```
cd phone
make payload
```

The output is `phone/build/radio305-phone.elf`.

## Install and logs

Upload `radio305-phone.elf` as a local payload in Payload Manager and launch it while GTA VI is in story mode (or use any ELF loader on port 9021). Logs and settings are under `/data/radio305-phone/` (`loader.log`).

Expected log markers:

- `[ol] hooks: script, controller, render, image and sound in place`
- `[ol] gfx phone movie ready`
- `[ol] gfx phone ui ready`
- `phone: connected to Soloist`
- `phone: now playing: <artist> - <track>`

## Known warnings

- This is an overlay that replaces the whole phone screen while the phone is open; it does not yet add a home-screen tile alongside the stock apps.
- It requires Soloist to be running (Radio 305 already provides it). If Soloist is unavailable the phone screen still renders with "Connecting to Soloist...".
- Like any GFx injection it can crash the game if the phone movie layout differs; back up saves and test on story mode only.

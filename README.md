# PS Remote Play for VIDAA

Version 0.2.9 uses [Chiaki-ng Core](https://github.com/chiaki-ng/chiaki-ng-core). The maintained release is `tv.kraster.hotaru` (AppId 99010404) on `vidaa-platform`. The separate Beta has been retired. On startup, the app imports an existing PS5 pairing from its own private storage. Former Beta users need to pair again if they only registered the console in Beta. Saving settings writes a new format that 0.1.10 cannot read.

An independent, experimental PS5 and PS4 Remote Play client for Hisense VIDAA TVs. Local play is the default. Internet play requires a PSN session for the paired account. The project is unaffiliated with Sony Interactive Entertainment and Hisense.

[Инструкция на русском](vidaa/README.md) · [Build guide](#build) · [Hotaru updates](vidaa/UPSTREAM.md)

![PS Remote Play home screen rendered by the VIDAA client](vidaa/screenshots/home-en-720.png)

## What works in the development build

- Discover a console on the LAN or enter its local IPv4 address.
- Start with your PSN online ID. Type on the TV or scan **Use phone keyboard (QR)** on the same home network, then confirm the name on the TV. **Find** sends just the name to FlipScreen for public account lookup.
- For private profiles or lookup outages, select **Sign in to PSN (QR)** and approve the code on Sony's site. The TV stores the PSN session even if you cancel pairing. Sign out on the TV to remove saved sessions. **Numeric Account ID** skips both online services.
- Finish pairing with the separate eight-digit Remote Play code shown by the PS5.
- Navigate English or Russian menus with the TV remote at 720p or 1080p. Use **Settings → Profiles** for TV names, PSN details and pairing a saved profile to another console by code. **Settings → Consoles** manages names, addresses and new consoles. With several consoles, choose the console first, then a player. Press Right on a player to edit their profile.
- Save the console and language between launches. Select **Forget console** before uninstalling to clear the local pairing.
- Select **Play** to follow a paired PS5 across local address changes and wake it from rest. **Change IP address** lets you verify a new address without repeating registration.
- Choose H.264, H.265 or H.265 HDR at 360p to 1080p, 30 or 60 fps, with a target of 2 to 50 Mbps and optional smoothing. Both H.265 modes require the hardware decoder. H.264 also has a software fallback capped at 540p30.
- Open the in-game menu with **Back** or **Share + Options**. View incoming stream statistics, adjust smoothing live (including Auto), toggle vibration or the touchpad, reconnect, or request rest mode. Saving an unchanged profile keeps the current session.
- Chiaki-ng Core manages the network buffer. Enable [LAN telemetry](vidaa/TELEMETRY.md) before connecting to compare incoming UDP traffic, socket reads, frame assembly and decoder submissions. Kernel timestamps and socket drop counts depend on TV support.
- Decode Opus audio, manage up to four controller seats and show live statistics in a corner during play. Touch, motion, battery and rumble depend on the interfaces exposed by the TV. The TV remote remains available.
- Open **Diagnostics (QR)** for an offline report. Press OK to show a separate link to a prefilled GitHub issue. Opening the link sends the report to GitHub. Posting is manual.

TV testing confirmed discovery and remote number keys in 0.1.4, pairing in 0.1.5 and hardware playback and Bluetooth DualSense input in 0.1.6. Version 0.1.7 delivered hardware 720p60 with LAN diagnostics. Version 0.1.9 TV tests confirmed hardware HEVC and HDR-coded Main10 input. Version 0.1.10 preserves the session under system overlays, adds automatic smoothing, more detailed diagnostics and experimental DualSense trigger and haptic output. Panel HDR and the new feedback paths still require device verification. The screenshot comes from the software renderer. Local packaging produces an unsigned IPK.

## Build

Use the `vidaa-platform` branch. The [build instructions](vidaa/README.md#сборка) list the Linux tools, the Core submodule and packaging requirements. From a prepared checkout on Ubuntu or WSL, run

```sh
python3 -B vidaa/hotaru.py check
bash vidaa/deps.sh
QEMU_ARM=qemu-arm-static bash vidaa/core-build.sh
bash vidaa/build.sh
QEMU_ARM=qemu-arm-static bash vidaa/test.sh
QEMU_ARM=qemu-arm-static bash vidaa/core-test.sh
python3 -B vidaa/package.py
```

The [VIDAA sources](vidaa/) and [application metadata](vidaa/app.json) are separate from the LG build. The VIDAA package is `tv.kraster.hotaru`.

## Upstream and licensing

This port builds on [Hotaru for webOS](https://github.com/renjfk/hotaru-webos) and [Chiaki-ng Core](https://github.com/chiaki-ng/chiaki-ng-core). Hotaru's media queues run through a small POSIX adapter. The VIDAA frontend, device integration and packaging live in this repository.

See the [original webOS documentation](README.webos.md), [license](LICENSE) and [third-party notices](vidaa/THIRD_PARTY_NOTICES.md). Contributors and coding agents should follow the [VIDAA update guide](vidaa/UPSTREAM.md).

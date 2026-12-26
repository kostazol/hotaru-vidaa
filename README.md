# PS Remote Play for VIDAA

An independent, experimental PS5 Remote Play client for Hisense VIDAA TVs. The TV connects directly to one PS5 on the same local network. The project is unaffiliated with Sony Interactive Entertainment and Hisense.

[Инструкция на русском](vidaa/README.md) · [Build guide](#build) · [Hotaru updates](vidaa/UPSTREAM.md)

![PS Remote Play home screen rendered by the VIDAA client](vidaa/screenshots/home-en-720.png)

## What works in the development build

- Discover a console on the LAN or enter its local IPv4 address.
- Pair with a numeric account ID and the console's Remote Play code. No PSN password is stored.
- Navigate English or Russian menus with the TV remote at 720p or 1080p.
- Request a 720p60 H.264 SDR stream, decode Opus audio and send input from one gamepad.

The client has been tested with Linux fixtures and ARM emulation. The screenshot comes from the software renderer. Installation, pairing, playback and controller support still need verification on a TV. The development IPK is unsigned.

## Build

Use the `vidaa-platform` branch. The [build instructions](vidaa/README.md#сборка) list the Linux tools, submodules and packaging requirements. From a prepared checkout on Ubuntu or WSL, run

```sh
python3 -B vidaa/hotaru.py check
bash vidaa/deps.sh
bash vidaa/build.sh
QEMU_ARM=qemu-arm-static bash vidaa/test.sh
python3 -B vidaa/package.py
```

The [VIDAA sources](vidaa/) and [application metadata](vidaa/app.json) are separate from the LG build. The internal package name `tv.kraster.lanpad` and storage format are kept stable across the change of display name.

## Upstream and licensing

This port builds on [Hotaru for webOS](https://github.com/renjfk/hotaru-webos) and [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng). Hotaru's media queues run through a small POSIX adapter. The VIDAA frontend, device integration and packaging live in this repository.

See the [original webOS documentation](README.webos.md), [license](LICENSE) and [third-party notices](vidaa/THIRD_PARTY_NOTICES.md). Contributors and coding agents should follow the [VIDAA update guide](vidaa/UPSTREAM.md).

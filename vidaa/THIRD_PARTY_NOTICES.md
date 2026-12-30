# PS Remote Play for VIDAA

This client uses the threaded media queues, haptics converter and DualSense report writer from [Hotaru](https://github.com/renjfk/hotaru-webos) and the [Chiaki-ng Core](https://github.com/chiaki-ng/chiaki-ng-core) library at d15662dce2b301b822911422d3f6dec84da98232.
The low-battery policy is adapted from Hotaru #41 (a93e8c6). The trigger reports and CRC use Hotaru #33 (9968d42). The LAN account-ID fallback retains Hotaru's built-in OAuth configuration. Frame scheduling is implemented in the VIDAA port.
The new C++23 library ships as libhotaru-core.so with its source and runtime notices collected in core-notices.txt and packaged as licenses/chiaki-ng-core.txt. Its source is pinned by the chiaki-ng-core gitlink. Rebuild with vidaa/core-build.sh and vidaa/core-link.sh using the ARM32 compatibility patch under vidaa/patches/core.
Core supplies nanopb, Jerasure and GF-Complete. Their notices are included in chiaki-ng-core.txt.
The VIDAA frontend, controller drawing, launcher and packaging are specific to this port.
DualSense reports follow the Linux hid-playstation and SDL HIDAPI PS5
layouts and the public Bluetooth 0x32 haptic layout described by
[DualPlay](https://github.com/maicolloaiza10150/DualPlay) and SAxense.

The licenses directory contains the notices for the linked code and the embedded glyphs.

| Component | Notice |
| --- | --- |
| Chiaki-ng Core d15662d | chiaki-ng-core.txt |
| Hotaru | LICENSE |
| OpenSSL 3.5.10 | openssl.txt |
| libcurl 8.24.0 | curl.txt |
| FFmpeg 8.1.4, libavcodec and libavutil (LGPL 2.1 or later) | ffmpeg.txt |
| Project Nayuki QR Code generator (MIT) | qrcodegen.txt |
| json-c 0.17 | json-c.txt |
| Opus 1.4 | opus.txt |
| Boost headers 1.83 | boost.txt |
| DejaVu Sans | font-license.txt |

The software video path uses [FFmpeg source](https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz).
The decoder is built from unmodified sources. The public repository contains
the source for the rest of the application and scripts to rebuild and relink it
with a modified FFmpeg build. See vidaa/deps.lock, vidaa/deps.sh and vidaa/build.sh.

The unmodified Mozilla CA certificate bundle in ca.pem is available from
[curl, 2026-12-03](https://curl.se/ca/cacert-2026-12-03.pem)
under the [Mozilla Public License 2.0](https://www.mozilla.org/MPL/2.0/).
The application uses system libraries supplied by the device at runtime.
PlayStation and PS5 are trademarks of Sony Interactive Entertainment.
This VIDAA port is an independent project. Sony and Hisense have no affiliation with it.

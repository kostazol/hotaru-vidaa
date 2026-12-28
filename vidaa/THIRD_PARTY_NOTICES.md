# PS Remote Play for VIDAA

This client uses the threaded media queues, adaptive pacing reference and haptics converter from [Hotaru](https://github.com/renjfk/hotaru-webos)
and the [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) Remote Play library.
Their AGPLv3 terms with additional OpenSSL permissions are in LICENSE and licenses/chiaki-ng.txt.
The VIDAA frontend, controller drawing, launcher and packaging are specific to this port.
The build adapts chiaki-ng's timed thread join for Linux systems with glibc 2.28.
Local changes under vidaa/patches/chiaki cover optional display notifications,
CTRL errors, shutdown, PIN handling, packet and video loss accounting, audio
redundancy and cancellation of the connection probe. Apply them only to the
listed revision before compiling both the library and the client.
An optional AV observer measures arrival intervals before frame assembly.
DualSense reports follow the Linux hid-playstation and SDL HIDAPI PS5
layouts and the public Bluetooth 0x32 haptic layout described by
[DualPlay](https://github.com/maicolloaiza10150/DualPlay) and SAxense.

The licenses directory contains the notices for the linked code and the embedded glyphs.

| Component | Notice |
| --- | --- |
| chiaki-ng 43728af | chiaki-ng.txt |
| OpenSSL 3.5.10 | openssl.txt |
| libcurl 8.24.0 | curl.txt |
| FFmpeg 8.1.4, libavcodec and libavutil (LGPL 2.1 or later) | ffmpeg.txt |
| Project Nayuki QR Code generator (MIT) | qrcodegen.txt |
| json-c 0.17 | json-c.txt |
| Opus 1.4 | opus.txt |
| libevent 2.1.12 | libevent.txt |
| MiniUPnPc 2.2.7 | miniupnpc.txt |
| Jerasure and GF-Complete | jerasure.txt and gf-complete.txt |
| nanopb | nanopb.txt |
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

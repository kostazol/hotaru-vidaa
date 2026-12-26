# PS Remote Play for VIDAA

This client uses the threaded media queues from [Hotaru](https://github.com/renjfk/hotaru-webos)
and the [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) Remote Play library.
Their AGPLv3 terms with additional OpenSSL permissions are in LICENSE and licenses/chiaki-ng.txt.
The VIDAA frontend, controller drawing, launcher and packaging are specific to this port.
The build adapts chiaki-ng's timed thread join for Linux systems with glibc 2.28.

The licenses directory contains the notices for the linked code and the embedded glyphs.

| Component | Notice |
| --- | --- |
| chiaki-ng 43728af | chiaki-ng.txt |
| OpenSSL 3.2.1 | openssl.txt |
| libcurl | curl.txt |
| json-c 0.17 | json-c.txt |
| Opus 1.4 | opus.txt |
| libevent 2.1.12 | libevent.txt |
| MiniUPnPc 2.2.7 | miniupnpc.txt |
| Jerasure and GF-Complete | jerasure.txt and gf-complete.txt |
| nanopb | nanopb.txt |
| Boost headers 1.83 | boost.txt |
| DejaVu Sans | font-license.txt |

The application uses system libraries supplied by the device at runtime.
PlayStation and PS5 are trademarks of Sony Interactive Entertainment.
This VIDAA port is an independent project. Sony and Hisense have no affiliation with it.

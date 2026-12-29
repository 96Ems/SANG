# Vendored Ogg/Vorbis sources (Windows only)

Official Xiph.Org Foundation releases, downloaded from downloads.xiph.org and
pinned by SHA-256. Linux keeps its system libogg/libvorbis/libvorbisfile
(sang/platform/audio/package.blood linux Link); only the Windows Link compiles these sources
(see the windows Link c_sources), because the CI runner provides no system
vorbis headers.

| library | version | archive | SHA-256 |
| --- | --- | --- | --- |
| libogg | 1.3.6 | https://downloads.xiph.org/releases/ogg/libogg-1.3.6.tar.gz | 83e6704730683d004d20e21b8f7f55dcb3383cdf84c0daedf30bde175f774638 |
| libvorbis | 1.3.7 | https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.gz | 0e982409a9c3fc82ee06e08205b1355e5c6aa4c36bca58146ef399621b0ce5ab |

libogg is vendored whole (src/bitwise.c, src/framing.c + headers). libvorbis
vendors the library source set of the official lib/Makefile.am
(libvorbis_la_SOURCES + vorbisfile.c: mdct, smallft, block, envelope, window,
lsp, lpc, analysis, synthesis, psy, info, floor1, floor0, res0, mapping0,
registry, codebook, sharedbook, lookup, bitrate, vorbisfile) with the headers
they include; psytune.c, tone.c and barkmel.c are not part of that set and are
not vendored. block.c carries both the decoder and the encoder entry points,
so the encoder-side files (analysis, psy, lpc, bitrate) are required at link
time even though sang only decodes.

The upstream AUTHORS files are not vendored: they list contributor email
addresses, which the public-repository hygiene control refuses; the copyright
notices required by the licenses are retained in libogg/COPYING and
libvorbis/COPYING.

Licenses: BSD-style Xiph.Org Foundation licenses, see libogg/COPYING and
libvorbis/COPYING, and the full texts in vendor/NOTICE.md at the repository
root.

# Third-party sources vendored in package sang

## stb_image.h (v2.34)

- Source: https://github.com/nothings/stb (file stb_image.h)
- Pinned commit: 21866938dc8288aec83f31bb02e655a0d3847cd7
- SHA-256 of the vendored file: dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020
- License: dual public domain (Unlicense) / MIT. The full license text is
  embedded in stb_image.h itself (LICENSE section at the top and the
  ALTERNATIVE A / ALTERNATIVE B texts at the bottom). Used here under the
  public-domain option; the MIT text is kept for reference.
- Why: Windows has no system libpng/libjpeg. gpu_textures.c decodes PNG and
  JPEG with stb_image on _WIN32 only (only the PNG and JPEG decoders are
  compiled in via STBI_NO_* for the other formats); Linux keeps
  libpng/libjpeg. The need is decode-only: no encoder is used.
- Upgrade: re-pin the commit, re-check the SHA-256, re-run the gate and the
  Windows CI. Byte-parity of the decoded output with the libpng/libjpeg
  reference is checked by the texture test lot, not assumed here.

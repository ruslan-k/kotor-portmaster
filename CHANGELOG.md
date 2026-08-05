# Changelog

## 1.0.0 (draft — not yet released)

First universal release.

- ARMv7 so-loader for the Aspyr Android build 53 (1.0.10), running the
  original Odyssey/SDL2/GLES2 flow on the device's native GL stack.
- Public runtime built against Debian Buster: `GLIBC_2.27` ceiling, non-PIE,
  resolves against the firmware's 32-bit SDL2/EGL/GLESv2.
- Real-display resolution probe (DRM connector → fbdev → fallback), no
  hard-coded geometry.
- Per-pad input normalization profiles: Twin PS2/USB adapter (NextOS) and
  GO-Super Gamepad (R36S/R36T), including Select+Start save-safe exit.
- FMOD audio through the native OpenSL bridge over SDL.
- NXExtract 1.2.2 BYO-data installer: content-addressed recipe for APK +
  OBB cache, transactional install, resume, honest wrong-build diagnostics,
  fast marker on later launches.
- PortMaster-style launcher: thin visible wrapper, single-instance lock,
  `/proc`-proven cleanup, no frontend management, no forced SDL backends.

Validated physically on NextOS Elite (Mali-450/fbdev) and R36S/ArkOS
(Mali-G31/KMSDRM).

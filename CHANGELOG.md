# Changelog

## 1.0.3

Controller rework after the 1.0.2 field reports (muOS RG40XX-H: face and
shoulder buttons still dead; ROCKNIX RG DS: buttons fine but d-pad dead;
neither device could exit the game):

- The pad normalizer no longer guesses the physical layout from VID/PID
  profiles. `retrogame_joypad` is configured per firmware, so the same
  USB id ships different button orders (and a HAT d-pad) on different
  CFWs — the 1.0.2 assumption was wrong. The normalizer now builds its
  translation table at runtime from the controller mapping the firmware
  itself provides (PortMaster `get_controls` →
  `SDL_GAMECONTROLLERCONFIG`): face buttons, shoulders, triggers
  (button- or axis-based), analog axes, HAT d-pad and the real
  SELECT/START pair for the save-safe exit combo. The proven Twin
  PS2/USB and GO-Super static profiles remain as fallback for pads
  without a mapping, and `KOTOR_INPUT_DYNAMIC=0` restores the previous
  behavior.
- `run.sh` and the normalizer now log the mapping in `debug.log`
  (`cfw pad mapping: ...` / `kotor_input: ...`), so tester logs show
  exactly how the pad was translated.
- Fixed the Quick Save freeze (hard-lock reported on R36S/DarkOsRE,
  reproduced and verified on R36S/ArkOS): the engine ends directory
  enumeration with the Win32 pair `FindNextFileA()==0` +
  `GetLastError()==ERROR_NO_MORE_FILES`, but the loader's
  FindFirstFileA/FindNextFileA implementations never set the Aspyr
  compat layer's last-error, so overwriting an existing quick save spun
  the main thread forever in the retry loop. The loader now reports
  ERROR_NO_MORE_FILES / ERROR_FILE_NOT_FOUND / SUCCESS through the
  layer's own SetLastError. (The first quick save always worked — the
  empty saves/ folder fails at FindFirstFileA — which is why the freeze
  only hit the second save onwards.)

## 1.0.2

Second round of tester fixes (muOS ran with clear audio/video on 1.0.1;
ROCKNIX regressed to a permission error):

- `run.sh` now restores the executable bits of every shipped binary and
  script before launching (`chmod +x`): ZIPs extracted on Windows or FAT
  media lose the mode bits and the ext4 ROM partition then refuses to run
  the loader ("Permission denied", RG DS/ROCKNIX). Same lesson as
  Stardew v1.1.5. Also unlocks `$CUR_TTY`/`/dev/uinput` like our other
  published ports.
- The pad normalizer now recognises the `retrogame_joypad` controller of
  muOS H700 devices (RG40XX/RG35XX family) and ROCKNIX RG DS: same
  kernel driver and button order as the R36S GO-Super pad, only the USB
  product id differs (0x1101 vs 0x1100). This maps the face buttons,
  shoulders, triggers and SELECT/START (TRIGGER_HAPPY) to the Android
  layout the Aspyr engine expects — fixing "only d-pad and sticks work"
  and restoring the SELECT+START save-safe exit on those devices.

## 1.0.1

Launcher fixes for AArch64 firmwares (muOS RG40XX-H and ROCKNIX RG DS
tester reports — the game itself never got to run on either):

- `PORT_32BIT="Y"` exported by the visible launcher and by `run.sh` before
  the PortMaster hooks load: muOS inspects this literal marker to expose its
  32-bit GL/PipeWire runtime to the ARMHF process (TASM2 pattern). Without
  it the loader only saw the 64-bit `libGLESv2.so.2` (`wrong ELF class`).
- Library path now probes `/usr/lib32`, `/usr/local/lib32` and the
  PortMaster `libs`/`libs.armhf` folders ahead of `/usr/lib`.
- 32-bit ALSA/PipeWire/SPA module directories exported when present, and the
  PulseAudio socket probe also checks `$XDG_RUNTIME_DIR/pulse/native`
  (pipewire-pulse): fixes `SDL_Init Error: Could not connect to PulseAudio`
  aborting the game on ROCKNIX.
- The input-normalizer `LD_PRELOAD` is scoped to the game process only,
  ending the `wrong ELF class: ELFCLASS32` spam from 64-bit helper
  processes in the wrapper.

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

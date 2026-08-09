# Star Wars KOTOR — port adapter sourced by the generated launcher.
# May export environment and replace $BIN / $BIN_PRELOAD. Nothing else.

# Runtime selection: kotor-nextos needs the host glibc to be recent enough;
# kotor-universal is the low-glibc external ELF for every other firmware.
libc_ver=$(ldd --version 2>/dev/null | head -1 | grep -oE '[0-9]+\.[0-9]+$')
if [ -f "$GAMEDIR/kotor-nextos" ] && [ -n "$libc_ver" ] && \
   [ "$(printf '%s\n2.31\n' "$libc_ver" | sort -V | head -1)" = "2.31" ]; then
  BIN="$GAMEDIR/kotor-nextos"
elif [ -f "$GAMEDIR/kotor-universal" ]; then
  BIN="$GAMEDIR/kotor-universal"
fi
echo "glibc host: ${libc_ver:-?}"

# Pad normalizer enters only the game process (BIN_PRELOAD, never exported).
for i in libkotor_input-universal.so libkotor_input.so; do
  [ -f "$GAMEDIR/$i" ] && { BIN_PRELOAD="$GAMEDIR/$i"; break; }
done

export KOTOR_HIGH_RES="${KOTOR_HIGH_RES:-1}"
# The Android build asks for Java AudioTrack, absent here: the loader wires
# FMOD's native OpenSL backend into the SDL bridge.
export KOTOR_FMOD_OPENSL="${KOTOR_FMOD_OPENSL:-1}"

# Known external pads appended after the CFW's own mapping.
KOTOR_CONTROLLER_MAPPINGS="03000000100800000100000010010000,Twin PS2 Adapter,a:b2,b:b1,back:b8,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,leftshoulder:b6,leftstick:b10,lefttrigger:b4,leftx:a0,lefty:a1,rightshoulder:b7,rightstick:b11,righttrigger:b5,rightx:a3,righty:a2,start:b9,x:b3,y:b0,platform:Linux,
0300605b100800000100000010010000,USB Gamepad,a:b2,b:b1,back:b8,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,leftshoulder:b6,leftstick:b10,lefttrigger:b4,leftx:a0,lefty:a1,rightshoulder:b7,rightstick:b11,righttrigger:b5,rightx:a3,righty:a2,start:b9,x:b3,y:b0,platform:Linux,"
if [ -n "$sdl_controllerconfig" ]; then
  export SDL_GAMECONTROLLERCONFIG="${sdl_controllerconfig}
${KOTOR_CONTROLLER_MAPPINGS}"
else
  export SDL_GAMECONTROLLERCONFIG="$KOTOR_CONTROLLER_MAPPINGS"
fi

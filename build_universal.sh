#!/bin/bash
# Build ARMHF multi-device do KOTOR (Aspyr/Odyssey, SDL2+FMOD+GLES2) para
# ArkOS / RK3326 (R36S) e demais CFWs de baixa glibc.
#
# Fonte estrutural: ports/asm2_127/build_buster_arkos.sh (TASM2 1.2.7d, port
# ARMHF aprovado e validado fisicamente no R36S). O contrato e o mesmo: loader
# armhf nao-PIE, so-loader resolvendo simbolos a partir do executavel, SDL2/EGL/
# GLESv2 reais vindos do firmware em runtime e substituidos por stubs no link.
#
# O build.sh continua sendo o artefato NextOS (sysroot corrente, glibc alta).
# Este aqui produz o ELF EXTERNO com teto GLIBC_2.30.
#
# Run (host):
#   ./build_buster_arkos.sh
set -e

CC=arm-linux-gnueabihf-gcc
NM=arm-linux-gnueabihf-nm
OD=arm-linux-gnueabihf-objdump
REPO=/repo
SR=/sysroot

if [ ! -d "$REPO" ]; then
  # fora do container: sobe o docker com o repo e o sysroot NextOS montados
  cd "$(dirname "$0")"
  HOSTSR=$(ls -d ~/NextOS-Elite-Edition/build*Amlogic-old*/toolchain/*gnueabihf/sysroot 2>/dev/null | head -1)
  [ -d "$HOSTSR" ] || { echo "sysroot armhf (headers SDL2/EGL/GLES) nao encontrado"; exit 1; }
  echo "sysroot headers: $HOSTSR"
  exec docker run --rm -v "$PWD":/repo -v "$HOSTSR":/sysroot:ro \
       debian:buster bash "/repo/$(basename "$0")" "$@"
fi

if ! command -v "$CC" >/dev/null 2>&1; then
  export DEBIAN_FRONTEND=noninteractive
  printf 'deb http://archive.debian.org/debian buster main\n' > /etc/apt/sources.list
  printf 'deb http://archive.debian.org/debian-security buster/updates main\n' >> /etc/apt/sources.list
  apt-get -o Acquire::Check-Valid-Until=false update -qq >/dev/null
  apt-get install -y -qq gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf \
                        binutils-arm-linux-gnueabihf >/dev/null
fi

echo "CC: $($CC --version | head -1)"
cd "$REPO"

# "input": rebuilda SO o normalizador de pad, mantendo o kotor-universal
# aprovado byte-identico (regra do release 1.0.2).
if [ "${1:-}" = "input" ]; then
  STUB=$(mktemp -d); trap 'rm -rf "$STUB"' EXIT
  $CC -march=armv7-a -mfpu=neon -mfloat-abi=hard -D_GNU_SOURCE \
      -idirafter "$SR/usr/include/SDL2" -idirafter "$SR/usr/include" \
      -O2 -fPIC -c src/kotor_input.c -o "$STUB/kotor_input.o"
  $NM --undefined-only "$STUB/kotor_input.o" | awk '{print $NF}' | sort -u | \
      grep -E '^SDL_' | sed 's/.*/void &(void){}/' > "$STUB/sdl.c"
  $CC -shared -fPIC -nostdlib -Wl,-soname,libSDL2-2.0.so.0 \
      "$STUB/sdl.c" -o "$STUB/libSDL2.so"
  $CC -march=armv7-a -mfpu=neon -mfloat-abi=hard -D_GNU_SOURCE \
      -idirafter "$SR/usr/include/SDL2" -idirafter "$SR/usr/include" \
      -O2 -fPIC -shared -Wl,-soname,libkotor_input.so \
      -o libkotor_input-universal.so src/kotor_input.c -L"$STUB" -ldl -lSDL2
  MAXV=$($OD -T libkotor_input-universal.so | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)
  echo "BUSTER BUILD OK -> libkotor_input-universal.so (glibc max = $MAXV)"
  exit 0
fi

SRCS="src/main.c src/imports.c src/so_util.c src/util.c src/error.c \
      src/pthr.c src/libc_shim.c src/softfp_shim.c src/opensles_shim.c src/jni_fake.c"

OBJDIR=$(mktemp -d); STUB=$(mktemp -d)
trap 'rm -rf "$OBJDIR" "$STUB"' EXIT

# 1) objetos. -idirafter: headers da glibc BUSTER ganham dos padrao; os do
#    sysroot NextOS so resolvem SDL2/EGL/GLES (buster nao os tem).
OBJS=""
for f in $SRCS; do
  o="$OBJDIR/$(basename "$f").o"
  $CC -std=gnu11 -march=armv7-a -mfpu=neon -mfloat-abi=hard \
      -D_GNU_SOURCE -Isrc \
      -idirafter "$SR/usr/include/SDL2" -idirafter "$SR/usr/include" \
      -O2 -fPIC -fno-omit-frame-pointer \
      -Wno-int-conversion -Wno-incompatible-pointer-types \
      -Wno-implicit-function-declaration -Wno-unused-parameter \
      -Wno-unused-function -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast \
      -Wno-attributes \
      -c "$f" -o "$o"
  OBJS="$OBJS $o"
done

# 2) stubs .so p/ SDL2/EGL/GLESv2 (soname do device; simbolos = os que usamos)
UND=$($NM --undefined-only $OBJS 2>/dev/null | awk '{print $NF}' | sort -u)
gen() { echo "$UND" | grep -E "$1" | sed 's/.*/void &(void){}/'; }
gen '^SDL_'    > "$STUB/sdl.c";  $CC -shared -fPIC -nostdlib -Wl,-soname,libSDL2-2.0.so.0 "$STUB/sdl.c" -o "$STUB/libSDL2.so"
gen '^egl'     > "$STUB/egl.c";  $CC -shared -fPIC -nostdlib -Wl,-soname,libEGL.so.1      "$STUB/egl.c" -o "$STUB/libEGL.so"
gen '^gl[A-Z]' > "$STUB/gl.c";   $CC -shared -fPIC -nostdlib -Wl,-soname,libGLESv2.so.2   "$STUB/gl.c"  -o "$STUB/libGLESv2.so"

# 3) link final. NAO-PIE (Type: EXEC, igual ao binario validado no Mali-450) +
#    --export-dynamic (o so-loader resolve simbolos a partir do executavel).
$CC -no-pie -Wl,--export-dynamic -Wl,--no-as-needed -o kotor-universal $OBJS \
    -L"$STUB" -lSDL2 -lEGL -lGLESv2 -ldl -lm -lpthread -lstdc++

# normalizador de pad cru (mesmo teto de glibc)
$CC -march=armv7-a -mfpu=neon -mfloat-abi=hard -D_GNU_SOURCE \
    -idirafter "$SR/usr/include/SDL2" -idirafter "$SR/usr/include" \
    -O2 -fPIC -shared -Wl,-soname,libkotor_input.so \
    -o libkotor_input-universal.so src/kotor_input.c -L"$STUB" -ldl -lSDL2

for b in kotor-universal libkotor_input-universal.so; do
  MAXV=$($OD -T "$b" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)
  echo "BUSTER BUILD OK -> $b"
  echo "  $(arm-linux-gnueabihf-readelf -h "$b" | grep -E 'Type:|Machine:' | tr -s ' ' | tr '\n' ' ')"
  echo "  glibc max = $MAXV   (variante externa: <= GLIBC_2.30)"
done

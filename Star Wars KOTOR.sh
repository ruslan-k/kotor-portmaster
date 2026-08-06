#!/bin/sh
# Star Wars: Knights of the Old Republic — entrada visivel do PortMaster.
# Fino de proposito: toda a logica vive em ports/kotor/run.sh.
# Padrao: suportando_outros_devices/launcher-portmaster.md (secao 1).

PORT_ID="kotor"
PORT_TITLE="Star Wars KOTOR"

# muOS inspects this literal marker before launching the port and exposes its
# 32-bit GL/PipeWire/SPA runtime for the ARMHF process (TASM2 pattern).
PORT_32BIT="Y"
export PORT_32BIT

# Resolve o PROPRIO symlink antes de procurar relativo a si: frontends criam
# links e o $0 cru manda a busca para o lugar errado (licao SDV v1.1.6/muOS).
SELF="$0"
if command -v readlink >/dev/null 2>&1; then
  RESOLVED=$(readlink -f -- "$0" 2>/dev/null)
  [ -n "$RESOLVED" ] && SELF="$RESOLVED"
fi
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$SELF")" 2>/dev/null && pwd -P) || SCRIPT_DIR=""

TRIED=""
for launcher in \
  "$SCRIPT_DIR/$PORT_ID/run.sh" \
  "$SCRIPT_DIR/../ports/$PORT_ID/run.sh" \
  "$SCRIPT_DIR/../../ports/$PORT_ID/run.sh" \
  "/roms/ports/$PORT_ID/run.sh" \
  "/roms2/ports/$PORT_ID/run.sh" \
  "/storage/roms/ports/$PORT_ID/run.sh" \
  "/mnt/mmc/PORTS/$PORT_ID/run.sh" \
  "/mnt/mmc/ports/$PORT_ID/run.sh" \
  "/mnt/sdcard/PORTS/$PORT_ID/run.sh" \
  "/mnt/sdcard/ports/$PORT_ID/run.sh" \
  "/userdata/roms/ports/$PORT_ID/run.sh"
do
  TRIED="$TRIED
  $launcher"
  # nunca aceitar run.sh que seja symlink; nunca depender do bit +x
  if [ -f "$launcher" ] && [ ! -L "$launcher" ]; then
    exec bash "$launcher" "$@"
  fi
done

# Nunca falhar mudo: o frontend descarta stderr. Grava log ao lado de si (ou no
# primeiro lugar gravavel) e mostra na tela quando houver TTY.
MSG="$PORT_TITLE: ports/$PORT_ID/run.sh not found. Paths tried:$TRIED"
for d in "$SCRIPT_DIR" "$SCRIPT_DIR/$PORT_ID" /roms/ports /tmp .; do
  [ -n "$d" ] && [ -d "$d" ] && [ -w "$d" ] || continue
  printf '%s\n' "$MSG" > "$d/$PORT_ID-launcher-error.log" 2>/dev/null && break
done
printf '%s\n' "$MSG" >&2
for tty in "$CUR_TTY" /dev/tty1 /dev/tty0; do
  [ -n "$tty" ] && [ -w "$tty" ] && { printf '%s\n' "$MSG" > "$tty" 2>/dev/null; break; }
done
exit 1

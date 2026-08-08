#!/bin/bash
# Star Wars: Knights of the Old Republic (Aspyr/Odyssey, armeabi-v7a,
# SDL2 + FMOD + GLES2) -> so-loader ARMHF, multi-device.
#
# Implementacao unica do port. O arquivo visivel em ports/ so faz exec aqui.
# Padrao: suportando_outros_devices/launcher-portmaster.md
# Fonte estrutural: ports/asm2_127 (TASM2, ARMHF aprovado no R36S).
#
# Nao fixa SDL_VIDEODRIVER/SDL_AUDIODRIVER: a escolha e do firmware.
# Nao administra o frontend: sem systemctl, sem mask, sem pkill de ES.

GAMEDIR="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
cd "$GAMEDIR" || exit 1

# ---------------------------------------------------------------- log (dono unico)
[ -s "$GAMEDIR/debug.log" ] && mv -f -- "$GAMEDIR/debug.log" "$GAMEDIR/debug.prev.log"
exec >"$GAMEDIR/debug.log" 2>&1
echo "== KOTOR $(date -u '+%Y-%m-%dT%H:%M:%SZ') =="

# ---------------------------------------------------------------- PortMaster (opcional)
# O jogo e ARMHF: os hooks do CFW (control.txt/mod_*.txt) precisam saber disso
# ANTES de serem sourced para montar o runtime 32-bit (muOS/ROCKNIX).
PORT_32BIT="Y"
export PORT_32BIT
XDG_DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}
for c in /opt/system/Tools/PortMaster /opt/tools/PortMaster \
         "$XDG_DATA_HOME/PortMaster" /roms/ports/PortMaster \
         /roms2/ports/PortMaster /storage/roms/ports/PortMaster \
         /mnt/mmc/PORTS/PortMaster /mnt/sdcard/PORTS/PortMaster; do
  [ -f "$c/control.txt" ] && { controlfolder="$c"; break; }
done
if [ -n "$controlfolder" ]; then
  echo "portmaster: $controlfolder"
  # shellcheck source=/dev/null
  source "$controlfolder/control.txt" 2>/dev/null
  case "$CFW_NAME" in
    *[!A-Za-z0-9._-]*|"") : ;;
    *) [ -f "$controlfolder/mod_${CFW_NAME}.txt" ] && source "$controlfolder/mod_${CFW_NAME}.txt" 2>/dev/null ;;
  esac
  command -v get_controls >/dev/null 2>&1 && get_controls
  # diagnostico: e deste mapping que o normalizador monta a traducao do pad
  echo "cfw pad mapping: ${sdl_controllerconfig:-none}"
fi

fail() {
  echo "ERROR: $*"
  [ -n "$CUR_TTY" ] && echo "KOTOR: $*" > "$CUR_TTY" 2>/dev/null
  exit 1
}

# Bits de execucao nao sobrevivem a zip/FAT/extracao no Windows (licao Stardew
# v1.1.5 e RG-DS/ROCKNIX na v1.0.1: "Permission denied" em ext4). Lista COMPLETA.
${ESUDO:-} chmod +x \
  "$GAMEDIR/kotor" \
  "$GAMEDIR/kotor-universal" \
  "$GAMEDIR/run-extractor.sh" \
  "$GAMEDIR/nxextract-runtime-env.sh" \
  "$GAMEDIR/nxextract.py" \
  "$GAMEDIR/nxextract-ui" \
  2>/dev/null || true
${ESUDO:-} chmod 666 "$CUR_TTY" /dev/uinput 2>/dev/null || true

# ---------------------------------------------------------------- selecao de runtime
# kotor-universal = ELF externo de baixa glibc (<= 2.30).
# kotor           = build NextOS (glibc corrente), so quando a libc do host aguenta.
libc_ver=$(ldd --version 2>/dev/null | head -1 | grep -oE '[0-9]+\.[0-9]+$')
BIN=""
if [ -f "$GAMEDIR/kotor" ] && [ -n "$libc_ver" ] && \
   [ "$(printf '%s\n2.31\n' "$libc_ver" | sort -V | head -1)" = "2.31" ]; then
  BIN="$GAMEDIR/kotor"
elif [ -f "$GAMEDIR/kotor-universal" ]; then
  BIN="$GAMEDIR/kotor-universal"
elif [ -f "$GAMEDIR/kotor" ]; then
  BIN="$GAMEDIR/kotor"
fi
[ -n "$BIN" ] || fail "no KOTOR runtime found"
echo "runtime: $(basename "$BIN")  (glibc host ${libc_ver:-?})"

INPUT_LIB=""
for i in libkotor_input-universal.so libkotor_input.so; do
  [ -f "$GAMEDIR/$i" ] && { INPUT_LIB="$GAMEDIR/$i"; break; }
done

# ---------------------------------------------------------------- lock + instancia antiga
LOCKDIR="$GAMEDIR/.lock"
if command -v flock >/dev/null 2>&1; then
  exec 9>"$GAMEDIR/.lockfile"
  flock -n 9 || fail "another KOTOR instance is already running"
else
  if ! mkdir "$LOCKDIR" 2>/dev/null; then
    owner=$(cat "$LOCKDIR/owner" 2>/dev/null)
    opid=${owner%% *}; ost=${owner#* }
    cur=$(awk '{print $22}' "/proc/$opid/stat" 2>/dev/null)
    if [ -n "$opid" ] && [ "$cur" = "$ost" ]; then
      fail "another KOTOR instance is already running (pid $opid)"
    fi
    rm -rf "$LOCKDIR"; mkdir "$LOCKDIR" 2>/dev/null || fail "could not acquire the instance lock"
  fi
  echo "$$ $(awk '{print $22}' "/proc/$$/stat" 2>/dev/null)" > "$LOCKDIR/owner"
  trap 'rm -rf "$LOCKDIR"' EXIT
fi

# instancia antiga provada por /proc, nunca pkill amplo
old_pids() {
  for p in /proc/[0-9]*; do
    pid=${p#/proc/}
    [ "$pid" = "$$" ] && continue
    [ "$pid" = "$PPID" ] && continue
    exe=$(readlink "$p/exe" 2>/dev/null) || continue
    case "$exe" in
      "$GAMEDIR/kotor"|"$GAMEDIR/kotor-universal"| \
      "$GAMEDIR/kotor (deleted)"|"$GAMEDIR/kotor-universal (deleted)") echo "$pid" ;;
    esac
  done
}
stale=$(old_pids)
if [ -n "$stale" ]; then
  echo "previous instance: $stale"
  kill -TERM $stale 2>/dev/null
  for _ in 1 2 3 4 5 6 7 8; do
    sleep 1; [ -z "$(old_pids)" ] && break
  done
  stale=$(old_pids)
  [ -n "$stale" ] && { kill -KILL $stale 2>/dev/null; sleep 1; }
  [ -n "$(old_pids)" ] && fail "previous instance did not terminate"
fi

# ---------------------------------------------------------------- NXExtract (BYO-data)
# UI nativa AArch64 roda ANTES do jogo, em outro processo, com libs do
# firmware — nada do escopo privado do jogo vaza pra ela. Interpretador
# explicito: bit +x nao sobrevive a zip/FAT.
if [ -f "$GAMEDIR/run-extractor.sh" ] && [ -f "$GAMEDIR/extractor.json" ]; then
  NXEXTRACT_GAME_DIR="$GAMEDIR" \
    bash "$GAMEDIR/nxextract-runtime-env.sh" \
    bash "$GAMEDIR/run-extractor.sh" || {
      st=$?
      command -v pm_finish >/dev/null 2>&1 && pm_finish
      fail "game data installation did not complete (status $st)"
    }
fi

# ---------------------------------------------------------------- gate de artefatos
# Quem decide se o jogo inicia e a presenca do payload, nunca o resultado de
# faxina do extrator. Payload parcial = recusar, nunca abrir quebrado.
for f in libKOTOR.so libandroid_port.so libfmod.so libfreetype.so \
         libhidapi.so libLzmaLib.so libminiz.so main.obb patch.obb \
         assets/kotor.vert; do
  [ -f "$GAMEDIR/$f" ] || fail "required file missing: $f (install the game data from your APK first)"
done

# ---------------------------------------------------------------- ambiente do jogo
export HOME="$GAMEDIR"
# firmware primeiro; o blob 32-bit do device (quando existir) antes das nossas.
# CFWs AArch64 guardam o mundo ARMHF em lib32 (muOS) ou arm-linux-gnueabihf
# (ArkOS/ROCKNIX); /usr/lib fica por ultimo (num CFW 64-bit o ld.so pula as
# libs de classe errada e segue procurando). Padrao TASM2 (armhf validado).
LIBS=""
for d in /usr/local/lib/arm-linux-gnueabihf /usr/local/lib32 \
         /usr/lib/arm-linux-gnueabihf /lib/arm-linux-gnueabihf /usr/lib32 \
         "$controlfolder/libs" "$controlfolder/libs.armhf" /usr/lib; do
  [ -n "$d" ] && [ -d "$d" ] && LIBS="${LIBS:+$LIBS:}$d"
done
export LD_LIBRARY_PATH="${LIBS}:$GAMEDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export KOTOR_HIGH_RES="${KOTOR_HIGH_RES:-1}"
# O build Android pede Java AudioTrack, inexistente aqui: o loader liga o
# backend OpenSL nativo do FMOD na ponte SDL.
export KOTOR_FMOD_OPENSL="${KOTOR_FMOD_OPENSL:-1}"
# socket Pulse so quando ele existe de verdade; senao SDL escolhe sozinho.
# ROCKNIX/pipewire publica o socket no runtime dir da sessao, nao em /run/pulse.
for s in "${XDG_RUNTIME_DIR:+$XDG_RUNTIME_DIR/pulse/native}" \
         /var/run/pulse/native /run/pulse/native; do
  [ -n "$s" ] && [ -S "$s" ] && { export PULSE_SERVER="unix:$s"; break; }
done

# CFWs AArch64 roteiam o ALSA default via PipeWire. O processo ARMHF precisa
# achar os modulos ALSA/PipeWire/SPA de 32 bits; sem isso o fallback de audio
# do SDL morre junto com o Pulse e o SDL_Init inteiro falha (TASM2 pattern).
for d in /usr/lib32 /usr/lib/arm-linux-gnueabihf /usr/local/lib/arm-linux-gnueabihf; do
  [ -d "$d/pipewire-0.3" ] && export PIPEWIRE_MODULE_DIR="$d/pipewire-0.3"
  [ -d "$d/spa-0.2" ] && export SPA_PLUGIN_DIR="$d/spa-0.2"
  [ -f "$d/alsa-lib/libasound_module_pcm_pipewire.so" ] && export ALSA_PLUGIN_DIR="$d/alsa-lib"
done
[ -n "${PIPEWIRE_MODULE_DIR:-}${SPA_PLUGIN_DIR:-}${ALSA_PLUGIN_DIR:-}" ] && \
  echo "armhf audio modules: pipewire=${PIPEWIRE_MODULE_DIR:-system} spa=${SPA_PLUGIN_DIR:-system} alsa=${ALSA_PLUGIN_DIR:-system}"

KOTOR_CONTROLLER_MAPPINGS="03000000100800000100000010010000,Twin PS2 Adapter,a:b2,b:b1,back:b8,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,leftshoulder:b6,leftstick:b10,lefttrigger:b4,leftx:a0,lefty:a1,rightshoulder:b7,rightstick:b11,righttrigger:b5,rightx:a3,righty:a2,start:b9,x:b3,y:b0,platform:Linux,
0300605b100800000100000010010000,USB Gamepad,a:b2,b:b1,back:b8,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,leftshoulder:b6,leftstick:b10,lefttrigger:b4,leftx:a0,lefty:a1,rightshoulder:b7,rightstick:b11,righttrigger:b5,rightx:a3,righty:a2,start:b9,x:b3,y:b0,platform:Linux,"

# Ordem de precedencia (no SDL, GUID repetido: a ULTIMA linha vence):
#   1. mapping do CFW (get_controls)         -- verdade de campo do firmware
#   2. nossos perfis conhecidos
#   3. gamecontrollerdb.txt ao lado do port  -- valvula de escape sem rebuild
#   4. SDL_GAMECONTROLLERCONFIG que o usuario ja' tinha exportado -- vence tudo
# Ate' a 1.0.3 os tres ramos SOBRESCREVIAM o env do usuario, entao quem
# escrevia uma linha para o proprio pad via o arquivo ser ignorado em silencio.
KOTOR_USER_MAPPINGS="${SDL_GAMECONTROLLERCONFIG:-}"
KOTOR_LOCAL_DB=""
[ -f "$GAMEDIR/gamecontrollerdb.txt" ] && [ ! -L "$GAMEDIR/gamecontrollerdb.txt" ] &&
  KOTOR_LOCAL_DB=$(cat "$GAMEDIR/gamecontrollerdb.txt" 2>/dev/null)

# `guide:` e' a hotkey do CFW fantasiada: geradores traduzem um es_input.cfg em
# que `hotkeyenable` divide botao com outra funcao para guide:bN MAIS o outro
# binding no MESMO bN. Foi o que comeu o combo de saida no caso Minecraft
# Bedrock (20/07/2026). O normalizador ja' recusa `guide`, mas tirar aqui
# tambem mantem o mapping honesto para qualquer outro consumidor.
strip_guide() { sed 's/guide:[^,]*,//g'; }

SDL_GAMECONTROLLERCONFIG=$(printf '%s\n%s\n%s\n%s\n' \
  "${sdl_controllerconfig:-}" "$KOTOR_CONTROLLER_MAPPINGS" \
  "$KOTOR_LOCAL_DB" "$KOTOR_USER_MAPPINGS" | strip_guide | grep -v '^[[:space:]]*$')
export SDL_GAMECONTROLLERCONFIG

# Base do firmware para os pads que nao vieram no $sdl_controllerconfig
# (padrao do ports/asm2_127, launcher ARMHF aprovado).
if [ -z "${SDL_GAMECONTROLLERCONFIG_FILE:-}" ]; then
  for db in "$controlfolder/gamecontrollerdb.txt" \
            /opt/system/Tools/PortMaster/gamecontrollerdb.txt \
            /roms/ports/PortMaster/gamecontrollerdb.txt \
            /usr/share/SDL2/gamecontrollerdb.txt; do
    [ -n "$db" ] && [ -f "$db" ] && [ ! -L "$db" ] &&
      { export SDL_GAMECONTROLLERCONFIG_FILE="$db"; break; }
  done
fi

# O mapping do CFW e' autorado em ROTULO impresso; o SDL fala POSICAO.
export SDL_GAMECONTROLLER_USE_BUTTON_LABELS=0

# Volume por software: SO' onde o CFW abre card cru sem softvol (batocera/
# Knulli faz `rm -f .asoundrc` no modo auto). Em device com pulse/softvol isto
# atenuaria em dobro, entao nao liga sozinho em qualquer lugar.
if [ -z "${KOTOR_SYSVOL:-}" ]; then
  if [ -f /var/run/batocera-pending-volume ] || [ -f /userdata/system/batocera.conf ]; then
    export KOTOR_SYSVOL=1
    echo "volume por software: ON (batocera/Knulli, card sem softvol)"
  fi
fi
command -v pm_platform_helper >/dev/null 2>&1 && pm_platform_helper "$BIN"

# ---------------------------------------------------------------- jogo (foreground)
# Padrao simples do launcher-portmaster.md: o jogo E o processo em primeiro
# plano. SELECT+START e SIGTERM ja convergem no mesmo shutdown DENTRO do
# binario, entao o launcher nao inventa um segundo teardown nem precisa de
# filho supervisionado.
# O normalizador de pad (32-bit) entra SO no processo do jogo: exportado, ele
# contamina cada helper de 64 bits do wrapper com "wrong ELF class" no stderr.
#
# v1.0.4: o jogo passa a ser filho supervisionado (padrao do ports/chrono). O
# launcher continua dono do PID exato e encaminha TERM: o binario trata SIGTERM
# no MESMO caminho do SELECT+START e tem prazo proprio de desmonte.
child_pid=
stop_child_done=
stop_child() {
  [ -n "${child_pid:-}" ] || return 0
  # Idempotente: a trap de TERM roda e, logo depois, a de EXIT roda de novo.
  # Sem esta guarda o segundo TERM chegava no jogo durante o desmonte.
  [ -z "$stop_child_done" ] || return 0
  stop_child_done=1
  kill -TERM "$child_pid" 2>/dev/null || return 0
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12; do
    kill -0 "$child_pid" 2>/dev/null || return 0
    sleep 1
  done
  kill -KILL "$child_pid" 2>/dev/null || true
}
trap stop_child EXIT INT TERM

if [ -n "$INPUT_LIB" ]; then
  LD_PRELOAD="$INPUT_LIB${LD_PRELOAD:+:$LD_PRELOAD}" "$BIN" &
else
  "$BIN" &
fi
child_pid=$!
# Um sinal com trap INTERROMPE o `wait`, que devolve 128+sinal antes de o filho
# ter saido -- foi assim que o launcher reportou 143 com o jogo saindo 0 (.73).
# O filho so' e' colhido quando o `wait` retorna por ele: enquanto isso, um novo
# `wait` ainda entrega o status verdadeiro.
while :; do
  wait "$child_pid"
  status=$?
  # interrupcao com o filho ainda vivo: continuar esperando
  kill -0 "$child_pid" 2>/dev/null && continue
  if [ "$status" -gt 128 ]; then
    wait "$child_pid" 2>/dev/null
    real=$?
    [ "$real" -ne 127 ] && status=$real
  fi
  break
done
child_pid=
trap - EXIT INT TERM
echo "== fim (status $status) =="

# Devolver o console e' obrigatorio e nao pode depender do binario ter saido
# bem: no KMSDRM a SDL deixa o teclado do console em K_OFF e, se o processo
# levar SIGKILL, NADA volta a responder no aparelho -- inclusive o power. O
# binario ja' restaura por conta propria; isto aqui e' o cinto para o caso de
# ele nao ter chegado la'.
# O ioctl KDSKBMODE exige privilegio: medido na ArkOS, o jogo rodando como
# usuario comum leva EPERM e NAO consegue devolver o console sozinho (como root
# funciona). Entao aqui o sudo nao e' opcional -- se o CFW nao exportou ESUDO,
# procurar um sudo sem senha antes de desistir.
_esudo="${ESUDO:-}"
if [ -z "$_esudo" ] && command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
  _esudo="sudo"
fi
# O proprio binario sabe devolver o console (KDSKBMODE + KDSETMODE); aqui ele
# roda com privilegio, que e' o que faltava. `kbd_mode` fica como alternativa
# para quando o binario nao puder rodar -- e precisa do -f, porque ele se
# recusa a sair de um modo "desconhecido" (K_OFF) sem forcar.
$_esudo "$BIN" --restore-console 2>/dev/null ||
  for _tty in "${CUR_TTY:-}" /dev/tty0 /dev/tty1; do
    [ -n "$_tty" ] && [ -c "$_tty" ] || continue
    $_esudo kbd_mode -u -f -C "$_tty" 2>/dev/null
  done
for _tty in "${CUR_TTY:-}" /dev/tty0 /dev/tty1; do
  [ -n "$_tty" ] && [ -c "$_tty" ] || continue
  printf '\033c' > "$_tty" 2>/dev/null
done

command -v pm_finish >/dev/null 2>&1 && pm_finish
exit $status

#!/bin/bash
# Empacota o zip de release do KOTOR (estrutura PortMaster: ports/ + ports/kotor/).
#
# Reproduz exatamente o layout dos releases 1.0.0-1.0.3, que ate' agora era
# montado a mao. Roda os guards que a licao da v1.1.7 do Stardew exige antes de
# um `gh release create`:
#   - os binarios TEM que existir e ser ARM 32-bit (o zip so' serve pra armhf);
#   - o teto de glibc do ELF externo tem que continuar <= 2.30;
#   - a versao do zip vem do version.txt, nunca cravada aqui;
#   - dado de jogo (obb/apk/save) JAMAIS entra no pacote.
#
# uso: ./build-package.sh   ->  dist/kotor-nextos-<versao>.zip (+ .sha256)
set -eu
export LC_ALL=C   # readelf localizado quebra o parsing dos guards

cd "$(dirname "$(readlink -f "$0")")"
VERSION=$(tr -d ' \n\r' < version.txt)
[ -n "$VERSION" ] || { echo "version.txt vazio"; exit 1; }

BIN="kotor-universal"
LIB="libkotor_input-universal.so"
for f in "$BIN" "$LIB"; do
  [ -f "$f" ] || { echo "FALTA $f -- rode ./build_universal.sh antes"; exit 1; }
done

# Guard 1: os artefatos sao ARM 32-bit? (um build de host passaria despercebido)
for f in "$BIN" "$LIB"; do
  machine=$(readelf -h "$f" | awk -F: '/Machine:/{gsub(/^ +/,"",$2); print $2}')
  case "$machine" in
    ARM) : ;;
    *) echo "$f nao e' ARM (Machine: $machine)"; exit 1 ;;
  esac
done

# Guard 2: teto de glibc do ELF externo (contrato do binario universal)
maxv=$(readelf -W --dyn-syms "$BIN" | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)
maxnum=${maxv#GLIBC_}
if [ "$(printf '%s\n2.30\n' "$maxnum" | sort -V | tail -1)" != "2.30" ]; then
  echo "$BIN pede $maxv, acima do teto GLIBC_2.30"; exit 1
fi

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
DEST="$STAGE/ports/kotor"
mkdir -p "$DEST"

cp -a "Star Wars KOTOR.sh" "$STAGE/ports/"
# Tudo o que o git versiona, MENOS fonte e ferramenta de build; mais os dois
# binarios (que sao gitignored de proposito: vao na release, nao no git).
git ls-files -z | while IFS= read -r -d '' f; do
  case "$f" in
    src/*|build_universal.sh|build-package.sh|.gitignore|"Star Wars KOTOR.sh") continue ;;
  esac
  mkdir -p "$DEST/$(dirname "$f")"
  cp -a "$f" "$DEST/$f"
done
cp -a "$BIN" "$LIB" "$DEST/"
chmod +x "$DEST/$BIN" "$DEST/run.sh" "$DEST/run-extractor.sh" \
         "$DEST/nxextract-runtime-env.sh" "$DEST/nxextract.py" \
         "$DEST/nxextract-ui" "$STAGE/ports/Star Wars KOTOR.sh"

# Guard 3: dado de jogo nunca entra no pacote.
if find "$STAGE" \( -name '*.obb' -o -name '*.apk' -o -name '*.sav' \) | grep -q .; then
  echo "dado de jogo no staging -- abortando"; exit 1
fi
if [ -e "$DEST/libKOTOR.so" ]; then
  echo "libKOTOR.so (do APK do usuario) no staging -- abortando"; exit 1
fi

mkdir -p dist
ZIP="$PWD/dist/kotor-nextos-$VERSION.zip"
rm -f "$ZIP" "$ZIP.sha256"
(cd "$STAGE" && zip -qr "$ZIP" ports)
(cd dist && sha256sum "kotor-nextos-$VERSION.zip" > "kotor-nextos-$VERSION.zip.sha256")

echo "PACOTE OK -> dist/kotor-nextos-$VERSION.zip"
echo "  $(cd dist && cat "kotor-nextos-$VERSION.zip.sha256")"
echo "  $(unzip -l "$ZIP" | tail -1)"
echo "  $BIN md5 $(md5sum "$BIN" | cut -d' ' -f1)"
echo "  $LIB md5 $(md5sum "$LIB" | cut -d' ' -f1)"

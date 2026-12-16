#!/bin/bash
set -euo pipefail
export PATH="/usr/bin:/bin:/usr/sbin:/sbin"

BASE="/usr/local/libexec/simplemtk-r2"
SUDOERS="/etc/sudoers.d/simplemtk-r2"

if [ "${1:-}" = "--uninstall" ]; then
  rm -f "$SUDOERS"
  rm -rf "$BASE"
  echo "UNINSTALLED"
  exit 0
fi

SRC="${1:-}"
USER_NAME="${2:-}"
VERSION="${3:-}"

if [ -z "$SRC" ] || [ ! -f "$SRC/helper.sh" ] || [ ! -f "$SRC/out/rtwbdlload-r2" ]; then
  echo "missing source resources" >&2
  exit 2
fi
if ! [[ "$USER_NAME" =~ ^[a-zA-Z0-9._-]+$ ]] || ! id -u "$USER_NAME" >/dev/null 2>&1; then
  echo "invalid username" >&2
  exit 2
fi

if ! [[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || [ "$VERSION" != "$(cat "$SRC/ENGINE_VERSION")" ]; then
  echo "invalid or mismatched helper version" >&2
  exit 2
fi
for file in helper.sh session.sh run.sh out/rtwbdlload-r2 firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin firmware/mwx_mt7922_ram_code_1.bin; do
  [ -s "$SRC/$file" ] || { echo "missing $file" >&2; exit 2; }
done
/usr/bin/codesign --verify --strict "$SRC/out/rtwbdlload-r2"

rm -rf "$BASE"
mkdir -p "$BASE/out" "$BASE/firmware"
cp "$SRC/helper.sh" "$SRC/session.sh" "$SRC/run.sh" "$BASE/"
cp "$SRC/out/rtwbdlload-r2" "$BASE/out/"
cp "$SRC/firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin" "$SRC/firmware/mwx_mt7922_ram_code_1.bin" "$BASE/firmware/"
printf '%s\n' "$VERSION" > "$BASE/VERSION"

chown -R root:wheel "$BASE"
chmod 755 "$BASE" "$BASE/out" "$BASE/firmware"
chmod 755 "$BASE/helper.sh" "$BASE/session.sh" "$BASE/run.sh" "$BASE/out/rtwbdlload-r2"
chmod 644 "$BASE/firmware/"*.bin "$BASE/VERSION"

tmp=$(mktemp /tmp/simplemtk-sudoers.XXXXXX)
trap 'rm -f "$tmp"' EXIT
printf '%s ALL=(root) NOPASSWD: %s/helper.sh\n' "$USER_NAME" "$BASE" > "$tmp"
chmod 440 "$tmp"
/usr/sbin/visudo -cf "$tmp" >/dev/null
mv "$tmp" "$SUDOERS"
chown root:wheel "$SUDOERS"
chmod 440 "$SUDOERS"
echo "INSTALLED $VERSION"

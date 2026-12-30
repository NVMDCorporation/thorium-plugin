#!/usr/bin/env bash
# Installs @NAME@ for DaVinci Resolve. Add --remove to uninstall it.
set -euo pipefail
dest=/usr/OFX/Plugins
bundle=$dest/@NAME@.ofx.bundle
self=$(readlink -f "$0")
orange= bold= dim= plain= band="━━━━━━━━━━━━"
if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
    orange=$'\e[38;2;240;122;38m' bold=$'\e[1m' dim=$'\e[2m' plain=$'\e[0m' band=
    for c in "90;13;22" "209;26;46" "240;122;38" "232;214;180" "15;106;120" "10;74;85"; do band+=$'\e[38;2;'"${c}m━━"; done
    band+=$plain
fi
printf '\n  %s\n  %s\n  %s\n\n' "${bold}@NAME@${plain} ${dim}@VERSION@${plain}" "$band" "Vintage lenses and filters"
printf '  %s\n\n' "${dim}Not affiliated with or endorsed by the lens makers.${plain}"
if [ "$(id -u)" != 0 ]; then
    if [ -t 0 ] && command -v sudo >/dev/null; then exec sudo bash "$self" "$@"; fi
    if command -v pkexec >/dev/null; then exec pkexec bash "$self" "$@"; fi
    echo "Please run this as root: sudo bash $self" >&2
    exit 1
fi
if [ "${1:-}" = --remove ]; then
    rm -rf "$bundle"
    echo "  ${orange}✓${plain} @NAME@ was removed."
    exit 0
fi
[ "$(uname -m)" = x86_64 ] || { echo "@NAME@ needs a 64-bit Intel or AMD computer." >&2; exit 1; }
mkdir -p "$dest"
new=$(mktemp -d "$dest/.new.XXXXXX")
trap 'rm -rf "$new"' EXIT
line=$(awk '/^__FILES__$/ { print NR + 1; exit }' "$self")
tail -n +"$line" "$self" | tar -xz -C "$new"
rm -rf "$bundle"
mv "$new/@NAME@.ofx.bundle" "$bundle"
echo "  ${orange}✓${plain} @NAME@ @VERSION@ is installed. Restart DaVinci Resolve and look in Effects, OpenFX."
exit 0
__FILES__

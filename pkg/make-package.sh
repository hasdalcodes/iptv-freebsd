#!/bin/sh
# Builds a FreeBSD package of the current tree: make package
# Output: ./iptv-freebsd-<version>.pkg (for this machine's ABI).
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
prefix=/usr/local
version=$(sed -n 's/.*IPTV_VERSION "\(.*\)".*/\1/p' "$top/lib/version.h")
abi=$(pkg config ABI)
work=$(mktemp -d "${TMPDIR:-/tmp}/iptv-pkg.XXXXXX")
trap 'rm -rf "$work"' EXIT

make -C "$top" all
make -C "$top" install DESTDIR="$work/stage" PREFIX="$prefix" \
	BINOWN="$(id -un)" BINGRP="$(id -gn)" MANOWN="$(id -un)" MANGRP="$(id -gn)"

# Runtime dependencies, at the versions installed here.
deps=""
for p in curl libucl chafa jpeg-turbo png webp; do
	line=$(pkg query '%o %v' "$p") || { echo "missing package: $p" >&2; exit 1; }
	deps="$deps  $p: { origin: \"${line% *}\", version: \"${line#* }\" }
"
done

{
	while IFS= read -r l; do
		case "$l" in
		%%DEPS%%) printf '%s' "$deps" ;;
		*) printf '%s\n' "$l" ;;
		esac
	done < "$top/pkg/MANIFEST.in"
} | sed -e "s|%%VERSION%%|$version|" -e "s|%%PREFIX%%|$prefix|" -e "s|%%ABI%%|$abi|" \
	> "$work/+MANIFEST"

pkg create -M "$work/+MANIFEST" -p "$top/pkg/pkg-plist" -r "$work/stage" -o "$top"
echo "Built: $top/iptv-freebsd-$version.pkg ($abi)"

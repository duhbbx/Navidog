#!/usr/bin/env bash
set -euo pipefail

sdk="$1"
destination="$2"
mkdir -p "$destination/lib" "$destination/plugins" "$destination/licenses"
for library in libfbclient libtommath libtomcrypt; do
  cp "$sdk/lib/$library.dylib" "$destination/lib/"
done
for plugin in libSrp libChaCha; do
  cp "$sdk/plugins/$plugin.dylib" "$destination/plugins/"
done
cp "$sdk/firebird.conf" "$sdk/firebird.msg" "$destination/"
cp "$sdk/License.txt" "$sdk/doc/license/"*.txt "$destination/licenses/"

client="$destination/lib/libfbclient.dylib"
install_name_tool -id '@rpath/firebird/lib/libfbclient.dylib' \
  -change '@rpath/lib/libtommath.dylib' '@loader_path/libtommath.dylib' "$client"
for plugin in "$destination/plugins/"*.dylib; do
  for library in libfbclient libtommath libtomcrypt; do
    if otool -L "$plugin" | grep -Fq "@rpath/lib/$library.dylib"; then
      install_name_tool -change "@rpath/lib/$library.dylib" "@loader_path/../lib/$library.dylib" "$plugin"
    fi
  done
done
if [[ -x "$sdk/bin/isql" ]]; then
  mkdir -p "$destination/bin"
  cp "$sdk/bin/isql" "$destination/bin/"
  codesign --force --sign - "$destination/bin/isql"
  sed -E '/^[[:space:]]*(Providers|WireCrypt)[[:space:]]*=/d' "$sdk/firebird.conf" > "$destination/firebird.conf"
  printf '\nProviders = Remote\nWireCrypt = Required\n' >> "$destination/firebird.conf"
fi
for library in "$destination/lib/"*.dylib "$destination/plugins/"*.dylib; do
  codesign --force --sign - "$library"
done

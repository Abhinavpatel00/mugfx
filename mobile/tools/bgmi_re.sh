#!/bin/sh
# Pull an installed UE game's native libraries from a connected phone and dump
# the descriptor-path evidence. Nothing is downloaded from the internet.
#
#   sh tools/bgmi_re.sh [package] [work-dir]
#
# Default package is BGMI (com.pubg.imobile). Works for any package that ships
# libUE4.so in a split APK, e.g. com.krafton.bgmilite (BGMI Lite).
set -eu

PKG=${1:-com.pubg.imobile}
WORK=${2:-/tmp/ue-re}
SERIAL=${ANDROID_SERIAL:-$(adb devices | awk 'NR>1 && $2=="device"{print $1; exit}')}
[ -n "$SERIAL" ] || { echo "no authorised adb device" >&2; exit 1; }

paths=$(adb -s "$SERIAL" shell "pm path $PKG" 2>/dev/null | tr -d '\r' | sed 's/^package://')
[ -n "$paths" ] || { echo "$PKG is not installed on $SERIAL"; exit 2; }

rm -rf "$WORK"; mkdir -p "$WORK/apk"
echo "package : $PKG"
echo "device  : $SERIAL"
echo "splits  :"
for p in $paths; do
    name=$(basename "$p")
    adb -s "$SERIAL" pull "$p" "$WORK/apk/$name" >/dev/null
    printf "  %-34s %s\n" "$name" "$(wc -c <"$WORK/apk/$name") bytes"
done

# The engine library can live in the base APK or in an abi split.
lib=
for a in "$WORK"/apk/*.apk; do
    if unzip -l "$a" | grep -q 'lib/arm64-v8a/libUE4.so'; then lib=$a; break; fi
done
[ -n "$lib" ] || { echo "no lib/arm64-v8a/libUE4.so in the splits" >&2; exit 3; }
unzip -o -q "$lib" 'lib/arm64-v8a/libUE4.so' -d "$WORK"
SO=$WORK/lib/arm64-v8a/libUE4.so
echo "libUE4  : $(wc -c <"$SO") bytes, $(file -b "$SO" | cut -d, -f1-3)"

echo
echo "engine build paths:"
strings -n 8 "$SO" | grep -oE '[A-Za-z]:[\\/][^ ]*(UE4[0-9]{3}|Release[0-9][^ ]*)/Engine/Source' | sort -u | head -3

echo
echo "VK_* extensions named by the binary:"
strings -n 6 "$SO" | grep -E '^VK_(EXT|KHR)_' | sort -u | sed 's/^/  /'

echo
echo "descriptor entry points:"
python3 - "$SO" <<'PY'
import re, sys
d = open(sys.argv[1], 'rb').read()
ascii_names = sorted({m.group(0).decode() for m in re.finditer(rb'vk[A-Z][A-Za-z]+', d)})
want = ['vkCreateDescriptorSetLayout', 'vkDestroyDescriptorSetLayout', 'vkCreateDescriptorPool',
        'vkDestroyDescriptorPool', 'vkAllocateDescriptorSets', 'vkResetDescriptorPool',
        'vkFreeDescriptorSets', 'vkUpdateDescriptorSets', 'vkCmdBindDescriptorSets',
        'vkCmdPushDescriptorSetKHR']
print(f'  {len(ascii_names)} vk* names stored as narrow strings')
for w in want:
    n = d.count(w.encode())
    wide = d.count(w.encode('utf-16-le'))
    tag = 'ascii' if n else f'UTF-16 x{wide}' if wide else 'ABSENT'
    print(f'  {w:32} {tag}')
for w in ['VK_EXT_descriptor_indexing', 'VK_KHR_push_descriptor', 'VK_KHR_buffer_device_address',
          'runtimeDescriptorArray', 'descriptorBindingPartiallyBound']:
    print(f'  {w:32} {"present" if d.find(w.encode()) >= 0 else "absent"}')
PY

echo
echo "raw files kept in $WORK"

#!/bin/sh
# The Miyoo app folder, built locally: port/build/app/ConkerNative/ (git-ignored). It holds a program built from
# the ROM's data (the decompilation's data sections): copy it to the card over the local network or with the card
# in the Mac, never anywhere online. No zip is made.
#   tools/miyoo/pack.sh [--dirty]
# The release gates (miyoo64's): every source file tracked and unchanged (--dirty: go on anyway, the
# result is marked as no release), a fresh build, the leak scan (tools/miyoo/leak-scan.py) on the program as
# built and as stripped, the stripped program runs headless under qemu exactly as the unstripped one, no host
# paths or personal data in any file (tools/miyoo/privacy-scan.py, plus build paths), no macOS metadata files,
# and the exact file list printed. Prints PACK OK at the end. SOURCE.txt names this checkout's commit; the release
# zip (tools/miyoo/release-zip.sh, after publish.sh) rewrites it to name the public commit GitHub serves.
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here" || exit 1
dirty=0
[ "${1:-}" = --dirty ] && dirty=1
fail() { echo "pack: $*"; echo "PACK FAILED"; exit 1; }

# 1. every source file tracked and unchanged (the program is the commit's)
changed=$(git status --porcelain --untracked-files=all -- port conker/src conker/include conker/lib conker/conker.us.yaml \
    conker/Makefile conker/ultralib.mk tools/miyoo | grep -v '^.. port/build/')
if [ -n "$changed" ]; then
    echo "$changed" | head -20
    [ $dirty = 1 ] || fail "untracked or changed source files (commit them, or --dirty for a local test)"
    echo "pack: --dirty: NOT A RELEASE"
else
    dirty=0 # nothing changed: a release whatever the flag
fi
commit=$(git rev-parse --short HEAD)

# 2. a fresh build (not the instrumented one)
unset PORT_COVERAGE
mkdir -p port/build   # a fresh clone has no port/build yet
tools/miyoo/port-build.sh > port/build/build.log 2>&1
grep -q "^link OK" port/build/build.log || { tail -20 port/build/build.log; fail "the build failed"; }

# 3. the app folder
app=port/build/app/ConkerNative
rm -rf port/build/app
mkdir -p "$app"
cp port/miyoo/app/ConkerNative/config.json port/miyoo/app/ConkerNative/launch.sh "$app/"
python3 port/miyoo/app/make_icon.py "$app/icon.png" || fail "no icon"
# The program links mupen64plus-rsp-hle (GPL-2.0), so the built program is distributed under the GPL's terms: its
# licence text and where the source is travel with it.
cp port/audio/rsp_hle/LICENSES "$app/LICENSE-GPL-2.0.txt"
cat > "$app/SOURCE.txt" <<EOF
Conker's Bad Fur Day, native Miyoo Mini Plus port. Built from commit $commit of
https://github.com/imaccept2/conker-miyoo-native, which is the complete source of this program.
The program includes mupen64plus-rsp-hle (GPL-2.0; LICENSE-GPL-2.0.txt), so the program as a whole is
distributed under the GNU General Public License version 2. The repository's own code is MIT-licensed, and the
other parts keep their own licences (THIRD_PARTY.md in the repository).
EOF
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -w /src conker-miyoo-gcc \
    arm-linux-gnueabihf-strip --strip-all -R .comment -o "$app/conker" port/build/conker-port.elf || fail "strip failed"
# the sound helper (port/miyoo/conker-audio.c): dynamically linked, so the launcher can preload libpadsp.so into it
docker run --rm --platform linux/amd64 --network none --user "$(id -u):$(id -g)" -v "$here":/src -w /src conker-miyoo-gcc \
    arm-linux-gnueabihf-strip --strip-all -R .comment -o "$app/conker-audio" port/build/conker-audio || fail "helper strip failed"
chmod 755 "$app/conker" "$app/conker-audio" "$app/launch.sh"
chmod 644 "$app/config.json" "$app/icon.png" "$app/LICENSE-GPL-2.0.txt" "$app/SOURCE.txt"
command -v xattr > /dev/null && xattr -cr port/build/app

# 4. the leak scan, as built and as stripped: nothing beyond the 5 known matches (the
#    decompilation's own C data, a digit table, a number table, register names, blanks and text strings); the
#    sound helper holds no ROM data, so any match in it fails
# (0x01a2a66: the same run of text strings as 0x01a2a64, found 2 bytes later when the bytes before it change)
known="0x002bd20 0x002c0e2 0x01a2274 0x01a26f1 0x01a2a64 0x01a2a66"
for p in port/build/conker-port.elf "$app/conker" port/build/conker-audio "$app/conker-audio"; do
    python3 tools/miyoo/leak-scan.py "$p" > port/build/pack-leak.log 2>&1
    new=$(grep -o '^ROM 0x[0-9a-f]*' port/build/pack-leak.log | cut -d' ' -f2 | grep -v -x -F "$(echo $known | tr ' ' '\n')")
    [ -z "$new" ] || { grep -F "$new" port/build/pack-leak.log | cut -c1-160; fail "leak scan: new ROM bytes in $p"; }
done
echo "leak scan: only the $(echo $known | wc -w | tr -d ' ') known matches (the decompilation's own C data)"

# 5. the stripped program runs as the built one (300 retraces headless; same heap hash)
for p in conker-port.elf app/ConkerNative/conker; do
    docker run --rm --platform linux/arm/v7 --network none -v "$here":/src -w /src -e PORT_MAX_SECONDS=300 \
        docker.io/arm32v7/debian:buster-slim "/src/port/build/$p" /src/baserom.us.z64 300 > "port/build/pack-run-$(basename $p).log" 2>&1
done
h1=$(grep "heap hash" port/build/pack-run-conker-port.elf.log); h2=$(grep "heap hash" port/build/pack-run-conker.log)
grep -q "^\[rom\] .*SHA-1 checked" port/build/pack-run-conker.log || fail "the stripped program's run has no [rom] SHA-1 checked line"
[ -n "$h1" ] && [ "$h1" = "$h2" ] || fail "the stripped program's run differs ($h2; built: $h1)"
echo "stripped program: runs headless, $h2"

# 6. no host paths, personal data or metadata files
if [ -f tools/miyoo/privacy-scan.py ]; then   # the maintainer's scanner for personal data; not in the public tree
    python3 tools/miyoo/privacy-scan.py files "$app"/* || fail "personal data in the app folder"
fi
for f in "$app"/*; do
    # host paths (the build container's own /src paths, e.g. an assert's file name, say nothing about the host)
    if LC_ALL=C grep -a -q -E '/Users/|/home/|/private/|/Volumes/|\.claude' "$f"; then fail "a host path in $f"; fi
done
extra=$(find port/build/app -name '.*' -o -name '__MACOSX' | head -5)
[ -z "$extra" ] || fail "metadata files: $extra"
sections=$(docker run --rm --platform linux/amd64 --network none -v "$here":/src -w /src conker-miyoo-gcc \
    sh -c "arm-linux-gnueabihf-readelf -S $app/conker; arm-linux-gnueabihf-readelf -S $app/conker-audio" | grep -c -E '\.debug|\.symtab|\.comment')
[ "$sections" = 0 ] || fail "the program or the helper still has debug, symbol or comment sections"
glibc=$(docker run --rm --platform linux/amd64 --network none -v "$here":/src -w /src conker-miyoo-gcc \
    arm-linux-gnueabihf-readelf -V "$app/conker-audio" | grep -o 'GLIBC_2\.[0-9]*' | sort -t. -k2,2n -u | tail -1)
case $glibc in GLIBC_2.[0-9]|GLIBC_2.1[0-9]|GLIBC_2.2[0-8]) ;; *) fail "the helper needs $glibc (the device has 2.28)";; esac
echo "sound helper: dynamically linked, needs $glibc at most (the device has 2.28)"
echo "no host paths, personal data, metadata files, symbols or debug sections"

# 7. the exact file list
echo "app folder port/build/app/ConkerNative (commit $commit$([ $dirty = 1 ] && echo ', dirty: NOT A RELEASE')), copy to /mnt/SDCARD/App/ConkerNative/:"
(cd port/build/app && find . -type f | sort | while read -r f; do
    printf '  %-28s %9s bytes  %s  sha1 %s\n' "${f#./}" "$(wc -c < "$f" | tr -d ' ')" "$(ls -l "$f" | cut -c1-10)" "$(shasum "$f" | cut -c1-12)"
done)
echo "PACK OK"

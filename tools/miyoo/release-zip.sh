#!/bin/sh
# The release zip for GitHub, in the miyoo64 layout, from pack.sh's app folder:
#   tools/miyoo/release-zip.sh <public commit> [out.zip]      (default port/build/Conker-miyoo.zip)
# Inside: App/ConkerNative/* (port/build/app/ConkerNative, PACK OK first) and
# Roms/PORTS/Shortcuts/Conker's Bad Fur Day.port (port/miyoo/app/), zipped with zip -X -r, no dotfiles.
# SOURCE.txt is rewritten to name the PUBLIC commit, the one GitHub serves (publish.sh prints it; it must be on the
# public branch): pack.sh wrote the local master's id, which no reader of the public repository can find.
# Checks: the privacy scan on every file (when the scanner is here), no host paths, no dotfiles or metadata
# entries in the zip, the leak scan on both binaries (pack.sh's known matches only, read from pack.sh), the entry
# list with sizes and sha1s. Prints the zip's sha1 and ZIP OK. Then:
#   gh release create v1.x <zip> -R imaccept2/conker-miyoo-native --target master --title "..." --notes-file <notes>
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here" || exit 1
fail() { echo "release-zip: $*"; echo "ZIP FAILED"; exit 1; }
commit=${1:-}
out=${2:-port/build/Conker-miyoo.zip}
case $commit in
    [0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]*) ;;
    *) echo "usage: tools/miyoo/release-zip.sh <public commit> [out.zip]"; exit 2 ;;
esac
git rev-parse --verify -q "$commit^{commit}" >/dev/null || fail "no commit $commit here"
git merge-base --is-ancestor "$commit" public || fail "$commit is not on the public branch (publish.sh prints the public id)"
commit=$(git rev-parse --short "$commit")

app=port/build/app/ConkerNative
for f in conker conker-audio launch.sh config.json icon.png LICENSE-GPL-2.0.txt SOURCE.txt; do
    [ -f "$app/$f" ] || fail "no $app/$f (run tools/miyoo/pack.sh first)"
done
shortcut="port/miyoo/app/Conker's Bad Fur Day.port"
[ -f "$shortcut" ] || fail "no $shortcut"

# the layout, in a fresh folder
stage=port/build/zip
rm -rf "$stage"
mkdir -p "$stage/App" "$stage/Roms/PORTS/Shortcuts"
cp -R "$app" "$stage/App/ConkerNative"
cp "$shortcut" "$stage/Roms/PORTS/Shortcuts/"
src="$stage/App/ConkerNative/SOURCE.txt"
sed "s/^\(Conker's Bad Fur Day, native Miyoo Mini Plus port\. Built from commit \)[0-9a-f]* of$/\1$commit of/" "$src" > "$src.new" \
    && mv "$src.new" "$src" || fail "cannot rewrite SOURCE.txt"
grep -q "Built from commit $commit of" "$stage/App/ConkerNative/SOURCE.txt" || fail "SOURCE.txt: the commit line was not rewritten"
find "$stage" -name '.*' -o -name '__MACOSX' | grep -q . && fail "dotfiles in the layout"
command -v xattr > /dev/null && xattr -cr "$stage"
chmod 755 "$stage/App/ConkerNative/conker" "$stage/App/ConkerNative/conker-audio" "$stage/App/ConkerNative/launch.sh"

# the checks on the files as they go in
if [ -f tools/miyoo/privacy-scan.py ]; then
    find "$stage" -type f -exec python3 tools/miyoo/privacy-scan.py files {} + || fail "personal data in the zip's files"
fi
find "$stage" -type f | while IFS= read -r f; do   # (file names with spaces: the shortcut's)
    if LC_ALL=C grep -a -q -E '/Users/|/home/|/private/|/Volumes/|\.claude' "$f"; then echo "release-zip: a host path in $f"; exit 1; fi
done || fail "a host path in the zip's files"
known=$(sed -n 's/^known="\(.*\)"$/\1/p' tools/miyoo/pack.sh)
[ -n "$known" ] || fail "pack.sh's known leak-scan matches not found"
for p in "$stage/App/ConkerNative/conker" "$stage/App/ConkerNative/conker-audio"; do
    python3 tools/miyoo/leak-scan.py "$p" > port/build/zip-leak.log 2>&1
    new=$(grep -o '^ROM 0x[0-9a-f]*' port/build/zip-leak.log | cut -d' ' -f2 | grep -v -x -F "$(echo $known | tr ' ' '\n')")
    [ -z "$new" ] || { grep -F "$new" port/build/zip-leak.log | cut -c1-160; fail "leak scan: new ROM bytes in $p"; }
done
echo "leak scan: only the known matches (the decompilation's own C data)"

# the zip (-X: no extra file attributes; dotfiles left out, and checked below)
rm -f "$out"
outabs=$(cd "$(dirname "$out")" && pwd)/$(basename "$out")
(cd "$stage" && zip -X -r -q "$outabs" App Roms -x '.*' '*/.*') || fail "zip failed"
entries=$(unzip -Z1 "$out")
echo "$entries" | grep -q -E '(^|/)\.|__MACOSX' && fail "a dotfile or metadata entry in the zip"
[ "$(echo "$entries" | grep -c -v '/$')" = 8 ] || fail "expected 8 files in the zip, got: $entries"
echo "$entries" | grep -q "^Roms/PORTS/Shortcuts/Conker's Bad Fur Day.port$" || fail "no shortcut in the zip"
echo "zip $out (SOURCE.txt names commit $commit):"
(cd "$stage" && find . -type f | sort | while read -r f; do
    printf '  %-48s %9s bytes  %s  sha1 %s\n' "${f#./}" "$(wc -c < "$f" | tr -d ' ')" "$(ls -l "$f" | cut -c1-10)" "$(shasum "$f" | cut -c1-12)"
done)
echo "zip sha1 $(shasum "$out" | cut -c1-40)"
echo "ZIP OK"

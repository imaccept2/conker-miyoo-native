#!/bin/sh
# The device check : run one replay on the Miyoo itself, headless, with its
# reference shot frames, and compare each shot's SHA-1 with the reference's (a native PPM and a reference PPM are
# byte-identical when their pictures are).
#   tools/miyoo/device-check.sh [replay]     default chapter1; runs port/build/conker-port.elf (stripped copy)
#   DEVICE_COLLECT=1 tools/miyoo/device-check.sh [replay]   only waits for and compares a run already started
#   CONKER_RAM_IMAGES=colour tools/miyoo/device-check.sh: as the gate (no depth written; the replays follow the reference).
# Reaches the device only over SSH on the local network: host alias conker-miyoo-key (key login, when
# tools/miyoo/device-sshd.sh runs on the device) or else conker-miyoo in ~/.ssh/config (the address lives only there
# and in ~/.config/conker-miyoo/device.env), through the shared connection opened by hand (ssh -fN conker-miyoo);
# tools/miyoo/device-host.sh picks it. Files on the device: /mnt/SDCARD/Conker/devcheck/ only. The ROM is taken from the
# card when a copy with the right SHA-1 (any byte order) is already there, else copied over SSH to that folder.
set -eu
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
r=${1:-chapter1}
host=$(tools/miyoo/device-host.sh)
dev=/mnt/SDCARD/Conker/devcheck
ref=$HOME/.cache/conker-ref
if [ "$r" = chapter1 ]; then d=$ref/out-replay1; else d=$ref/out-chapters/$r; fi
on() { ssh -o BatchMode=yes -o ConnectTimeout=10 "$host" "$@"; }
on true 2>/dev/null || { echo "device: no SSH connection (open it: ssh -fN $host)"; exit 2; }
shots=$(ls "$d" | sed -n 's/^shot_0*\([0-9][0-9]*\)\.ppm$/\1/p' | sort -n | tr '\n' ',' | sed 's/,$//')
last=$(echo "$shots" | tr ',' '\n' | tail -1)
vis=$((last * 21 / 10 + 300))
out=port/build/device-$r
mkdir -p "$out"
if [ "${DEVICE_COLLECT:-0}" != 1 ]; then
    rm -f "$out"/*
    docker run --rm --platform linux/amd64 --network none -v "$here":/src -w /src conker-miyoo-gcc \
        arm-linux-gnueabihf-strip -o port/build/conker-port.strip.elf port/build/conker-port.elf
    on "mkdir -p $dev && rm -rf $dev/out-$r && mkdir -p $dev/out-$r"
    on "cat > $dev/conker-port.elf && chmod +x $dev/conker-port.elf" < port/build/conker-port.strip.elf
    on "cat > $dev/$r.txt" < "tools/miyoo/replays/$r.txt"
    save=
    if [ -f "$d/eeprom-in.bin" ]; then
        on "cat > $dev/out-$r/eeprom.bin" < "$d/eeprom-in.bin"
        save="PORT_SAVE=$dev/out-$r/eeprom.bin"
    fi
    # The ROM's SHA-1 in each byte order (.z64 big-endian, .v64 byte-swapped, .n64 word-swapped).
    hashes=$(python3 - baserom.us.z64 <<'EOF'
import hashlib, sys
b = open(sys.argv[1], 'rb').read()
v = bytearray(b); v[0::2], v[1::2] = b[1::2], b[0::2]
n = bytearray(b); n[0::4], n[1::4], n[2::4], n[3::4] = b[3::4], b[2::4], b[1::4], b[0::4]
print(' '.join(hashlib.sha1(x).hexdigest() for x in (b, bytes(v), bytes(n))))
EOF
)
    rom=$(on "for f in $dev/rom.z64 /mnt/SDCARD/Roms/N64/*; do [ -f \"\$f\" ] && [ \$(wc -c < \"\$f\") = 67108864 ] && echo \"\$(sha1sum \"\$f\" | cut -d' ' -f1) \$f\"; done; true" |
        awk -v h="$hashes" 'BEGIN{split(h,a," ")} $1==a[1]||$1==a[2]||$1==a[3]{sub(/^[^ ]* /,""); print; exit}')
    if [ -z "$rom" ]; then
        echo "device: copying the ROM over SSH to $dev/rom.z64"
        on "cat > $dev/rom.z64" < baserom.us.z64
        rom=$dev/rom.z64
    fi
    echo "device: ROM $rom; replay $r, $vis retraces, shots $shots"
    qrom=$(printf "%s" "$rom" | sed "s/'/'\\\\''/g")   # quoted for the device's shell
    on "cd $dev && rm -f out-$r/done && (env PORT_OUT=$dev/out-$r PORT_INPUT=$dev/$r.txt PORT_SHOT=$shots \
        PORT_MAX_SECONDS=14400 $save ${CONKER_RAM_IMAGES:+CONKER_RAM_IMAGES=$CONKER_RAM_IMAGES} ./conker-port.elf '$qrom' $vis > out-$r/run.log 2>&1; echo \$? > out-$r/done) \
        </dev/null >/dev/null 2>&1 &"
fi
# Wait (the run goes on on the device if the connection drops; collect it later with DEVICE_COLLECT=1).
miss=0
while :; do
    if s=$(on "cat $dev/out-$r/done 2>/dev/null || echo running" 2>/dev/null); then
        miss=0
        [ "$s" = running ] || break
    else
        miss=$((miss + 1))
        [ $miss -lt 20 ] || { echo "device: lost the SSH connection; collect later with DEVICE_COLLECT=1"; exit 3; }
    fi
    sleep 30
done
on "cat $dev/out-$r/run.log" > "$out/run.log"
echo "device: exit $s; $(grep -m1 '^\[rom\]' "$out/run.log" || echo 'no [rom] line')"
on "cd $dev/out-$r && sha1sum *.ppm *.bin 2>/dev/null; true" > "$out/device.sha1"
fail=0
[ "$s" = 0 ] || fail=1
for f in "$d"/shot_*.ppm; do
    b=$(basename "$f")
    want=$(shasum "$f" | cut -d' ' -f1)
    got=$(awk -v b="$b" '$2==b{print $1}' "$out/device.sha1")
    if [ "$got" = "$want" ]; then echo "device: $r $b identical"
    elif [ -z "$got" ]; then echo "device: FAIL $r $b: no shot"; fail=1
    else
        echo "device: DIFF $r $b"; fail=1
        on "cat $dev/out-$r/$b" > "$out/$b"
    fi
done
if [ -f "$d/eeprom-out.bin" ]; then
    if [ "$(awk '$2=="eeprom.bin"{print $1}' "$out/device.sha1")" = "$(shasum "$d/eeprom-out.bin" | cut -d' ' -f1)" ]; then
        echo "device: $r save written back identical"
    else echo "device: FAIL $r save written back differs"; fail=1; fi
fi
[ $fail = 0 ] && echo "DEVICE OK" || echo "DEVICE FAILED"
exit $fail

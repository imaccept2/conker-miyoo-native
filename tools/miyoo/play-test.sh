#!/bin/sh
# Play mode under qemu (no device): the port with PORT_PLAY=1 (real time, every frame drawn and shown), the
# framebuffer stand-in PORT_FB (a plain file, no ioctls) and the log PORT_LOG, on the ARM test runner.
#   tools/miyoo/play-test.sh <VIs> [NAME=value ...]      e.g. PORT_SHOT=300,600 PORT_INPUT=tools/miyoo/replays/chapter1.txt
#   PLAY_TERM_AFTER=<seconds>: send SIGTERM after that long (the clean exit: the log must say "screen restored").
#   PLAY_STOP_FRAME=<n>: send SIGTERM once the game has drawn n frames (e.g. a replay's last frame).
#   PLAY_HELPER=1: the sound through the FIFO and the helper, as on the device (tools/miyoo/audio-helper-test.sh);
#   PLAY_HELPER_ARGS: the helper's options (e.g. --no-declick).
#   PLAY_SLEEP=<after>:<seconds>: Onion's sleep and wake: after that many seconds SIGSTOP to the game (and the
#   helper), SIGCONT to both that many seconds later. PLAY_TERM_STOP=<after>:<seconds>: SIGTERM then at once SIGSTOP
#   (a quit frozen by a sleep), SIGCONT later: the watchdog must count running time only.
#   PLAY_SCREEN_OFF=<after>:<seconds>: the screen off (the backlight's stand-in file out-play/screen, named by
#   PORT_SCREEN_STATE, reads 0) after that many seconds, on again that many seconds later: the game must pause.
#   The in-game menu: PORT_EVDEV=/src/<events> (port/tools/pad_tools.py evdev --menu-at/--quit-at), PORT_MENU_SHOT=1.
# Output in port/build/out-play: play.log (PORT_LOG), fb.bin (the stand-in), shot_<frame>.ppm and fb_<frame>.ppm
# for each PORT_SHOT frame; then port/tools/fb_check.py checks each shown page against the renderer's picture.
# The virtual clock follows real time here, so the run takes at least VIs / 60 seconds.
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
vis=$1; shift
out=$here/port/build/out-play
rm -rf "$out"; mkdir -p "$out"
name=conker-play-test-$$
envs="-e PORT_PLAY=1 -e PORT_FB=/src/port/build/out-play/fb.bin -e PORT_LOG=/src/port/build/out-play/play.log"
envs="$envs -e PORT_OUT=/src/port/build/out-play -e PORT_MAX_SECONDS=${PORT_MAX_SECONDS:-3600}"
if [ -n "${PLAY_SCREEN_OFF:-}" ]; then
    echo 1 > "$out/screen"
    envs="$envs -e PORT_SCREEN_STATE=/src/port/build/out-play/screen"
fi
for kv in "$@"; do
    case $kv in
    PORT_INPUT=*)
        f=${kv#PORT_INPUT=}
        f=$(cd "$(dirname "$f")" && pwd)/$(basename "$f")
        envs="$envs -v $f:/input.txt:ro -e PORT_INPUT=/input.txt" ;;
    *) envs="$envs -e $kv" ;;
    esac
done
game="/src/port/build/conker-port.elf /src/baserom.us.z64 $vis"
helper=
if [ "${PLAY_HELPER:-0}" = 1 ]; then
    # the sound through a FIFO and the helper (port/miyoo/conker-audio.c), as the launcher does; the helper's device
    # is a stand-in file, out-play/helper.raw (ioctls skipped; its silence listed in helper.raw.gaps), its log
    # out-play/helper.log. A SIGTERM to the container is passed on to the game; the helper ends with the FIFO.
    envs="$envs -e PORT_DSP=/tmp/conker-audio.fifo"
    helper="mkfifo /tmp/conker-audio.fifo || exit 1
        /src/port/build/conker-audio ${PLAY_HELPER_ARGS:-} --dsp /src/port/build/out-play/helper.raw /tmp/conker-audio.fifo \
            2>/src/port/build/out-play/helper.log & h=\$!"
fi
stops=
if [ -n "${PLAY_SLEEP:-}" ]; then # as Onion's keymon: SIGSTOP to every program, SIGCONT to each on wake
    stops="( sleep ${PLAY_SLEEP%%:*}; kill -STOP \$g \${h:-}; echo \"play-test: SIGSTOP\"
             sleep ${PLAY_SLEEP#*:}; kill -CONT \${h:-} \$g; echo \"play-test: SIGCONT\" ) &"
elif [ -n "${PLAY_TERM_STOP:-}" ]; then
    stops="( sleep ${PLAY_TERM_STOP%%:*}; kill -TERM \$g; kill -STOP \$g \${h:-}; echo \"play-test: SIGTERM, SIGSTOP\"
             sleep ${PLAY_TERM_STOP#*:}; kill -CONT \${h:-} \$g; echo \"play-test: SIGCONT\" ) &"
fi
if [ -n "$helper$stops" ]; then
    set -- sh -c "$helper
        $game & g=\$!
        $stops
        trap 'kill -TERM \$g' TERM INT
        rc=0; while kill -0 \$g 2>/dev/null; do wait \$g; rc=\$?; done # a stop ends a wait early
        echo \"play-test: game exit \$rc\"; wait"
else
    set -- $game
fi
docker run --rm --name "$name" --platform linux/arm/v7 --network none -v "$here":/src -w /src $envs \
    docker.io/arm32v7/debian:buster-slim "$@" >"$out/stdout.txt" 2>&1 &
pid=$!
if [ -n "${PLAY_SCREEN_OFF:-}" ]; then # as keymon's standby with /tmp/stay_awake: the screen off, no SIGSTOP
    ( sleep "${PLAY_SCREEN_OFF%%:*}"; echo 0 > "$out/screen"; echo "play-test: screen off"
      sleep "${PLAY_SCREEN_OFF#*:}"; echo 1 > "$out/screen"; echo "play-test: screen on" ) &
fi
if [ -n "${PLAY_TERM_AFTER:-}" ]; then
    sleep "$PLAY_TERM_AFTER"
    docker kill --signal=TERM "$name" >/dev/null 2>&1 && echo "play-test: SIGTERM sent after $PLAY_TERM_AFTER s"
elif [ -n "${PLAY_STOP_FRAME:-}" ]; then
    # the report lines ("[play] <s> s, frame <n>: ...") come every 5 s: SIGTERM once a frame number reaches it
    while kill -0 $pid 2>/dev/null; do
        sleep 5
        n=$(sed -n 's/^\[play\] [0-9]* s, frame \([0-9]*\):.*/\1/p' "$out/play.log" 2>/dev/null | tail -1)
        if [ -n "$n" ] && [ "$n" -ge "$PLAY_STOP_FRAME" ]; then
            docker kill --signal=TERM "$name" >/dev/null 2>&1 && echo "play-test: SIGTERM sent at frame $n"
            break
        fi
    done
fi
wait $pid
echo "play-test: exit $?"
grep -h 'play-test' "$out/stdout.txt"
grep -h '^\[rom\]\|FATAL\|signal\|screen\|watchdog\|wake\|menu\|stopped\|helper' "$out/play.log" | grep -v 'menu\] picture' | head -24
grep -h '^\[play\] [0-9]' "$out/play.log" | tail -2
grep -h '^\[port\] [0-9]* VIs' "$out/play.log"
ls "$out"/fb_*.ppm >/dev/null 2>&1 && python3 "$here/port/tools/fb_check.py" "$out"
exit 0

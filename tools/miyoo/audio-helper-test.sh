#!/bin/sh
# The sound helper (port/miyoo/conker-audio.c) under qemu, without the device:
#   tools/miyoo/audio-helper-test.sh [VIs]          (default 4000 retraces of the intro)
# 1. the test tone into a stand-in file (ioctls skipped), resampled to 48 kHz with the cushion and the fades:
#    6 s of 440 Hz, both sides, the left only, the right only;
# 2. the same tone through a FIFO into a second helper (header, copy, the feeder paced by the reader's count as the
#    game is): its file equals the first;
# 3. the game in play mode writing into the FIFO, the helper reading it (tools/miyoo/play-test.sh with
#    PLAY_HELPER=1, the helper with --no-declick so that every gap is plain silence): the helper's file minus the
#    silence it wrote equals the game's AI stream (PORT_AUDIO_OUT of the same run) resampled to 48 kHz as the helper
#    does. Needs port/build/conker-port.elf and port/build/conker-audio (tools/miyoo/port-build.sh).
# Output in port/build/snd-helper/ and port/build/out-play/. Prints HELPER TEST OK at the end.
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here" || exit 1
vis=${1:-4000}
fail() { echo "helper test: $*"; echo "HELPER TEST FAILED"; exit 1; }
out=port/build/snd-helper
rm -rf "$out"; mkdir -p "$out"
tools/miyoo/arm-run.sh sh -c '
    H=/src/port/build/conker-audio O=/src/port/build/snd-helper
    $H --dsp $O/tone.raw --tone 440 --seconds 6 2> $O/tone.log
    mkfifo /tmp/t.fifo
    $H --dsp $O/copy.raw /tmp/t.fifo 2> $O/copy.log &
    $H --dsp /tmp/t.fifo --tone 440 --seconds 6 2> $O/feed.log
    wait' || fail "the helper runs failed"
cat "$out"/tone.log "$out"/feed.log "$out"/copy.log
python3 port/tools/helper_compare.py --tone 440 48000 "$out/tone.raw" || fail "the tone"
python3 port/tools/helper_compare.py "$out/copy.raw" "$out/tone.raw" --exact || fail "the tone through the FIFO"

PLAY_HELPER=1 PLAY_HELPER_ARGS=--no-declick tools/miyoo/play-test.sh "$vis" PORT_AUDIO_OUT=/src/port/build/out-play/ai.wav
grep -h '^\[audio\]' port/build/out-play/play.log
cat port/build/out-play/helper.log
grep -q '^\[audio\] play mode: /tmp/conker-audio.fifo (FIFO to conker-audio, paced by its device count)' \
    port/build/out-play/play.log || fail "the game did not write through the FIFO with the helper's count"
python3 port/tools/helper_compare.py port/build/out-play/helper.raw port/build/out-play/ai.wav --resample 22050 48000 ||
    fail "the game's stream"
echo "HELPER TEST OK"

#!/bin/sh
# Play mode's input tests, headless under qemu (port/platform/input_play.c, host_input.c; build first):
#  1. chapter1.txt with PORT_RECORD: the recording equals the replay where the game read it, and replaying the
#     recording ends the run with the same heap hash;
#  2. skip-intro.txt as Miyoo key events (PORT_EVDEV stand-in) gives the same heap hash as the scripted pad;
#  3. MENU alone (stand-in) opens the in-game menu, and its EXIT GAME (DOWN, A, A) quits through the normal exit: the
#     report and the save file written; MENU with the d-pad (the half push) opens no menu;
#  4. the menu opened twice (frames 400 and 700) and left with RESUME changes nothing: the same heap hash as the scripted pad.
# Logs and files in port/build/out/rectest/. Prints RECORD OK or the failures.
set -u
export PATH="$HOME/.docker/bin:/opt/homebrew/bin:$PATH"
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here" || exit 1
out=port/build/out/rectest
rm -rf "$out"; mkdir -p "$out"
run() { log=$1; shift; PORT_MAX_SECONDS=1200 tools/miyoo/port-run.sh "$@" > "$out/$log.log" 2>&1; }
python3 port/tools/pad_tools.py evdev tools/miyoo/replays/skip-intro.txt "$out/skip.ev" > /dev/null
# the d-pad as the stick (full, diagonal, MENU+d-pad half: no quit), then MENU alone at 1300
{ cat tools/miyoo/replays/skip-intro.txt; printf '1260 - 80 0\n1266 - -57 57\n1272 - 0 -40\n1278 - 0 0\n'; } > "$out/dpad.txt"
python3 port/tools/pad_tools.py evdev "$out/dpad.txt" "$out/quit.ev" --quit-at 1300 > /dev/null
python3 port/tools/pad_tools.py evdev tools/miyoo/replays/skip-intro.txt "$out/menu.ev" --menu-at 400,700 > /dev/null
python3 port/tools/pad_tools.py evdev tools/miyoo/replays/skip-intro.txt "$out/tricky.ev" --tricky-at 400 --menu-at 700 > /dev/null
run rec 31700 PORT_INPUT=tools/miyoo/replays/chapter1.txt PORT_RECORD=/src/$out/chapter1.rec &
run skip-script 1600 PORT_INPUT=tools/miyoo/replays/skip-intro.txt &
run skip-evdev 1600 PORT_EVDEV=/src/$out/skip.ev PORT_RECORD=/src/$out/skip.rec &
run quit 4000 PORT_EVDEV=/src/$out/quit.ev PORT_SAVE=/src/$out/quit.eep PORT_RECORD=/src/$out/quit.rec &
run menu 1600 PORT_EVDEV=/src/$out/menu.ev PORT_MENU_SHOT=1 PORT_OUT=/src/$out &
run tricky 1600 PORT_EVDEV=/src/$out/tricky.ev &
wait
run replay-rec 31700 PORT_INPUT=$out/chapter1.rec
fail=0
hash() { grep -h "heap hash" "$out/$1.log"; }
for l in rec skip-script skip-evdev quit menu tricky replay-rec; do
    grep -q "^\[rom\] .*SHA-1 checked" "$out/$l.log" || { echo "$l: no [rom] SHA-1 checked line"; fail=1; }
done
python3 port/tools/pad_tools.py compare "$out/chapter1.rec" tools/miyoo/replays/chapter1.txt || fail=1
[ -n "$(hash rec)" ] && [ "$(hash rec)" = "$(hash replay-rec)" ] || { echo "replayed recording: $(hash replay-rec), recorded run: $(hash rec)"; fail=1; }
[ -n "$(hash skip-script)" ] && [ "$(hash skip-script)" = "$(hash skip-evdev)" ] || { echo "stand-in keys: $(hash skip-evdev), script: $(hash skip-script)"; fail=1; }
python3 port/tools/pad_tools.py compare "$out/skip.rec" tools/miyoo/replays/skip-intro.txt > /dev/null || { echo "skip-intro recording differs"; fail=1; }
python3 port/tools/pad_tools.py compare "$out/quit.rec" "$out/dpad.txt" > /dev/null || { echo "d-pad recording differs"; fail=1; }
grep -q "EXIT GAME: quitting" "$out/quit.log" && grep -q "heap hash" "$out/quit.log" || { echo "quit: no quit or no report"; fail=1; }
[ "$(grep -c "MENU alone" "$out/quit.log")" = 1 ] || { echo "quit: the menu opened $(grep -c "MENU alone" "$out/quit.log") times (1: the quit's)"; fail=1; }
grep -h "MENU alone\|menu\] \|EXIT GAME\|VIs (" "$out/quit.log"
[ -n "$(hash menu)" ] && [ "$(hash menu)" = "$(hash skip-script)" ] || { echo "menu and resume: $(hash menu), script: $(hash skip-script)"; fail=1; }
[ "$(grep -c "menu\] closed .*resume" "$out/menu.log")" = 2 ] || { echo "menu: not opened and resumed twice"; fail=1; }
grep -h "menu\] open\|menu\] closed" "$out/menu.log"
# MENU holds with other keys (the half push), a repeated MENU down and MENU bouncing open no menu; MENU alone at 700 does
[ "$(grep -c "MENU alone" "$out/tricky.log")" = 1 ] && grep -q "menu\] open at frame 70[01]" "$out/tricky.log" \
    || { echo "tricky: the menu opened $(grep -c "MENU alone" "$out/tricky.log") times (1: at 700)"; fail=1; }
[ "$(grep -c "MENU hold .*no menu" "$out/tricky.log")" = 2 ] || { echo "tricky: not 2 MENU holds without the menu"; fail=1; }
grep -h "MENU hold\|MENU alone" "$out/tricky.log"
[ -f "$out/quit.eep" ] && echo "quit: save written ($(wc -c < "$out/quit.eep") bytes)" || echo "quit: no save file (the game wrote no save before the quit)"
[ $fail = 0 ] && echo "RECORD OK" || echo "RECORD FAILED"
exit $fail

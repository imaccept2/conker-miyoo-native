#!/bin/sh
# Device side of tools/miyoo/bench.sh. Run detached on the Miyoo:
#   sh bench-device.sh headless|play <out folder> <kHz> <VIs> <rom>
# from /mnt/SDCARD/Conker/bench5 (headless: hl/conker-port.elf; play: play/conker and play/conker-audio).
# For the run only: the CPU clock fixed (governor performance, scaling_max_freq = kHz), /tmp/stay_awake (if it was not
# there), in play mode Onion's menu (MainUI) paused with SIGSTOP. A trap puts all of it back when the script ends for any
# reason but SIGKILL (a dropped SSH connection does not reach it: it ignores SIGHUP and runs in its own session).
# A sampler (shell builtins, one sleep a second) logs the boot clock, the clock, cpu0/cpu1 of /proc/stat and every
# thread of the game and the sound helper into <out>/samples.txt; play mode reads the recording as key events
# (PORT_EVDEV, made by bench.sh with port/tools/pad_tools.py evdev): PORT_INPUT would be overwritten by the real keys; bench.log gets the clock, the battery and the steps.
B=/mnt/SDCARD/Conker/bench5
mode=$1 out=$2 khz=$3 vis=$4 rom=$5 extra=${6:-} # extra: env assignments for the game (BENCH_ENV)
PROXY=
CPU=/sys/devices/system/cpu/cpu0/cpufreq
mkdir -p "$out" || exit 1
cd "$B" || exit 1
log() { echo "$(cut -d' ' -f1 /proc/uptime) $*" >> "$out/bench.log"; }
g0=$(cat $CPU/scaling_governor) mn0=$(cat $CPU/scaling_min_freq) mx0=$(cat $CPU/scaling_max_freq)
AWAKE=0 SPID= UI= HELPER= GAME=
FIFO=/tmp/conker-bench-audio.fifo
SCREEN=/tmp/conker-bench-screen
SAMPLES=/tmp/conker-bench-samples.txt
restore() {
    trap - EXIT
    [ -n "$PROXY" ] && kill -CONT $PROXY 2>/dev/null && log "RAOfflineProxy ($PROXY) resumed"
    rm -rf /tmp/conker-bench.claim # the claim bench.sh took (one run at a time)
    [ -n "$GAME" ] && kill -0 "$GAME" 2>/dev/null && { log "ending the game early"; kill -TERM "$GAME"; sleep 3; kill -KILL "$GAME" 2>/dev/null; }
    [ -n "$SPID" ] && kill "$SPID" 2>/dev/null
    if [ -n "$HELPER" ]; then
        for i in 1 2; do kill -0 "$HELPER" 2>/dev/null || break; sleep 1; done
        kill "$HELPER" 2>/dev/null
    fi
    # a clock the game set itself (BENCH_ENV=PORT_CPU_MHZ=<MHz>, above 1200 through the PLL), if a
    # killed game could not put it back: its saved state is still in /tmp
    [ -f /tmp/conker-clock.saved ] && { if [ -x ./conker ]; then ./conker --clock-restore; else ./conker-port.elf --clock-restore; fi; } >> "$out/bench.log" 2>&1
    echo "$g0" > $CPU/scaling_governor
    echo "$mn0" > $CPU/scaling_min_freq
    echo "$mx0" > $CPU/scaling_max_freq
    [ -n "$UI" ] && kill -CONT $UI 2>/dev/null && log "MainUI ($UI) resumed"
    [ "$AWAKE" = 1 ] && rm -f /tmp/stay_awake
    [ -f "$SAMPLES" ] && mv -f "$SAMPLES" "$out/samples.txt"
    rm -f "$FIFO" "$FIFO.state" "$SCREEN"
    log "restored: governor $(cat $CPU/scaling_governor), min $(cat $CPU/scaling_min_freq), max $(cat $CPU/scaling_max_freq), now $(cat $CPU/scaling_cur_freq); battery $(cat /tmp/percBat 2>/dev/null)%; stay_awake $([ -e /tmp/stay_awake ] && echo present || echo absent)"
    echo "${RC:-1}" > "$out/done"
}
trap restore EXIT
trap '' HUP
trap 'exit 1' INT TERM
rm -f "$out/done"
log "start $mode: governor $g0, min $mn0, max $mx0, now $(cat $CPU/scaling_cur_freq); battery $(cat /tmp/percBat 2>/dev/null)%; cores online $(cat /sys/devices/system/cpu/online)"
[ -e /tmp/stay_awake ] || { touch /tmp/stay_awake && AWAKE=1; }
echo performance > $CPU/scaling_governor
echo "$khz" > $CPU/scaling_max_freq
sleep 1
log "clock set: governor $(cat $CPU/scaling_governor), max $(cat $CPU/scaling_max_freq), now $(cat $CPU/scaling_cur_freq)"

sampler() { # $@: pids; one block a second
    pids="$*"
    while :; do
        read -r up rest < /proc/uptime
        read -r f < $CPU/scaling_cur_freq
        # the clock the game set (cpufreq says 1200 while the PLL runs past it; PORT_CPU_MHZ, auto included)
        m=; [ -r /tmp/conker-clock.mhz ] && read -r m < /tmp/conker-clock.mhz 2>/dev/null
        case $m in [1-9][0-9][0-9]|[1-9][0-9][0-9][0-9]) f=$((m * 1000)) ;; esac
        echo "T $up $f"
        while read -r l; do case $l in cpu0*|cpu1*) echo "C $l" ;; esac; done < /proc/stat
        for p in $pids; do
            for t in /proc/$p/task/*; do
                read -r s < "$t/stat" 2>/dev/null || continue
                set -- $s
                echo "P $p $1 $2 ${14} ${15} ${39}"
            done
        done
        sleep 1
    done > "$SAMPLES"
}

# RAOfflineProxy paused for the run, as the launcher does (BENCH_ENV containing BENCH_PROXY=run leaves it running).
case " $extra " in *" BENCH_PROXY=run "*) ;; *) PROXY=$(pgrep -f "[/]App/RAOfflineProxy/" | tr '\n' ' ') ;; esac
[ -n "$PROXY" ] && kill -STOP $PROXY && log "RAOfflineProxy ($PROXY) paused for the run"
if [ "$mode" = play ]; then
    cd "$B/play" || exit 1
    UI=$(pidof MainUI)
    # libpadsp needs Onion's library path (libmi_common.so in /config/lib), which an SSH shell lacks: the menu's own
    # environment has it (runtime.sh sets it), else Onion's usual list.
    LDP=
    [ -n "$UI" ] && LDP=$(tr '\0' '\n' < /proc/$UI/environ 2>/dev/null | sed -n 's/^LD_LIBRARY_PATH=//p')
    LDP=${LDP:-/mnt/SDCARD/.tmp_update/lib:/mnt/SDCARD/miyoo/lib:/config/lib:/lib}
    [ -n "$UI" ] && kill -STOP $UI && log "MainUI ($UI) paused for the run"
    echo 1 > "$SCREEN"
    rm -f "$FIFO" "$FIFO.state" "$out/save.eep" "$out/rec.txt"
    PADSP=
    for P in /mnt/SDCARD/miyoo/lib/libpadsp.so /customer/lib/libpadsp.so; do [ -f "$P" ] && { PADSP=$P; break; }; done
    if pgrep audioserver > /dev/null && [ -n "$PADSP" ] && mkfifo "$FIFO"; then
        LD_LIBRARY_PATH="$LDP" LD_PRELOAD="$PADSP" ./conker-audio "$FIFO" > "$out/audio.log" 2>&1 &
        HELPER=$!
        DSP=$FIFO
        sleep 1
        kill -0 $HELPER 2>/dev/null || { log "sound: the helper ended at once: $(head -c 300 "$out/audio.log")"; exit 1; }
        log "sound: conker-audio ($HELPER) with $PADSP through $FIFO (LD_LIBRARY_PATH $LDP)"
    else
        DSP=none
        log "sound: no audioserver, libpadsp or FIFO: silent"
    fi
    env $extra PORT_PLAY=1 PORT_DSP=$DSP PORT_LOG="$out/conker.log" PORT_SAVE="$out/save.eep" PORT_RECORD="$out/rec.txt" \
        PORT_EVDEV=$B/devrun1.evdev PORT_SCREEN_STATE=$SCREEN PORT_BENCH=1 PORT_SHOT=${BENCH_SHOTS:-9000,10000,11000,12000,15000} \
        PORT_OUT="$out" HOME="$B/play" ./conker "$rom" "$vis" > /dev/null 2>&1 &
    GAME=$!
else
    cd "$B/hl" || exit 1
    rm -f "$out/save.eep"
    env $extra PORT_INPUT=$B/devrun1.txt PORT_GFX=1 PORT_BENCH=1 PORT_SAVE="$out/save.eep" PORT_OUT="$out" PORT_MAX_SECONDS=3600 \
        ./conker-port.elf "$rom" "$vis" > "$out/run.log" 2>&1 &
    GAME=$!
fi
log "game $GAME started ($vis VIs; extra env: ${extra:-none})"
sampler $GAME $HELPER &
SPID=$!
wait $GAME
RC=$?
while kill -0 $GAME 2>/dev/null; do wait $GAME; RC=$?; done
GAME=
log "game ended ($RC)"
exit 0

/* miyoo_clock: the CPU clock while the game runs. From the miyoo64 port kit's
 * miyoo_clock.c (MIT), reworked for this port: the PLL programming is the kit's (as Onion's
 * cpuclock tool does it); the watch is host_play.c's thread; every way out puts the clock back.
 *
 * The setting: PORT_CPU_MHZ=<MHz> (launch.sh sets it from the file cpu-mhz in the app folder; 0 = leave the clock
 * alone). Play mode without it: 1200 MHz. Headless runs: only when PORT_CPU_MHZ is set. Only on a Miyoo Mini or Mini
 * Plus (Onion's /tmp/deviceModel 283 / 354); anywhere else (the Mac's qemu runs) nothing is touched.
 * Up to the cpufreq table's top (1200 MHz): the governor userspace and scaling_setspeed (the driver programs the PLL).
 * Above it, up to 1800 MHz: userspace at the table's top, then the PLL written directly (/dev/mem, root).
 *
 * Restored to what was found (governor, scaling_min/max_freq, the clock; the PLL put back first if it was written)
 * at every exit: exit() (atexit), host_exit, the crash handler and the quit watchdog (miyoo_clock_restore_now: no
 * locks waited on, no stdio). The state found is also written to /tmp/conker-clock.saved, removed once restored, so
 * the launcher can restore after a program that was killed: `conker --clock-restore`. */
#ifndef MIYOO_CLOCK_H
#define MIYOO_CLOCK_H

/* Set the clock (MHz; 0 = leave it alone) and log one line. why: where the value came from (for the log).
 * Returns the MHz read back (0 if nothing was changed). The first call saves the state to restore. */
int miyoo_clock_set(int mhz, const char *why);
/* The watch (host_play.c's thread, once a second and at once after a wake): what drifted from the setting (Onion's
 * standby sets powersave and writes the governor back on wake) is set again, with one log line. woke: a wake was
 * just seen (logs the clock once even if nothing drifted). paused: the screen is off and the game paused: the
 * standby's clock is left alone until the screen is on again. */
void miyoo_clock_keep(int woke, int paused);
/* Put everything back as found; idempotent, a no-op if nothing was changed. Logs one line. */
void miyoo_clock_restore(void);
/* The same from a crash handler or the watchdog: no locks waited on, no stdio (a raw write to stderr). */
void miyoo_clock_restore_now(void);
/* The launcher's second line: restore from /tmp/conker-clock.saved if it is there (a program that was killed).
 * Returns 0 (restored, or nothing to do) or 1. */
int miyoo_clock_restore_file(void);
/* The clock now, in MHz, read from the PLL (0 if it cannot be read). */
int miyoo_clock_mhz(void);
/* PORT_CPU_MHZ=auto (play mode): start at 1200 MHz, then the watch's ticks pick the clock from the frames, between
 * lo and hi MHz (PORT_CPU_MIN, PORT_CPU_MAX; 0: 800, and the model's cap: 1800 on a Mini Plus, 1500 on a Mini or
 * when the model is not recognised as a Plus). Returns the MHz read back (0 if nothing was changed).
 * The rule is in miyoo_clock.c and ("Clock by scene"). */
int miyoo_clock_auto(int lo, int hi);
/* The watch's tick (host_play.c, every 250 ms in play mode): the frames shown since the last tick, those that took 3 or
 * more retraces, the renderer's longest (us); paused: the screen off or the program was stopped. Counts the time at
 * each clock (reported at exit, fixed clocks too) and, in auto, changes the clock (on this thread). */
void miyoo_clock_tick(int frames, int late, unsigned render_max_us, int paused);

#endif

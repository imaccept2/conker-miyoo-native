# port/kit: pieces of the miyoo64 port kit

A tagged copy of what this port takes from the miyoo64 project's shared port kit (public, MIT; `LICENSE` here is
its licence file, unchanged). Source: the miyoo64 repository at commit
`4bb25a80399b01fe470cfbd084946661c78b2dd7`, folder `goldeneye-007/port/kit/platform/`.
How and why: ``.

| File here | From | State |
|---|---|---|
| `miyoo_font.h` | `platform/miyoo_font.h` | unchanged (SHA-1 `36a902939a4e...`); the glyphs are public domain (font8x8_basic by Daniel Hepper, after the IBM VGA font by Marcel Sondaar) |
| `miyoo_menu.c` | `platform/miyoo_menu.c` | adapted: no SDL (plain XRGB buffers, our present thread and key layer), items RESUME and EXIT GAME, the title 2x; drawing, colours, panel, dimmed backdrop and navigation as the kit's |
| `LICENSE` | `LICENSE` (repository root) | unchanged |

Not copied, but followed (the rules, in our own code):
- `platform/hh_declick.h`: its times and rules for the menu (the sound down to silence over 3 ms, up again over
  10 ms after the gap) are in `port/audio/port_audio.c`'s writer, which feeds a FIFO rather than an SDL callback.
- `platform/miyoo_clock.c`'s watch: its wake test (its own 250 ms tick more than 1 s late, or `CLOCK_BOOTTIME`
  more than 1 s ahead of `CLOCK_MONOTONIC`) is in `port/platform/host_play.c`'s watch thread, which also runs the
  quit watchdog ("a sleep or stop, not a stall"). The clock and governor restore is not taken .
- The launcher template (`banjo-kazooie/miyoo/templates/launch.sh`): `HOME`, the second core, the start log lines
  (`port/miyoo/app/ConkerNative/launch.sh`).

Not taken now: `handheld_menu.h` (the SDL API), `savestate.c/.h` and `miyoo_sleepsave.c/.h` (save states), `miyoo_remap.c/.h` (MENU > CONTROLS), the kit's `miyoo_worker.c/.h`
and `hh_priority.c` (the renderer has its own worker, `port/gfx/vanilla/miyoo_worker.c`).

To move to a newer kit commit: compare the two files above with that commit's, carry over what applies, and update
the hash here.

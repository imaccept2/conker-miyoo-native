/* miyoo_worker: the Mini's second core for the ports (the shared Miyoo kit, KM2).
 *
 * The handheld has one Cortex-A7; the Miyoo Mini family has two (SSD202D). Every port's renderer is
 * single-threaded, so on the Mini one core draws while the other mostly waits. This is one
 * persistent worker thread on the second core and a handoff fast enough to split work as small as a
 * single triangle's rows: the caller hands over a job, does its own share, then waits.
 *
 *     if (miyoo_worker_ready() && rows >= MIN_ROWS) {
 *         miyoo_worker_run(draw_rows, &bottom_half);   // the second core: rows ym..y1
 *         draw_rows(&top_half);                          // this core:       rows y0..ym
 *         miyoo_worker_wait();
 *     } else draw_rows(&all_rows);
 *
 * Rules for a job, so the picture stays the same pixel for pixel ("correct visuals over speed"):
 *  - the two shares write disjoint pixels (disjoint rows of the colour and depth buffers);
 *  - everything both read is fixed before miyoo_worker_run (state, texture decodes, LUTs) and nothing
 *    either writes is read by the other until miyoo_worker_wait returns;
 *  - per-pixel results may not depend on the order rows are visited (no running RNG or counters:
 *    keep those per share and merge after the wait).
 *
 * The handoff spins (up to ~2 ms by the clock) before sleeping on a futex, both ways, so a job of a
 * few microseconds costs well under a microsecond to hand over while a frame draws, and the worker
 * sleeps between frames. Its state is SAVESTATE_EXCLUDE (the port's savestate.h): a state load never
 * rolls it back.
 * Built only with -DMIYOO; the handheld build never sees it. <GAME>_THREADS=1 (HH_ENV) turns it off,
 * for A/B runs; with one core online it stays off by itself. */
#ifndef MIYOO_WORKER_H
#define MIYOO_WORKER_H

/* Start the worker (once; later calls return the same answer). 1: running on the second core;
 * 0: one core online, <GAME>_THREADS=1, or the thread couldn't start -- callers then do all the
 * work themselves. Logs one line either way. */
int miyoo_worker_start(void);
int miyoo_worker_ready(void);
/* Jobs the caller ran itself in miyoo_worker_wait: the worker had not started them (it shares a core in play mode). */
unsigned miyoo_worker_stolen(void);

/* Hand fn(arg) to the second core. One job at a time: call miyoo_worker_wait before the next run.
 * Without a worker (one core, <GAME>_THREADS=1) the job simply runs here, before run returns. */
void miyoo_worker_run(void (*fn)(void *), void *arg);
/* Return once the job handed over last has finished (at once if none is pending). */
void miyoo_worker_wait(void);

/* Before the start: the cores (-1: not pinned) for the thread that starts the worker (the drawing thread) and for the
 * worker, or the worker off (play mode with the port's render thread: PORT_DRAW_CORES). Default: 0 and 1, on. */
void miyoo_worker_config(int caller_cpu, int worker_cpu, int off);

/* Pin the calling thread to one core (0 or 1); for the game thread, so the two never share a core. */
void miyoo_worker_pin_self(int cpu);

/* Items shared by both cores (the pipelined renderer): the caller posts n independent items of fn(ctx, a, b)
 * (items a..b-1) and takes chunks of `chunk` items itself, from the front; the worker takes chunks from the back
 * whenever it is idle (spinning between jobs) or a long job of its own calls miyoo_worker_help (the renderer's stream).
 * Returns once all n are done: what the worker wrote is then visible here. The rules of a job hold per item: each item
 * writes only its own outputs and reads only what was fixed before the call, so which core ran it changes nothing.
 * Without a worker, with it asleep or busy all along, every item runs here. Only the thread that calls
 * miyoo_worker_run posts, one share at a time (it may share while a job of its own runs on the worker). n at most
 * 1023, chunk 1 to 255. PORT_SHARE=0 (read once): every item on the caller. */
void miyoo_worker_share(void (*fn)(void *ctx, int a, int b), void *ctx, int n, int chunk);
/* For a long job on the worker, at a point where it may pause: run the chunks posted by miyoo_worker_share, if any.
 * Returns the items it ran. */
int miyoo_worker_help(void);
/* Shared items for the report, reset by reading: items posted, items the worker ran. */
void miyoo_worker_share_stats(unsigned long long *items, unsigned long long *helped);

/* For the port's PERF line, reset by reading: jobs handed over, waits that had to sleep (the job
 * outlasted the caller's share by more than the spin), and the caller's spin count while waiting
 * (no clock reads per job: two vDSO reads a job would cost more than the handoff). */
void miyoo_worker_stats(unsigned *jobs, unsigned *sleeps, unsigned long long *spins);

#endif

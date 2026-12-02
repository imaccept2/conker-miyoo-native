/* The N64 system library's threads, message queues, timers and events, for native code.
 *
 * Behaviour follows the earlier experiment's runtime (miyoo-port/port/rt/rt_core.c), which runs the original
 * game deterministically: the game's threads are coroutines that switch only inside these calls, the highest
 * priority runnable thread runs (first come first served within a priority; priority 0, the idle thread,
 * never runs), and time is virtual: it jumps to the next event when every thread waits, and each clock read
 * moves it a little (os_dev.c). The same rules in the same order make a native run follow the reference
 * runtime frame by frame, which is what the comparisons against the reference rely on.
 */
#include "port.h"

u64 gPortNow;
long gPortViLimit;
OSThread *__osRunningThread;

/* ------------------------------------------------------------------ threads */
enum { T_FREE, T_STOPPED, T_RUN, T_WAIT, T_SLEEP, T_DEAD, T_HOLD };
typedef struct {
    OSThread *os; /* the game's OSThread; NULL for the boot context */
    s32 pri;
    int state;
    u32 seq;
    OSMesgQueue *wait_mq;
    int wait_send;
    void (*entry)(void *);
    void *arg;
    void *ctx;
    int (*hold)(void); /* T_HOLD: runnable again once hold() says so (port_sched_hold) */
} PortThread;

#define MAX_THREADS 32
#define STACK_SIZE (512 * 1024)
static PortThread threads[MAX_THREADS];
static PortThread *cur;
static PortThread *boot_thread;
static void *sched_ctx;
static u32 seqctr;
static int stop_flag;

OSThread *port_current_thread(void) { return cur ? cur->os : NULL; }

/* The game's heap blocks (init/Heap/Allocator): header address, payload size, tag. The headers are in the N64's
 * byte order (AllocatorBlock in structs.h). */
extern u32 *gHeapFirstBlock;
void port_heap_walk(int count) {
    u32 *b = gHeapFirstBlock;
    while (b && count-- > 0) {
        u32 ts = __builtin_bswap32(b[2]);
        host_log("  heap %08X payload %08X size %06X tag %02X\n", (u32)b, (u32)b + 12, ts & 0xFFFFFF, ts >> 24);
        b = (u32 *)__builtin_bswap32(b[0]);
    }
}

void port_dump_state(void) {
    int i;
    const char *dump = host_getenv("PORT_DUMP_RAM"); /* the N64's 4 MB as they are, host byte order */
    if (dump && host_write_file(dump, (void *)0x80000000, 0x400000) == 0) host_log("  memory written to %s\n", dump);
    if (host_getenv("PORT_HEAPWALK")) port_heap_walk(30);
    host_log("  time %.3f s, %ld retraces\n", (double)gPortNow / PORT_TICKS_PER_SEC, gPortViCount);
    for (i = 0; i < MAX_THREADS; i++) {
        PortThread *t = &threads[i];
        if (t->state == T_FREE) continue;
        host_log("  thread %d os=%p id=%d pri=%d state=%d wait_mq=%p entry=%p%s\n", i, (void *)t->os,
                 t->os ? (int)t->os->id : -1, (int)t->pri, t->state, (void *)t->wait_mq, (void *)t->entry,
                 t == cur ? "  <- running" : "");
    }
}

int port_unimplemented_soft(const char *name) {
    static const char *seen[128];
    static int nseen;
    int i;
    if (!host_getenv("PORT_SOFT_STUBS")) port_unimplemented(name);
    for (i = 0; i < nseen; i++)
        if (seen[i] == name) return 0;
    if (nseen < 128) seen[nseen++] = name;
    host_log("[port] not ported yet, skipped: %s\n", name);
    return 0;
}

void port_unimplemented(const char *name) {
    host_fatal("not ported yet: %s (called from thread %d)", name, cur && cur->os ? (int)cur->os->id : -1);
}

/* ------------------------------------------------------------------ events */
typedef struct {
    int kind;
    u64 when, interval;
    void *a, *b, *key;
} Ev;
#define MAX_EVENTS 96
static Ev evs[MAX_EVENTS];
static struct {
    OSMesgQueue *mq;
    OSMesg msg;
} event_mq[OS_NUM_EVENTS];

void port_event_add(u64 when, int kind, void *a, void *b, u64 interval, void *key) {
    int i;
    for (i = 0; i < MAX_EVENTS; i++) {
        if (!evs[i].kind) {
            evs[i].kind = kind;
            evs[i].when = when;
            evs[i].interval = interval;
            evs[i].a = a;
            evs[i].b = b;
            evs[i].key = key;
            return;
        }
    }
    host_fatal("event table full");
}

void port_event_cancel(int kind, void *key) {
    int i;
    for (i = 0; i < MAX_EVENTS; i++)
        if (evs[i].kind == kind && evs[i].key == key) evs[i].kind = 0;
}

void port_post_later(OSMesgQueue *mq, OSMesg msg, u64 delay) {
    if (mq) port_event_add(gPortNow + delay, PORT_EV_MSG, mq, msg, 0, NULL);
}

OSMesgQueue *port_event_queue(int event, OSMesg *msg) {
    if (msg) *msg = event_mq[event].msg;
    return event_mq[event].mq;
}

static Ev *next_event(void) {
    Ev *best = NULL;
    int i;
    for (i = 0; i < MAX_EVENTS; i++)
        if (evs[i].kind && (!best || evs[i].when < best->when)) best = &evs[i];
    return best;
}

/* Play mode (play.c): a retrace fired since a game thread last ran. At most one fires between two switches into a
 * thread, so the game's scheduler sees late retraces one by one, as interrupts, never as a burst. */
static int vi_since_switch;

static int n_held;
int port_gfx_early(void); /* play mode, every thread waiting: the next graphics task to the render thread early (os_dev.c) */
static void fire_due(void) {
    if (gPortPlay) {
        int i;
        port_play_sync();
        port_gfx_poll(); /* a task the render thread drew: its DP done message (os_dev.c) */
        for (i = 0; n_held && i < MAX_THREADS; i++) /* held threads whose wait is over (port_sched_hold) */
            if (threads[i].state == T_HOLD && threads[i].hold()) {
                threads[i].state = T_RUN;
                threads[i].seq = ++seqctr;
                n_held--;
            }
    }
    for (;;) {
        Ev *e = next_event();
        Ev ev;
        if (!e || e->when > gPortNow) return;
        if (vi_since_switch && e->kind == PORT_EV_VI) return;
        ev = *e;
        if (ev.interval) e->when += ev.interval;
        else e->kind = 0;
        switch (ev.kind) {
            case PORT_EV_MSG: port_send((OSMesgQueue *)ev.a, ev.b); break;
            case PORT_EV_VI:
                port_vi_tick();
                vi_since_switch = gPortPlay;
                break;
            case PORT_EV_AI: port_ai_tick(); break;
            case PORT_EV_DRAWN: /* headless PORT_ASYNC_DRAW: a DP done, once the render thread has drawn the task */
                port_gfx_drawn();
                if (ev.a) port_send((OSMesgQueue *)ev.a, ev.b);
                break;
            case PORT_EV_WAKE: {
                PortThread *t = (PortThread *)ev.a;
                if (t->state == T_SLEEP) {
                    t->state = T_RUN;
                    t->seq = ++seqctr;
                }
                break;
            }
        }
    }
}

/* ------------------------------------------------------------------ scheduler */
static PortThread *pick(void) {
    PortThread *best = NULL;
    s32 floor = 0; /* a held thread counts as running: nothing of its priority or lower runs meanwhile */
    int i;
    for (i = 0; n_held && i < MAX_THREADS; i++)
        if (threads[i].state == T_HOLD && threads[i].pri > floor) floor = threads[i].pri;
    for (i = 0; i < MAX_THREADS; i++) {
        PortThread *t = &threads[i];
        if (t->state != T_RUN || t->pri <= floor) continue;
        if (!best || t->pri > best->pri || (t->pri == best->pri && t->seq < best->seq)) best = t;
    }
    return best;
}

static void switch_out(void) { host_ctx_switch(cur->ctx, sched_ctx); }

void port_resched(void) {
    PortThread *best;
    fire_due();
    if (!cur) return;
    best = pick();
    if (best && best != cur && best->pri > cur->pri) {
        cur->seq = ++seqctr;
        switch_out();
    }
}

void port_sleep_ticks(u64 ticks) {
    port_event_add(gPortNow + ticks, PORT_EV_WAKE, cur, NULL, 0, NULL);
    cur->state = T_SLEEP;
    switch_out();
}

/* Play mode: the running game thread waits for the host (the render thread's progress, conker_port.c's
 * port_zrow_read) as if it were still running: the game's threads of a higher priority run meanwhile (the scheduler,
 * the audio), those of its priority or lower do not; a scheduling pass (fire_due) makes it runnable once ready()
 * says so, and the idle wait (port_play_wait) ends when the render thread gets there. */
void port_sched_hold(int (*ready)(void)) {
    if (!cur || cur == boot_thread || !gPortPlay) {
        while (!ready()) {} /* not used: conker_port.c holds only game threads in play mode */
        return;
    }
    while (!ready()) {
        cur->state = T_HOLD;
        cur->hold = ready;
        cur->seq = ++seqctr;
        n_held++;
        switch_out();
    }
}

void port_stop(void) { stop_flag = 1; }

static void thread_main(void) {
    PortThread *t = cur;
    char name[32];
    host_snprintf(name, sizeof name, "game %d", t->os ? (int)t->os->id : -1);
    host_fpu_check(name); /* the context's FPSCR, captured by getcontext after main set flush-to-zero */
    t->entry(t->arg);
    t->state = T_DEAD;
    switch_out();
    host_fatal("a finished thread was resumed");
}

static PortThread *thread_alloc(OSThread *os) {
    PortThread *t = NULL;
    int i;
    for (i = 0; i < MAX_THREADS && !t; i++)
        if (os && threads[i].state != T_FREE && threads[i].os == os) t = &threads[i];
    for (i = 0; i < MAX_THREADS && !t; i++)
        if (threads[i].state == T_FREE) t = &threads[i];
    if (!t) host_fatal("too many threads");
    /* a context cannot be reused while its thread may be suspended inside it: always make a new one */
    t->ctx = host_ctx_create(thread_main, STACK_SIZE);
    t->os = os;
    t->pri = 0;
    t->state = T_STOPPED;
    t->seq = 0;
    t->wait_mq = NULL;
    t->wait_send = 0;
    return t;
}

static PortThread *thread_find(OSThread *os) {
    int i;
    for (i = 0; i < MAX_THREADS; i++)
        if (threads[i].state != T_FREE && threads[i].os == os) return &threads[i];
    return NULL;
}

static PortThread *thread_get(OSThread *os) {
    PortThread *t = os ? thread_find(os) : cur;
    if (!t) host_fatal("unknown OSThread %p", (void *)os);
    return t;
}

void port_run(long vi_limit) {
    PortThread *t;
    gPortViLimit = vi_limit;
    sched_ctx = host_ctx_main();
    port_play_init();
    port_dev_init();
    t = thread_alloc(NULL);
    t->entry = (void (*)(void *))port_boot_main;
    t->pri = 0x7FFFFFFF;
    t->state = T_RUN;
    boot_thread = t;
    port_event_add(PORT_TICKS_PER_VI, PORT_EV_VI, NULL, NULL, PORT_TICKS_PER_VI, NULL);
    while (!stop_flag) {
        fire_due();
        t = pick();
        if (!t) {
            Ev *e = next_event();
            if (!e) host_fatal("deadlock: no runnable thread and no pending event");
            if (e->when > gPortNow) {
                if (gPortPlay && port_gfx_early()) { /* the next graphics task handed to the render thread early */
                    vi_since_switch = 0;
                    continue;
                }
                if (gPortPlay && port_play_wait(e->when)) { /* woken by the render thread: real time, no jump */
                    vi_since_switch = 0;
                    continue;
                }
                gPortNow = e->when;
            }
            vi_since_switch = 0;
            continue;
        }
        cur = t;
        vi_since_switch = 0;
        __osRunningThread = t->os;
        host_ctx_switch(sched_ctx, t->ctx);
        cur = NULL;
    }
    port_report();
    port_play_close();
}

/* ------------------------------------------------------------------ message queues */
static void wake_one(OSMesgQueue *mq, int senders) {
    PortThread *best = NULL;
    int i;
    for (i = 0; i < MAX_THREADS; i++) {
        PortThread *t = &threads[i];
        if (t->state != T_WAIT || t->wait_mq != mq || t->wait_send != senders) continue;
        if (!best || t->pri > best->pri || (t->pri == best->pri && t->seq < best->seq)) best = t;
    }
    if (best) {
        best->state = T_RUN;
        best->seq = ++seqctr;
    }
}

static void wait_on(OSMesgQueue *mq, int send) {
    if (cur == boot_thread) host_fatal("the boot code blocked on queue %p", (void *)mq);
    cur->state = T_WAIT;
    cur->wait_mq = mq;
    cur->wait_send = send;
    cur->seq = ++seqctr;
    switch_out();
}

/* Play mode: messages that found their queue full (a retrace or timer event, or a send that does not block), by
 * queue, for the report: a game thread that ran late loses them (port_sched_report_drops). */
#define DROP_QS 6
static OSMesgQueue *drop_q[DROP_QS];
static long drop_n[DROP_QS], drop_other;
void port_sched_report_drops(void) {
    int i;
    for (i = 0; i < DROP_QS && drop_q[i]; i++)
        host_log("[play] queue %p (%d entries) was full %ld times: messages lost\n", (void *)drop_q[i],
                 (int)drop_q[i]->msgCount, drop_n[i]);
    if (drop_other) host_log("[play] %ld more lost on other queues\n", drop_other);
}
static void note_drop(OSMesgQueue *mq) {
    int i;
    if (!gPortPlay) return;
    for (i = 0; i < DROP_QS; i++) {
        if (!drop_q[i]) drop_q[i] = mq;
        if (drop_q[i] == mq) {
            drop_n[i]++;
            return;
        }
    }
    drop_other++;
}

int port_send(OSMesgQueue *mq, OSMesg msg) {
    s32 count = mq->validCount, valid = mq->msgCount;
    if (count >= valid) {
        note_drop(mq);
        return -1;
    }
    mq->msg[(mq->first + count) % valid] = msg;
    mq->validCount = count + 1;
    wake_one(mq, 0);
    return 0;
}

void osCreateMesgQueue(OSMesgQueue *mq, OSMesg *msg, s32 count) {
    mq->mtqueue = NULL;
    mq->fullqueue = NULL;
    mq->validCount = 0;
    mq->first = 0;
    mq->msgCount = count;
    mq->msg = msg;
}

s32 osSendMesg(OSMesgQueue *mq, OSMesg msg, s32 flag) {
    while (port_send(mq, msg) != 0) {
        if (!flag) return -1;
        wait_on(mq, 1);
    }
    port_resched();
    return 0;
}

s32 osRecvMesg(OSMesgQueue *mq, OSMesg *msg, s32 flag) {
    s32 first;
    while (mq->validCount <= 0) {
        if (!flag) return -1;
        wait_on(mq, 0);
    }
    first = mq->first;
    if (msg) *msg = mq->msg[first];
    mq->first = (first + 1) % mq->msgCount;
    mq->validCount--;
    wake_one(mq, 1);
    port_resched();
    return 0;
}

s32 osJamMesg(OSMesgQueue *mq, OSMesg msg, s32 flag) {
    s32 valid;
    while (mq->validCount >= mq->msgCount) {
        if (!flag) return -1;
        wait_on(mq, 1);
    }
    valid = mq->msgCount;
    mq->first = (mq->first + valid - 1) % valid;
    mq->msg[mq->first] = msg;
    mq->validCount++;
    wake_one(mq, 0);
    port_resched();
    return 0;
}

void osSetEventMesg(OSEvent event, OSMesgQueue *mq, OSMesg msg) {
    if (event < OS_NUM_EVENTS) {
        event_mq[event].mq = mq;
        event_mq[event].msg = msg;
    }
}

/* ------------------------------------------------------------------ thread calls */
void osCreateThread(OSThread *os, OSId id, void (*entry)(void *), void *arg, void *sp, OSPri pri) {
    PortThread *t = thread_alloc(os);
    (void)sp; /* each thread runs on a host stack of its own: native frames differ in size from IDO's */
    t->entry = entry;
    t->arg = arg;
    t->pri = pri;
    t->state = T_STOPPED;
    os->next = NULL;
    os->priority = pri;
    os->queue = NULL;
    os->tlnext = NULL;
    os->state = OS_STATE_STOPPED;
    os->flags = 0;
    os->id = id;
    os->fp = 0;
}

void osStartThread(OSThread *os) {
    PortThread *t = thread_get(os);
    if (t->state == T_STOPPED) {
        t->state = T_RUN;
        t->seq = ++seqctr;
        os->state = OS_STATE_RUNNABLE;
    }
    if (cur == boot_thread) { /* libultra never returns to the boot code once a thread runs */
        cur->state = T_DEAD;
        switch_out();
    }
    port_resched();
}

void osStopThread(OSThread *os) {
    PortThread *t = os ? thread_find(os) : cur;
    if (!t) return; /* a system thread this platform does not have (the PI manager) */
    t->state = T_STOPPED;
    if (t->os) t->os->state = OS_STATE_STOPPED;
    if (t == cur) switch_out();
}

void osDestroyThread(OSThread *os) {
    PortThread *t = os ? thread_find(os) : cur;
    if (!t) return;
    t->state = T_DEAD;
    if (t == cur) switch_out();
}

void osSetThreadPri(OSThread *os, OSPri pri) {
    PortThread *t = thread_get(os);
    t->pri = pri;
    if (t->os) t->os->priority = pri;
    if (t == cur && t->pri <= 0) {
        /* priority 0 never runs here: the idle thread's spin loop after this call is never resumed (the reference
         * runtime replaces that self-loop with "block forever") */
        cur->seq = ++seqctr;
        switch_out();
        return;
    }
    port_resched();
}

OSPri osGetThreadPri(OSThread *os) { return thread_get(os)->pri; }

OSId osGetThreadId(OSThread *os) { return thread_get(os)->os ? thread_get(os)->os->id : 0; }

/* Diagnostics from TARGET_MIYOO checks in the game's code: a value that means unconverted data. */
void port_note_bad(const char *what, s32 value) {
    static int count;
    if (count++ >= 8) return;
    host_log("[port] suspicious %s: %d (0x%X)\n", what, (int)value, (u32)value);
    host_backtrace();
}

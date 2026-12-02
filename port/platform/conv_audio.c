/* Byte-order conversion of the sound data (the ROM's structures are big-endian), and the music-timing hooks the
 * reference runtime needs because the game's threads switch only inside system calls.
 *
 * Where the conversions happen (all in the game's own loaders, under TARGET_MIYOO):
 *   - the bank file, when alBnkfNew relocates it (libultra/audio/bnkf.c): its header, each bank, and the
 *     instruments stored in the file (the percussion and instrument 0); the other instruments are ROM
 *     references, numbers that the bank swap already turned into host order;
 *   - an instrument or a sound fetched on demand, when its read completes (audio_updateBanks,
 *     init/Audio/AudioMgr): the instrument, its sounds, their envelopes, wave tables, ADPCM books and loops;
 *   - the sequence table (alSeqFileNew) and a sequence's header when the sequence is read
 *     (audio_playSequence, init/Audio/SeqPlayer). MIDI data, key maps and sample data are bytes: unchanged.
 * Within one block a structure shared by two sounds is converted once.
 */
#include "port.h"
#include <n_libaudio.h>

static void sw32(void *p) { port_swap32(p, 4); }
static void sw16(void *p) { port_swap16(p, 2); }

/* ------------------------------------------------------------------ shared structures within one block */
static int trace_audio = -1;
#define MAX_SEEN 256
static const void *seen[MAX_SEEN];
static int nseen;
static int first_visit(const void *p) {
    int i;
    for (i = 0; i < nseen; i++)
        if (seen[i] == p) return 0;
    if (nseen < MAX_SEEN) seen[nseen++] = p;
    return 1;
}

static void conv_envelope(ALEnvelope *e) {
    if (!first_visit(e)) return;
    sw32(&e->attackTime);
    sw32(&e->decayTime);
    sw32(&e->releaseTime);
}

static void conv_book(ALADPCMBook *b) {
    s32 n;
    if (!first_visit(b)) return;
    sw32(&b->order);
    sw32(&b->npredictors);
    n = b->order * b->npredictors * 8;
    if (n < 0 || n > 4096) host_fatal("ADPCM book at %p: %d entries", (void *)b, (int)n);
    port_swap16(b->book, n * 2);
}

static void conv_adpcm_loop(ALADPCMloop *l) {
    if (!first_visit(l)) return;
    sw32(&l->start);
    sw32(&l->end);
    sw32(&l->count);
    port_swap16(l->state, sizeof l->state);
}

static void conv_raw_loop(ALRawLoop *l) {
    if (!first_visit(l)) return;
    sw32(&l->start);
    sw32(&l->end);
    sw32(&l->count);
}

/* A wave table and what it points to; offsets are relative to base. */
static void conv_wavetable(WaveTable *w, u8 *base) {
    if (!first_visit(w)) return;
    sw32(&w->base);
    sw32(&w->len);
    sw32(&w->loop);
    sw32(&w->book);
    sw32(&w->unk14);
    if (w->type == AL_ADPCM_WAVE) {
        if (w->book) conv_book((ALADPCMBook *)(base + (u32)w->book));
        if (w->loop) conv_adpcm_loop((ALADPCMloop *)(base + (u32)w->loop));
    } else if (w->type == AL_RAW16_WAVE && w->loop) {
        conv_raw_loop((ALRawLoop *)(base + (u32)w->loop));
    }
}

/* A sound and its parts; offsets are relative to base (the instrument block, or the sound itself). */
static void conv_sound(ALSound *s, u8 *base) {
    if (!first_visit(s)) return;
    sw32(&s->envelope);
    sw32(&s->keyMap);
    sw32(&s->wavetable);
    if (s->envelope) conv_envelope((ALEnvelope *)(base + (u32)s->envelope));
    if (s->wavetable) conv_wavetable((WaveTable *)(base + (u32)s->wavetable), base);
}

/* An instrument's header: its sound array holds offsets or ROM references (numbers either way). */
static void conv_instrument_header(ALInstrument *inst) {
    s32 i;
    if (trace_audio < 0) trace_audio = host_getenv("PORT_TRACE_AUDIO") != NULL;
    if (trace_audio) host_log("[audio] instrument %p\n", (void *)inst);
    if (!first_visit(inst)) return;
    sw16(&inst->bendRange);
    sw16(&inst->soundCount);
    if (inst->soundCount < 0 || inst->soundCount > 4096) host_fatal("instrument at %p: %d sounds", (void *)inst, (int)inst->soundCount);
    for (i = 0; i < inst->soundCount; i++) sw32(&inst->soundArray[i]);
}

/* ------------------------------------------------------------------ the bank file (alBnkfNew) */
void port_conv_bankfile(ALBankFile *f) {
    s32 i, j;
    nseen = 0;
    if (host_getenv("PORT_TRACE_AUDIO"))
        host_log("[audio] bank file %p: %08X %08X %08X %08X %08X %08X %08X %08X\n", (void *)f, ((u32 *)f)[0], ((u32 *)f)[1],
                 ((u32 *)f)[2], ((u32 *)f)[3], ((u32 *)f)[4], ((u32 *)f)[5], ((u32 *)f)[6], ((u32 *)f)[7]);
    sw16(&f->revision);
    sw16(&f->bankCount);
    for (i = 0; i < f->bankCount; i++) {
        ALBank *b;
        sw32(&f->bankArray[i]);
        if (!f->bankArray[i]) continue;
        b = (ALBank *)((u8 *)f + (u32)f->bankArray[i]);
        if (!first_visit(b)) continue;
        sw16(&b->instCount);
        sw32(&b->sampleRate);
        sw32(&b->percussion);
        for (j = 0; j < b->instCount; j++) sw32(&b->instArray[j]);
        if (trace_audio > 0 || host_getenv("PORT_TRACE_AUDIO"))
            host_log("[audio] bank %p: %d instruments, rate %d, percussion %p, first %p\n", (void *)b, (int)b->instCount,
                     (int)b->sampleRate, (void *)b->percussion, (void *)b->instArray[0]);
        /* the instruments the loader relocates by the file's address are in the file; the others are ROM
         * references (_bnkfPatchBank) */
        if (b->percussion) conv_instrument_header((ALInstrument *)((u8 *)f + (u32)b->percussion));
        if (b->instCount > 0 && b->instArray[0]) conv_instrument_header((ALInstrument *)((u8 *)f + (u32)b->instArray[0]));
    }
}

/* ------------------------------------------------------------------ blocks fetched on demand (audio_updateBanks) */
void port_conv_bank_block(void *buffer, s32 mode) {
    u8 *base = (u8 *)buffer;
    nseen = 0;
    if (host_getenv("PORT_TRACE_AUDIO")) host_log("[audio] block %p mode %d: %08X %08X %08X %08X\n", buffer, (int)mode,
                                                   ((u32 *)buffer)[0], ((u32 *)buffer)[1], ((u32 *)buffer)[2], ((u32 *)buffer)[3]);
    if (mode == 1) { /* an instrument with all its sounds, offsets relative to the block */
        ALInstrument *inst = (ALInstrument *)base;
        s32 i;
        conv_instrument_header(inst);
        for (i = 0; i < inst->soundCount; i++)
            if (inst->soundArray[i]) conv_sound((ALSound *)(base + (u32)inst->soundArray[i]), base);
    } else { /* one sound, offsets relative to the sound */
        conv_sound((ALSound *)base, base);
    }
}

/* ------------------------------------------------------------------ sequences */
void port_conv_seqfile(ALSeqFile *f) {
    s32 i;
    sw16(&f->revision);
    sw16(&f->seqCount);
    for (i = 0; i < f->seqCount; i++) {
        sw32(&f->seqArray[i].offset);
        sw32(&f->seqArray[i].len);
    }
}

/* A compressed MIDI sequence's header: 16 track offsets and the division. */
void port_conv_cseq_header(void *seq) { port_swap32(seq, 17 * 4); }

/* ------------------------------------------------------------------ music-timing hooks (as the reference runtime)
 * audio_playSequence waits in a loop for the player to stop, which on the N64 the audio thread ends by preempting
 * it. Here threads switch only inside system calls: each pass sleeps 1 ms of game time and counts as the ~3000
 * passes the N64 would have made, keeping the loop's own limit. */
s32 port_spin_wait_pass(s32 count, s32 bound) {
    port_sleep_ticks(46875);
    return (count < bound && bound - count > 3000) ? count + 3000 : bound;
}

/* A song just started reads as stopped until the audio thread takes it up; the music manager would then free a
 * player that is still playing. Report "playing" meanwhile (at most 500 ms). */
static u64 song_started_at[3];
static int song_just_started[3];
void port_song_started(s32 player) {
    if (player >= 0 && player < 3) {
        song_just_started[player] = 1;
        song_started_at[player] = gPortNow;
    }
}
void port_song_stopped(s32 player) {
    if (player >= 0 && player < 3) song_just_started[player] = 0;
}
s32 port_song_state(s32 player, s32 state) {
    if (player < 0 || player >= 3 || !song_just_started[player]) return state;
    if (state != 0 || gPortNow - song_started_at[player] > 500 * 46875ull) {
        song_just_started[player] = 0;
        return state;
    }
    return 1; /* AL_PLAYING */
}

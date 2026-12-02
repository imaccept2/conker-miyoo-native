/* The sound (port/audio/port_audio.c): the audio tasks through the HLE, the headless dump, play mode's writer.
 * Plain C types only (no system headers): port/platform/os_dev.c (the AI and the audio tasks) includes it. */
#ifndef PORT_AUDIO_H
#define PORT_AUDIO_H

/* One audio task (M_AUDTASK): the OSTask's 0x40 bytes, as osSpTaskStartGo got it. Writes the game's RAM. */
void port_audio_task(const void *task);

/* A buffer the AI accepted (osAiSetNextBuffer): `len` bytes of stereo 16-bit samples, left first, host order.
 * PORT_AUDIO_OUT=<file> appends them to a WAV file; in play mode with a device they go to the writer's ring. */
void port_audio_buffer(const void *buf, unsigned int len, unsigned int rate);

/* Play mode (PORT_PLAY=1): opens /dev/dsp, or the PORT_DSP=<file> stand-in, and starts the writer thread.
 * Returns 1 when samples go to a device (the AI then follows what the writer has taken), 0 when play mode runs
 * silent or is off (the AI stays on the platform's clock). Called once, at the first buffer. */
int port_audio_open(unsigned int rate);

/* Stereo frames the writer thread has taken from the ring for the device (free-running, wraps at 2^32). */
unsigned int port_audio_taken(void);

/* PORT_AUDIO_TEST_PACE=1 (test only, play mode with a device): wait until the writer has taken up to `frames`,
 * so a run without a real-time clock (headless under qemu) goes at the device's pace. */
void port_audio_wait_taken(unsigned int frames);

/* The in-game menu (play.c): 1 while it is open. The writer plays out what the ring holds, then steps the sound down
 * to silence over 3 ms (no step for the helper's underrun silence to follow); 0: the next 10 ms of the game's sound
 * fade in (the kit's declick times, hh_declick.h). Play mode only; nothing changes otherwise. */
void port_audio_pause(int on);

/* End of run: the WAV header, the writer's counts. */
void port_audio_report(void);

#endif

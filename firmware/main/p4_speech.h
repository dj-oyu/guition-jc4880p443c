#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { P4_SPEECH_LINE = 48 }; /* the longest report, with its NUL */

/* Takes the payload of a PACKET_SPEECH (see p4_drawing.c) and speaks it after what is already waiting. */
void p4_speech_take(const uint8_t *payload, size_t size);
/* Forgets everything that has not been heard. Returns when nothing is being computed. */
void p4_speech_stop(void);
/* Writes the line about the last text into line. Returns its length, or 0 when the sender need not hear it now. */
int p4_speech_report(char line[P4_SPEECH_LINE]);

/* For the player task of p4_music.c, which owns the codec. */
bool p4_speech_busy(void);  /* something is waiting, computed or heard */
bool p4_speech_ready(void); /* there is enough to go on without a gap */
/* Turns the song in pcm (48 kHz mono, an even number of samples) down and adds the speech, if there is any. */
void p4_speech_mix(int16_t *pcm, size_t samples);

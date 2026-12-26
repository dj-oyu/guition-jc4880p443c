#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { P4_MUSIC_LINE = 64 }; /* the longest report, with its NUL */

/* Takes the payload of a PACKET_MUSIC (see p4_drawing.c) and plays it. */
void p4_music_take(const uint8_t *payload, size_t size);
/* Ends the song and the speech. Returns when the amplifier and the codec are off. */
void p4_music_stop(void);
/* Speech has something for the player. */
void p4_music_wake(void);
/* The sender and Settings change the same volume. Muted, a song plays on in silence. */
void p4_music_set_volume(unsigned percent);
unsigned p4_music_volume(void);
void p4_music_mute(bool on);
bool p4_music_muted(void);
/* Writes the line about the current song into line. Returns its length, or 0 when the sender need not hear it now. */
int p4_music_report(char line[P4_MUSIC_LINE]);

#pragma once

#include <stddef.h>
#include <stdbool.h>

void p4_video_hud_start(void);
void p4_video_hud_set_visible(bool show);
void p4_video_hud_received(size_t jpeg_bytes);

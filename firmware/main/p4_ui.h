#pragma once

/* Opens Drawing, then reads the touch panel for it and for Settings. Does not return. */
void p4_ui_run(void);
/* Shows Drawing, whatever was on screen. Only from the task of p4_ui_run. */
void p4_ui_show_drawing(void);

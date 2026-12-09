/* ============================================================================
   TClipboard - buffer compartilhado entre TEdit e TMemo
============================================================================ */
#include "libgui.h"

#define CLIP_CAP 4096
static char g_clip[CLIP_CAP];
static int  g_clip_len = 0;

void GUI_Clip_Set(const char* s, int n) {
    if (!s || n <= 0) { g_clip_len = 0; g_clip[0] = '\0'; return; }
    if (n > CLIP_CAP - 1) n = CLIP_CAP - 1;
    for (int i = 0; i < n; i++) g_clip[i] = s[i];
    g_clip[n] = '\0';
    g_clip_len = n;
}

const char* GUI_Clip_Get(void) { return g_clip; }
int  GUI_Clip_Len(void) { return g_clip_len; }
bool GUI_Clip_Vazio(void) { return g_clip_len == 0; }

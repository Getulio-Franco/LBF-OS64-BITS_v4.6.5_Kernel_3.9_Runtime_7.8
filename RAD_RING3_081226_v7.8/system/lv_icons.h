#ifndef LV_ICONS_H
#define LV_ICONS_H
#include <stdint.h>

#define LV_ICON_W 16
#define LV_ICON_H 16

enum {
    LV_ICON_NONE = 0, LV_ICON_FOLDER, LV_ICON_UP, LV_ICON_FILE,
    LV_ICON_ELF, LV_ICON_TEXT, LV_ICON_IMAGE, LV_ICON_CFG, LV_ICON_COUNT
};

void lv_icon_draw(int id, int x, int y, int clip_x, int clip_y, int clip_w, int clip_h);

#endif

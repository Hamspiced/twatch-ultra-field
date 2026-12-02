// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <lvgl.h>
#if !LV_FONT_MONTSERRAT_16 || !LV_FONT_MONTSERRAT_20 || !LV_FONT_MONTSERRAT_24
#error "Public text sizes require compiled Montserrat16/20/24"
#endif
namespace field_ui {
inline const lv_font_t* public_font(unsigned percent){
    return percent>=150?&lv_font_montserrat_24:percent>=125?&lv_font_montserrat_20:&lv_font_montserrat_16;
}
}

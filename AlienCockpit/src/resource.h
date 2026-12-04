#pragma once

#define IDI_ALIENCOCKPIT      101
#define IDI_ALIENFX_ON        102
#define IDI_ALIENFX_OFF       103
#define IDI_ALIENFX_DIM       104

// Embedded RCDATA resources for standalone single-file executable
#define IDR_DEVICES_CSV       301
#define IDR_UI_INDEX_HTML     310
#define IDR_UI_STYLES_CSS     311
#define IDR_UI_APP_JS         312
#define IDR_UI_ASSET_COCKPIT  320
#define IDR_UI_ASSET_ALIEN_W  321
#define IDR_UI_ASSET_ALIEN_B  322
#define IDR_UI_ASSET_FAN_W    323
#define IDR_UI_ASSET_FAN_B    324
#define IDR_UI_ASSET_AW18     325

#define IDM_TRAY_OPEN         2001
#define IDM_TRAY_LIGHTS       2002
#define IDM_TRAY_EXIT         2003
#define IDM_TRAY_CHECK_UPDATE 2004
#define IDM_TRAY_KOFI         2005
#define IDM_TRAY_PROF_BASE    2100
#define IDM_TRAY_BATT_HEADER  2199
#define IDM_TRAY_BATT_BASE    2200

#define WM_TRAYICON           (WM_USER + 100)
#define WM_UI_READY           (WM_USER + 101)

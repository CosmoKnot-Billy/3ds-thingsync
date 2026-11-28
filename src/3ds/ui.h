/* The top screen, drawn with the GPU (citro2d) by its own thread: the app
 * fills in a ui_state and calls ui_set(); the thread redraws only when
 * something changed, or while the logo spins (busy). Double-buffered, so
 * it never flickers. Supports the 3D slider: the logo's ring sits behind
 * the screen, the little 3DS on it, the white nodes in front.
 * The bottom screen stays a text console (the log). */
#ifndef ST_3DS_UI_H
#define ST_3DS_UI_H

#define UI_MENU_MAX 16

typedef struct {
    char version[32];
    char id1[40], id2[40];       /* this 3DS's ID, in two lines */
    char peer[64];               /* who we sync with */
    char peer_addr[96];          /* its address + folder count */
    char url[64];                /* the web page, "" = no Wi-Fi yet */
    char status[96];
    int busy;                    /* spin the logo */
    int bar_pct;                 /* progress bar 0-100, -1 = none */
    char bar_label[40];
    char result[3][64];
    int result_color;            /* 32 green, 31 red, 33 yellow, else white */
    char hints[2][80];
    char qr_text[72];            /* this 3DS's ID, shown as a QR code */
    int qr_small;                /* QR in place of the logo (no devices yet) */
    int qr_big;                  /* full-screen QR (X): 1 = ID, 2 = web page */
    char qr_url[64];             /* the web page address for the QR */
    char url2[48];               /* a second way to the page, e.g. ThingSync.local */
    /* a list to pick from (replaces the main view while shown) */
    int menu;
    char menu_title[160];
    char menu_items[UI_MENU_MAX][128];
    int menu_n, menu_sel;
} ui_state;

void ui_start(void);
void ui_stop(void);
/* Takes a copy of s and redraws soon. */
void ui_set(const ui_state *s);
/* Screens off (night mode): stop drawing until resumed. */
void ui_pause(int paused);

#endif

#include "ui.h"

#include <3ds.h>
#include <citro2d.h>

#include "../third/qrcodegen.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define W 400
#define H 240

static LightLock g_lock;
static ui_state g_want, g_have;  /* g_want: from the app; g_have: drawn */
static volatile int g_dirty = 1, g_quit, g_paused;
/* HOME / sleep: the system takes the GPU away. g_hold stops drawing; the
 * APT hook (on the main thread) waits for the frame in progress to end by
 * taking g_frame, so we never draw while the GPU isn't ours. */
static volatile int g_hold, g_ready;
static LightLock g_frame;
static aptHookCookie g_hook;

static void apt_event(APT_HookType type, void *param)
{
    (void)param;
    if (type == APTHOOK_ONSUSPEND || type == APTHOOK_ONSLEEP || type == APTHOOK_ONEXIT) {
        g_hold = 1;
        LightLock_Lock(&g_frame); /* the current frame (if any) finishes */
        LightLock_Unlock(&g_frame);
    } else if (type == APTHOOK_ONRESTORE || type == APTHOOK_ONWAKEUP) {
        g_hold = 0;
        g_dirty = 1;
    }
}
static Thread g_thread;

static u32 col(int r, int g, int b) { return C2D_Color32(r, g, b, 255); }
#define BG col(14, 30, 52)
#define BG2 col(22, 46, 78)
#define CARD col(19, 40, 68)
#define BLUE col(8, 145, 209)
#define WHITE col(255, 255, 255)
#define MUTE col(140, 160, 190)
#define BODY col(60, 64, 72)
#define SCREEN col(150, 220, 255)
#define GREEN col(90, 210, 130)
#define RED col(245, 100, 100)
#define YELLOW col(245, 205, 90)

static C2D_TextBuf g_tb;

/* The QR code of qr_text, made once per text. */
static uint8_t g_qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
static char g_qr_for[72];
static int g_qr_ok;

static void qr_make(const char *t)
{
    static uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    if (strcmp(t, g_qr_for) == 0) return;
    snprintf(g_qr_for, sizeof(g_qr_for), "%s", t);
    g_qr_ok = t[0] && qrcodegen_encodeText(t, tmp, g_qr, qrcodegen_Ecc_MEDIUM, 1, 10,
                                           qrcodegen_Mask_AUTO, true);
}

/* Draws it with its white border: module size m pixels at (x, y). */
static float qr_draw(float x, float y, float m)
{
    int n, i, j;
    if (!g_qr_ok) return 0;
    n = qrcodegen_getSize(g_qr);
    C2D_DrawRectSolid(x, y, 0.5f, (n + 4) * m, (n + 4) * m, C2D_Color32(255, 255, 255, 255));
    for (j = 0; j < n; j++)
        for (i = 0; i < n; i++)
            if (qrcodegen_getModule(g_qr, i, j))
                C2D_DrawRectSolid(x + (i + 2) * m, y + (j + 2) * m, 0.5f, m, m, C2D_Color32(0, 0, 0, 255));
    return (n + 4) * m;
}

/* Text at (x, y) in size s (0.5 ~ 15 px). align: 0 left, 1 right. */
static void text(const char *str, float x, float y, float s, u32 color, int align)
{
    C2D_Text t;
    if (!str || !str[0]) return;
    C2D_TextParse(&t, g_tb, str);
    C2D_TextOptimize(&t);
    if (align == 1) {
        float w;
        C2D_TextGetDimensions(&t, s, s, &w, NULL);
        x -= w;
    }
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.5f, s, s, color);
}

static void rrect(float x, float y, float w, float h, float r, u32 c)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2 * r, h, c);
    C2D_DrawRectSolid(x, y + r, 0.5f, w, h - 2 * r, c);
    C2D_DrawCircleSolid(x + r, y + r, 0.5f, r, c);
    C2D_DrawCircleSolid(x + w - r, y + r, 0.5f, r, c);
    C2D_DrawCircleSolid(x + r, y + h - r, 0.5f, r, c);
    C2D_DrawCircleSolid(x + w - r, y + h - r, 0.5f, r, c);
}

/* The logo at (cx, cy), ring radius R, nodes turned by `turn` radians.
 * depth: this eye's shift per layer (ring behind, 3DS middle, nodes front). */
static void logo(float cx, float cy, float R, float turn, float depth)
{
    int i;
    float k = R / 17.5f; /* icon units (the icon's ring is 17.5) */
    float rx = cx - depth, nx = cx + depth;
    /* ring + spokes: furthest back */
    for (i = 0; i < 48; i++) {
        float a0 = (float)i / 48 * 2 * (float)M_PI, a1 = (float)(i + 1) / 48 * 2 * (float)M_PI;
        C2D_DrawLine(rx + R * cosf(a0), cy + R * sinf(a0), BLUE, rx + R * cosf(a1), cy + R * sinf(a1),
                     BLUE, 3.2f * k, 0.5f);
    }
    for (i = 0; i < 3; i++) {
        float a = turn + (float)(-M_PI / 2 + i * 2 * M_PI / 3);
        C2D_DrawLine(rx + R * cosf(a), cy + R * sinf(a), BLUE, rx + R * 0.62f * cosf(a),
                     cy + R * 0.62f * sinf(a), BLUE, 2.0f * k, 0.5f);
    }
    /* the little 3DS: in the middle */
    rrect(cx - 9 * k, cy - 11 * k, 18 * k, 11 * k, 2 * k, BODY);
    rrect(cx - 7 * k, cy - 9 * k, 14 * k, 7 * k, 1 * k, SCREEN);
    rrect(cx - 8.5f * k, cy + 1 * k, 17 * k, 10 * k, 2 * k, BODY);
    rrect(cx - 5 * k, cy + 3 * k, 10 * k, 6 * k, 1 * k, SCREEN);
    /* nodes: in front */
    for (i = 0; i < 3; i++) {
        float a = turn + (float)(-M_PI / 2 + i * 2 * M_PI / 3);
        float x = nx + R * cosf(a), y = cy + R * sinf(a);
        C2D_DrawCircleSolid(x, y, 0.5f, 4.6f * k, BLUE);
        C2D_DrawCircleSolid(x, y, 0.5f, 3.6f * k, WHITE);
    }
}

static u32 result_color(int c)
{
    return c == 32 ? GREEN : c == 31 ? RED : c == 33 ? YELLOW : WHITE;
}

static void draw_main(const ui_state *s, float turn, float depth)
{
    int i;
    /* header */
    C2D_DrawRectSolid(0, 0, 0.5f, W, 30, BG2);
    logo(16, 15, 9.5f, 0, 0); /* flat: only the big logo gets 3D */
    text("3DS ThingSync", 32, 5, 0.62f, WHITE, 0);
    text(s->version, W - 8, 9, 0.45f, MUTE, 1);

    /* left: who and where */
    text("This 3DS", 10, 36, 0.42f, MUTE, 0);
    text(s->id1, 10, 48, 0.44f, WHITE, 0);
    text(s->id2, 10, 61, 0.44f, WHITE, 0);
    text("Syncing with", 10, 80, 0.42f, MUTE, 0);
    text(s->peer, 10, 92, 0.55f, WHITE, 0);
    text(s->peer_addr, 10, 109, 0.44f, MUTE, 0);
    text("Settings page", 10, 127, 0.42f, MUTE, 0);
    text(s->url2[0] ? s->url2 : s->url[0] ? s->url : "waiting for Wi-Fi", 10, 139, 0.55f,
         s->url[0] ? GREEN : MUTE, 0);
    if (s->url2[0] && s->url[0]) text(s->url, 12, 155, 0.40f, MUTE, 0); /* the IP, under the name */

    /* right: the logo, turning while busy (or the ID as a QR code, to scan
     * with a phone, until a device is set up) */
    rrect(286, 40, 104, 112, 12, CARD);
    if (s->qr_small && g_qr_ok) {
        qr_draw(294, 46, 88.0f / (qrcodegen_getSize(g_qr) + 4));
        text("X: bigger", 338 - 22, 138, 0.38f, MUTE, 0);
    } else {
        logo(338, 96, 34, turn, depth);
    }

    /* status, progress, results */
    text(s->status, 10, 168, 0.5f, YELLOW, 0);
    if (s->bar_pct >= 0) {
        rrect(10, 185, 280, 8, 4, CARD);
        if (s->bar_pct > 0) rrect(10, 185, 280 * (s->bar_pct > 100 ? 100 : s->bar_pct) / 100.0f, 8, 4, BLUE);
        text(s->bar_label, 296, 181, 0.4f, MUTE, 0);
    }
    for (i = 0; i < 3; i++)
        text(s->result[i], 10, 194 + i * 11, 0.4f, result_color(s->result_color), 0);
    text(s->hints[0], 10, 228, 0.36f, MUTE, 0);
}

static void draw_qr_big(const ui_state *s)
{
    float m = 200.0f / (g_qr_ok ? qrcodegen_getSize(g_qr) + 4 : 1), side, x;
    m = (float)(int)m; /* whole pixels: sharper for cameras */
    side = qr_draw(12, (H - (g_qr_ok ? (qrcodegen_getSize(g_qr) + 4) * m : 0)) / 2, m);
    x = side + 24;
    if (s->qr_big == 2) {
        text("Settings page", x, 40, 0.55f, WHITE, 0);
        text("Scan with your phone's\ncamera to open it, or type\nthis in a browser:", x, 64, 0.45f, MUTE, 0);
        text(s->url2[0] ? s->url2 : s->qr_url, x, 124, 0.5f, GREEN, 0);
        if (s->url2[0]) text(s->qr_url, x, 142, 0.4f, MUTE, 0);
        text("X: close", x, 220, 0.42f, MUTE, 0);
    } else {
        text("Scan to add this 3DS", x, 40, 0.55f, WHITE, 0);
        text("In Syncthing on your phone:\nAdd Device, then the QR\nbutton next to Device ID.", x, 64, 0.45f, MUTE, 0);
        text("This 3DS's ID:", x, 124, 0.42f, MUTE, 0);
        text(s->id1, x, 138, 0.36f, WHITE, 0);
        text(s->id2, x, 150, 0.36f, WHITE, 0);
        text("X: settings page QR", x, 220, 0.42f, MUTE, 0);
    }
}

static void draw_menu(const ui_state *s)
{
    int i;
    float y;
    C2D_DrawRectSolid(0, 0, 0.5f, W, 30, BG2);
    logo(16, 15, 9.5f, 0, 0);
    text("3DS ThingSync", 32, 5, 0.62f, WHITE, 0);
    text(s->menu_title, 10, 36, 0.5f, BLUE, 0);
    {
        const char *p;
        int lines = 1;
        for (p = s->menu_title; *p; p++) lines += *p == '\n';
        y = 36 + 15 * lines + 8;
    }
    for (i = 0; i < s->menu_n; i++) {
        int lines = 1;
        const char *p;
        for (p = s->menu_items[i]; *p; p++) lines += *p == '\n';
        if (i == s->menu_sel) rrect(6, y - 2, W - 12, 13.5f * lines + 6, 6, CARD);
        text(i == s->menu_sel ? ">" : "", 12, y, 0.48f, YELLOW, 0);
        text(s->menu_items[i], 24, y, 0.46f, i == s->menu_sel ? WHITE : MUTE, 0);
        y += 13.5f * lines + 8;
        if (y > 220) break;
    }
    text("Up/Down: choose    A: OK    B: cancel", 10, 226, 0.38f, MUTE, 0);
}

static void ui_main(void *arg)
{
    C3D_RenderTarget *left, *right;
    float turn = 0, last_slider = -1;
    int was_held = 0;
    (void)arg;
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    gfxSet3D(true);
    left = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    right = C2D_CreateScreenTarget(GFX_TOP, GFX_RIGHT);
    g_tb = C2D_TextBufNew(4096);
    /* Hooked after citro3d's own, so ours runs first (newest hook first):
     * drawing stops before citro3d hands the GPU back to the system. */
    aptHook(&g_hook, apt_event, NULL);
    g_ready = 1;
    while (!g_quit) {
        float slider = osGet3DSliderState(), depth;
        int animate;
        if (g_paused || g_hold) { /* screens off, or HOME/sleep: draw nothing */
            was_held |= g_hold;
            svcSleepThread(100 * 1000 * 1000LL);
            continue;
        }
        if (was_held) {
            /* Back from HOME: our hook ran before citro3d's restore; give
             * that a moment to finish before touching the GPU again. */
            was_held = 0;
            svcSleepThread(150 * 1000 * 1000LL);
            continue;
        }
        LightLock_Lock(&g_lock);
        if (g_dirty) {
            g_have = g_want;
            g_dirty = 0;
            animate = 1;
        } else {
            animate = g_have.busy && !g_have.menu && !g_have.qr_big;
        }
        LightLock_Unlock(&g_lock);
        if (!animate && slider == last_slider) {
            svcSleepThread(30 * 1000 * 1000LL); /* nothing new: don't redraw */
            continue;
        }
        last_slider = slider;
        if (g_have.busy) turn += 0.06f;
        depth = slider * 5.0f;
        LightLock_Lock(&g_frame);
        if (g_hold) { /* HOME was pressed meanwhile */
            LightLock_Unlock(&g_frame);
            continue;
        }
        C2D_TextBufClear(g_tb);
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TargetClear(left, BG);
        C2D_SceneBegin(left);
        qr_make(g_have.qr_big == 2 ? g_have.qr_url : g_have.qr_text);
        if (g_have.menu) draw_menu(&g_have);
        else if (g_have.qr_big) draw_qr_big(&g_have);
        else draw_main(&g_have, turn, depth);
        C2D_TargetClear(right, BG);
        C2D_SceneBegin(right);
        if (g_have.menu) draw_menu(&g_have);
        else if (g_have.qr_big) draw_qr_big(&g_have);
        else draw_main(&g_have, turn, -depth);
        C3D_FrameEnd(0);
        LightLock_Unlock(&g_frame);
        svcSleepThread(16 * 1000 * 1000LL); /* ~30 frames a second while spinning */
    }
    aptUnhook(&g_hook);
    C2D_TextBufDelete(g_tb);
    C2D_Fini();
    C3D_Fini();
}

void ui_start(void)
{
    s32 prio = 0x30;
    LightLock_Init(&g_lock);
    LightLock_Init(&g_frame);
    memset(&g_want, 0, sizeof(g_want));
    g_want.bar_pct = -1;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    /* Higher priority than the sync, so the screen keeps moving while it
     * works (it sleeps most of the time). */
    g_thread = threadCreate(ui_main, NULL, 32 * 1024, prio - 1, -2, false);
    while (g_thread && !g_ready) svcSleepThread(1000 * 1000LL); /* hook in place before APT runs */
}

void ui_stop(void)
{
    if (!g_thread) return;
    g_quit = 1;
    threadJoin(g_thread, U64_MAX);
    threadFree(g_thread);
    g_thread = NULL;
}

void ui_pause(int paused)
{
    g_paused = paused;
    if (!paused) g_dirty = 1; /* redraw when the screens come back */
}

void ui_set(const ui_state *s)
{
    LightLock_Lock(&g_lock);
    g_want = *s;
    g_dirty = 1;
    LightLock_Unlock(&g_lock);
}

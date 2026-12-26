// OpenDSi UI, second part (included by ui.c): lists, questions, the keyboard, Settings, Wi-Fi, SD card test, first setup.
#include <fcntl.h>
#include "upload.h"
#include "report.h"
#include <time.h>
#include <unistd.h>

// ------------------------------------------------------------- lists ----
typedef struct { char label[34], val[36]; int *num, min, max, step; void (*apply)(int v); bool lock; } row_t;   // num: a slider, else A opens it
#define LR 6
static row_t *l_row; static int l_n, l_top;
static box_t l_box(int i) { return (box_t){ 8, 28 + (i - l_top) * 25, l_n > LR ? 234 : 240, 24 }; }
static void l_item(u16 *fb, int i, bool sel)
{
    box_t b = l_box(i); const row_t *r = l_row + i;
    for (int y = b.y; y < b.y + b.h; y++) memcpy(fb + y * 256 + b.x, bg_bot + y * 256 + b.x, (size_t)b.w * 2);
    card(fb, b.x, b.y, b.w, b.h - 2, 9, sel);
    u16 c = sel ? C_WHITE : C_TEXT, v = sel ? C_WHITE : C_CYAN;
    int right = b.x + b.w - 10;
    draw_text(fb, &ui_font_s, b.x + 11, cap_y(&ui_font_s, b.y, b.h - 2), r->label, c, 31);
    if (r->lock) { right -= 9; draw_tint(fb, &ui_lock, right, b.y + 5, v, 31); right -= 5; }
    char s[36]; snprintf(s, sizeof(s), "%s", r->val);
    if (r->num) {
        snprintf(s, sizeof(s), "%d%s", *r->num, r->val);
        int w = 64, x = 116, f = w * (*r->num - r->min) / (r->max - r->min);
        rfill(fb, x, b.y + 8, w, 6, 3, sel ? RGB(4, 17, 22) : C_PALE, 31);
        if (f > 5) rfill(fb, x, b.y + 8, f, 6, 3, v, 31);
        rfill(fb, x + f - (f > 5 ? 6 : 0), b.y + 6, 10, 10, 5, sel ? C_WHITE : C_CYAN, 31);
    }
    fit(&ui_font_s, s, right - b.x - 20 - text_w(&ui_font_s, r->label));
    draw_text(fb, &ui_font_s, right - text_w(&ui_font_s, s), cap_y(&ui_font_s, b.y, b.h - 2), s, v, 31);
}
static void l_draw(int sel, bool two)                                     // the rows; two: the work of two pictures (the list scrolls at 60 fps)
{
    memcpy(bot_buf + 26 * 256, bg_bot + 26 * 256, 152 * 512);
    for (int r = 0; r < LR && l_top + r < l_n; r++) { if (two && r == LR / 2) { ui_idle(); vb_wait(); } l_item(bot_buf, l_top + r, false); }
    if (l_n > LR) { int h = 146 * LR / l_n; rfill(bot_buf, 247, 28 + (146 - h) * l_top / (l_n - LR), 3, h, 1, C_CYAN, 31); }
    if (sel < l_n) { l_item(sel_buf, sel, true); sel_box = l_box(sel); }
    bot_rows(26, 178);
}
static void l_all(const char *title, const char *help, int sel)
{
    memcpy(bot_buf, bg_bot, sizeof(bg_bot));
    text_mid(bot_buf, &ui_font_m, 128, 6, 16, title, C_TEXT);
    text_mid(bot_buf, &ui_font_xs, 128, 179, 11, help, C_SOFT);
    l_draw(sel, false); bot_rows(0, 192);
}
// Returns the row (A or touch), -1: B, -2: the caller of the UI has work. tick: called each frame; true = the rows changed.
static int list_run(const char *title, const char *help, row_t *rows, int *pn, int sel, bool (*tick)(void))
{
    l_row = rows; l_n = *pn; l_top = sel >= LR ? sel - LR / 2 : 0;
    if (l_top > l_n - LR) l_top = l_n > LR ? l_n - LR : 0;
    ui_where = 3; sel_box.h = 0;
    fade_t f = { sel, sel, FADE };
    l_all(title, help, sel);
    for (;;) {
        ui_idle(); vb_wait(); top_tick(); keys_read();
        if (polled) return -2;
        int s = f.sel, n = s;
        if (tick && tick()) { l_n = *pn; l_draw(s, true); }
        if (kd & (KEY_B | KEY_SELECT)) return -1;
        if (!l_n) continue;
        if (kr & KEY_UP) n = (s + l_n - 1) % l_n;
        if (kr & KEY_DOWN) n = (s + 1) % l_n;
        int hit = -1;
        if (kd & KEY_TOUCH) {
            touchPosition t; touchRead(&t);
            for (int i = l_top; i < l_n && i < l_top + LR; i++) { box_t b = l_box(i); if (t.py >= b.y && t.py < b.y + b.h) hit = n = i; }
        }
        int top = n < l_top ? n : n >= l_top + LR ? n - LR + 1 : l_top;
        if (top != l_top) { l_top = top; f.sel = f.old = n; f.t = FADE; l_draw(n, true); }
        else {
            if (n != s) { l_item(sel_buf, n, true); sel_box = l_box(n); }
            fade_go(&f, n, l_box);
        }
        row_t *r = rows + n;
        if (r->num) {
            int v = *r->num;
            if (kr & KEY_LEFT) v -= r->step;
            if (kr & KEY_RIGHT) v += r->step;
            if (keysHeld() & KEY_TOUCH) { touchPosition t; touchRead(&t); box_t b = l_box(n); if (t.px >= 106 && t.px < 190 && t.py >= b.y && t.py < b.y + b.h) v = r->min + ((t.px - 116) * (r->max - r->min) / 64 + r->step / 2) / r->step * r->step; }
            if (v < r->min) v = r->min;
            if (v > r->max) v = r->max;
            if (v != *r->num) { *r->num = v; if (r->apply) r->apply(v); l_item(bot_buf, n, false); l_item(sel_buf, n, true); if (f.t >= FADE) box_mix(l_box(n), 32); }
        } else if ((kd & KEY_A) || hit >= 0) { while (f.t < FADE) { vb_wait(); fade_go(&f, n, l_box); } return n; }
    }
}

// --------------------------------------------------------- questions ----
static const char *q_btn[2];
static box_t q_box(int i) { return q_btn[1] ? (box_t){ 10 + i * 120, 146, 116, 34 } : (box_t){ 64, 146, 128, 34 }; }
static void msg_page(const char *title, const char *const *ln, int n)     // title and centered lines on a white panel
{
    sel_box.h = 0; ui_where = 4;
    memcpy(bot_buf, bg_bot, sizeof(bg_bot));
    text_mid(bot_buf, &ui_font_m, 128, 8, 18, title, C_TEXT);
    rfill(bot_buf, 10, 32, 236, 104, 12, C_LINE, 31); rfill(bot_buf, 11, 33, 234, 102, 11, C_CARD, 31);
    for (int i = 0; i < n; i++) text_mid(bot_buf, &ui_font_s, 128, 84 - n * 9 + i * 18, 18, ln[i], C_TEXT);
    bot_rows(0, 192);
}
static int ask(const char *title, const char *const *ln, int n, const char *b0, const char *b1)   // 0 / 1: button, -1: B, -2: work
{
    msg_page(title, ln, n);
    q_btn[0] = b0; q_btn[1] = b1;
    for (int i = 0; i < (b1 ? 2 : 1); i++) for (int s = 0; s < 2; s++) {
        box_t b = q_box(i); u16 *fb = s ? sel_buf : bot_buf;
        if (s) for (int y = b.y; y < b.y + b.h; y++) memcpy(fb + y * 256 + b.x, bg_bot + y * 256 + b.x, (size_t)b.w * 2);
        card(fb, b.x, b.y, b.w, b.h - 2, 16, s);
        text_mid(fb, &ui_font_m, b.x + b.w / 2, b.y, b.h - 2, q_btn[i], s ? C_WHITE : C_TEXT);
    }
    fade_t f = { 0, 0, FADE }; sel_box = q_box(0);
    for (;;) {
        ui_idle(); vb_wait(); top_tick(); keys_read();
        if (polled) return -2;
        int n2 = f.sel, hit = -1;
        if (b1 && (kd & (KEY_LEFT | KEY_RIGHT))) n2 = !n2;
        if (kd & KEY_TOUCH) { touchPosition t; touchRead(&t); for (int i = 0; i < (b1 ? 2 : 1); i++) { box_t b = q_box(i); if (t.px >= b.x && t.px < b.x + b.w && t.py >= b.y && t.py < b.y + b.h) hit = n2 = i; } }
        fade_go(&f, n2, q_box); sel_box = q_box(n2);
        if ((kd & KEY_A) || hit >= 0) { while (f.t < FADE) { vb_wait(); fade_go(&f, n2, q_box); } return n2; }
        if (kd & KEY_B) return -1;
    }
}

// ------------------------------------------------- loading, errors ----
void ui_loading(void)
{
    static const char *const l[] = { "To leave the game, hold", "L + R + START + SELECT." };
    msg_page("Loading", l, 2);
    for (int y = 170; y < 190; y++) memcpy(top_fb(page ^ 1) + y * 256, bg_top + y * 256, 512);     // no button hints
    vb_wait();
    BG_PALETTE[0] = BG_PALETTE_SUB[0] = DARK ? pal->bg0 & 0x7FFF : 0x7FFF;     // the DS loader takes the picture memory: the color of the menu
    ui_close();
}
void ui_error(const char *title, const char *text, const char *cause)
{
    setBrightness(3, DARK ? -16 : 16); ui_video(); polled = false; ui_hints = 0;
    top_home();
    char c[48];
    const char *l[] = { text, c };
    rep_fail(title, cause, nrec ? recs[0] : "", c);                     // T253: also into CRASH.LOG
    __asm__ volatile("b 1f\n .space 14\n1:");                    // T253: the code behind keeps its place
    msg_page(title, l, 2); vb_wait(); vb_wait();
    setBrightness(3, 0);
    ask(title, l, 2, "OK", NULL);
    ui_hints = 1;
}

// ---------------------------------------------------------- keyboard ----
enum { K_SHIFT = 1, K_BACK, K_SYM, K_OK, K_SPACE = 32 };
typedef struct { u8 x, y, w; char c; } kbkey_t;
static kbkey_t kb[48]; static int kb_n, kb_shift, kb_sym;
static box_t kb_box(int i) { return (box_t){ kb[i].x, kb[i].y, kb[i].w, 25 }; }
static void kb_add(int x, int y, int w, char c) { kb[kb_n++] = (kbkey_t){ (u8)x, (u8)y, (u8)w, c }; }
static void kb_line(int x, int y, const char *s) { for (; *s; s++, x += 24) kb_add(x, y, 23, *s); }
static void kb_make(void)
{
    static const char *const L[3][3] = { { "qwertyuiop", "asdfghjkl", "zxcvbnm" }, { "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" }, { "!@#$%^&*()", "-_=+[]{}|", ";:'\"<>?" } };
    int p = kb_sym ? 2 : kb_shift ? 1 : 0;
    kb_n = 0;
    kb_line(8, 54, "1234567890"); kb_line(8, 80, L[p][0]); kb_line(kb_sym ? 8 : 20, 106, L[p][1]); kb_line(44, 132, L[p][2]);
    kb_add(8, 132, 35, kb_sym ? '\\' : K_SHIFT); kb_add(212, 132, 35, K_BACK);
    kb_add(8, 158, 47, K_SYM); kb_add(56, 158, 23, ','); kb_add(80, 158, 71, K_SPACE); kb_add(152, 158, 23, '.'); kb_add(176, 158, 23, kb_sym ? '`' : '/'); kb_add(200, 158, 47, K_OK);
    if (kb_sym) kb_add(224, 106, 23, '~');
}
static void kb_key(u16 *fb, int i, bool sel)
{
    box_t b = kb_box(i); char c = kb[i].c;
    for (int y = b.y; y < b.y + b.h; y++) memcpy(fb + y * 256 + b.x, bg_bot + y * 256 + b.x, (size_t)b.w * 2);
    card(fb, b.x, b.y, b.w, b.h - 2, 5, sel);
    u16 t = sel ? C_WHITE : C_TEXT; int cx = b.x + b.w / 2;
    if (c == K_SHIFT) draw_tint(fb, &ui_shift, cx - 6, b.y + 6, sel ? C_WHITE : kb_shift ? C_CYAN : C_TEXT, 31);
    else if (c == K_BACK) draw_tint(fb, &ui_back, cx - 8, b.y + 6, t, 31);
    else { char s[8] = { c, 0 }; text_mid(fb, c == K_SYM || c == K_SPACE ? &ui_font_s : &ui_font_m, cx, b.y, b.h - 2, c == K_SYM ? (kb_sym ? "ABC" : "#+=") : c == K_OK ? "OK" : c == K_SPACE ? "space" : s, t); }
}
static void kb_text(const char *s)
{
    memcpy(bot_buf + 24 * 256, bg_bot + 24 * 256, 28 * 512);
    rfill(bot_buf, 8, 26, 239, 23, 7, C_CYAN, 31); rfill(bot_buf, 9, 27, 237, 21, 6, C_CARD, 31);
    while (text_w(&ui_font_s, s) > 218) s++;                              // the end of a long text
    int x = draw_text(bot_buf, &ui_font_s, 16, cap_y(&ui_font_s, 26, 23), s, C_TEXT, 31);
    rfill(bot_buf, x + 1, 31, 2, 13, 0, C_CYAN, 31);
    bot_rows(24, 52);
}
static void kb_all(int sel) { for (int i = 0; i < kb_n; i++) kb_key(bot_buf, i, false); kb_key(sel_buf, sel, true); sel_box = kb_box(sel); bot_rows(0, 192); }
static int kb_go(int i, int dx, int dy)                                  // the nearest key in a direction
{
    int cx = kb[i].x * 2 + kb[i].w, cy = kb[i].y, best = i, bd = 1 << 30;
    for (int k = 0; k < kb_n; k++) {
        int x = kb[k].x * 2 + kb[k].w - cx, y = kb[k].y - cy;
        if (k == i || (dx && (y || x * dx <= 0)) || (dy && y * dy <= 0)) continue;
        int d = dx ? abs(x) : abs(y) * 100 + abs(x);
        if (d < bd) { bd = d; best = k; }
    }
    return best;
}
static int keyboard(const char *title, char *s, int max)                 // 1: OK, 0: B on an empty text (back), -2: work
{
    kb_shift = kb_sym = 0; kb_make(); sel_box.h = 0; ui_where = 5;
    memcpy(bot_buf, bg_bot, sizeof(bg_bot));
    text_mid(bot_buf, &ui_font_s, 128, 6, 16, title, C_TEXT);
    fade_t f = { 10, 10, FADE };
    kb_text(s); kb_all(f.sel);
    for (;;) {
        ui_idle(); vb_wait(); top_tick(); keys_read();
        if (polled) return -2;
        int n = f.sel, hit = -1, len = (int)strlen(s);
        if (kr & KEY_LEFT) n = kb_go(n, -1, 0);
        if (kr & KEY_RIGHT) n = kb_go(n, 1, 0);
        if (kr & KEY_UP) n = kb_go(n, 0, -1);
        if (kr & KEY_DOWN) n = kb_go(n, 0, 1);
        if (kd & KEY_TOUCH) { touchPosition t; touchRead(&t); for (int i = 0; i < kb_n; i++) { box_t b = kb_box(i); if (t.px >= b.x && t.px <= b.x + b.w && t.py >= b.y && t.py <= b.y + b.h) hit = n = i; } }
        if (n != f.sel) { kb_key(sel_buf, n, true); sel_box = kb_box(n); }
        fade_go(&f, n, kb_box);
        char c = (hit >= 0 || (kd & KEY_A)) ? kb[n].c : 0;
        if (kd & KEY_START) return 1;
        if (kd & KEY_L) c = K_SHIFT;
        if (kd & KEY_R) c = K_SYM;
        if (kr & KEY_B) { if (!len) return 0; c = K_BACK; }
        if (!c) continue;
        if (c == K_OK) return 1;
        if (c == K_BACK) { if (len) s[len - 1] = 0; }
        else if (c == K_SHIFT || c == K_SYM) { if (c == K_SHIFT) { kb_shift = !kb_shift; kb_sym = 0; } else kb_sym = !kb_sym;
            kb_make(); if (n >= kb_n) n = kb_n - 1;
            memcpy(bot_buf + 52 * 256, bg_bot + 52 * 256, 140 * 512); f.sel = f.old = n; f.t = FADE; kb_all(n); continue; }
        else if (len < max) { s[len] = c; s[len + 1] = 0; }
        kb_text(s);
    }
}

// ------------------------------------------------------------- Wi-Fi ----
static row_t *w_rows; static int w_n, w_fix; static u32 w_t0;          // w_fix: rows before the networks
static bool wifi_tick(void)                                              // new networks appear in the list while it is open
{
    int n = net_scan_n();
    if (n + w_fix == w_n || tm_ms() - w_t0 > 15000) return false;
    for (int i = w_n - w_fix; i < n; i++) { row_t *r = w_rows + w_fix + i; memset(r, 0, sizeof(*r)); char s[33]; net_scan_get(i, s, &r->lock); snprintf(r->label, sizeof(r->label), "%s", s); fit(&ui_font_s, r->label, 190); }
    w_n = n + w_fix;
    return true;
}
static int wifi_run(void)                                                // -2: work, else 0
{
    static const char *const wait_l[] = { "Starting Wi-Fi..." };
    msg_page("Wi-Fi", wait_l, 1); vb_wait(); vb_wait();
    if (!net_scan_open()) { static const char *const e[] = { "Wi-Fi does not start on this console." }; net_scan_close(false, false); return ask("Wi-Fi", e, 1, "OK", NULL) == -2 ? -2 : 0; }
    w_rows = calloc(18, sizeof(row_t));
    if (!w_rows) return 0;
    snprintf(w_rows[0].label, 34, "Use the DSi's own settings"); snprintf(w_rows[1].label, 34, "Turn Wi-Fi off");
    w_fix = strcmp(net_ui_ssid(), "Off") ? 2 : 1;
    int res = 0, sel = 0;
    for (;;) {
        w_n = w_fix; w_t0 = tm_ms();
        if (!net_scan_n()) { static const char *const se[] = { "Searching for networks..." }; msg_page("Wi-Fi", se, 1); while (tm_ms() - w_t0 < 2000) { ui_idle(); vb_wait(); } net_scan_sort(); }   // the strongest first
        wifi_tick();
        int i = list_run("Choose your network", "A: select     B: back", w_rows, &w_n, sel, wifi_tick);
        if (i < 0) { net_scan_close(false, false); res = i == -2 ? -2 : 0; break; }
        if (i == 1 && w_fix == 2) { net_scan_close(false, true); break; }
        sel = i;
        char pass[65] = ""; bool lock = false; char ssid[34] = "";
        if (i >= w_fix) {
            net_scan_get(i - w_fix, ssid, &lock);
            if (lock) { char t[60]; snprintf(t, sizeof(t), "Password for %.32s", ssid); fit(&ui_font_s, t, 236); int k = keyboard(t, pass, 63); if (k == -2) { net_scan_close(false, false); res = -2; break; } if (!k) continue; }
        }
        static const char *const con[] = { "Connecting...", "This can take up to 20 seconds." };
        msg_page("Wi-Fi", con, 2);
        net_join(i >= w_fix ? i - w_fix : -1, pass);
        u32 t0 = tm_ms();
        while (!net_online() && !net_join_failed() && tm_ms() - t0 < 25000) { ui_idle(); vb_wait(); top_tick(); }
        if (net_online()) {
            net_scan_close(true, true); clock_start();
            static const char *const ok[] = { "Connected.", "OpenDSi sets the clock from the", "Internet at each start." };
            res = ask("Wi-Fi", ok, 3, "OK", NULL) == -2 ? -2 : 0;
            break;
        }
        static const char *const bad[] = { "OpenDSi could not connect.", "Check the password and the", "distance to the router." };
        int a = ask("Wi-Fi", bad, 3, "Try again", "Cancel");
        if (a) { net_scan_close(false, false); res = a == -2 ? -2 : 0; break; }
    }
    free(w_rows); w_rows = NULL;
    return res;
}

// ------------------------------------------------------------ region ----
static int region_run(void)
{
    int n = clock_nzone, i;
    row_t *r = calloc((size_t)n, sizeof(row_t));
    if (!r) return 0;
    for (i = 0; i < n; i++) {
        int tz = clock_zones[i].tz, a = abs(tz);
        snprintf(r[i].label, 34, "%s", clock_zones[i].name);
        if (tz) snprintf(r[i].val, 36, "%c%d:%02d", tz < 0 ? '-' : '+', a / 60, a % 60); else snprintf(r[i].val, 36, "UTC");
    }
    i = list_run("Your region", "Used for the internet clock", r, &n, clock_zone(), NULL);
    free(r);
    if (i >= 0) clock_set_zone(i);
    return i == -2 ? -2 : 0;
}

// ------------------------------------------------------ SD card test ----
#define SDT_FILE ODSI_DIR "/speed.tmp"
#define SDT_MB 4
#define SDT_US 6000000                                                 // the longest time for each part
static void bar(u32 a, u32 n) { rfill(bot_buf, 38, 100, 180, 10, 5, C_PALE, 31); u32 w = 180 * a / n; if (w > 9) rfill(bot_buf, 38, 100, (int)w, 10, 5, C_CYAN, 31); bot_rows(98, 112); vb_wait(); }
static bool sd_test(u32 *rd, u32 *wr, u32 *acc)                          // KB/s, KB/s, average time of a 4 KB read at a random place (us)
{
    enum { B = 65536, N = SDT_MB * 16, Q = 96 };
    u8 *b = memalign(32, B); if (!b) return false;
    for (u32 i = 0; i < B; i++) b[i] = (u8)(i * 7 + (i >> 8));
    bool ok = false; u32 t, n = 0, m = 0, tw = 0, tr = 0, ta = 0, sum = 0;
    int f = open(SDT_FILE, O_CREAT | O_TRUNC | O_RDWR, 0666);
    if (f >= 0) {
        ok = true;
        for (; n < N && ok && tw < SDT_US; n++) { t = tm_us(); ok = write(f, b, B) == B; tw += tm_us() - t; crash_main_beat++; if (n % 4 == 3) bar(n + 1, 2 * N + Q); }      // a slow card: fewer blocks
        t = tm_us(); fsync(f); tw += tm_us() - t; crash_main_beat++;
        lseek(f, 0, SEEK_SET);
        for (; m < n && ok && tr < SDT_US; m++) { t = tm_us(); ok = read(f, b, B) == B; tr += tm_us() - t; crash_main_beat++; for (u32 k = 0; k < B; k += 4099) if (b[k] != (u8)(k * 7 + (k >> 8))) sum++; if (m % 4 == 3) bar(N + m + 1, 2 * N + Q); }
        u32 r = 12345;
        for (u32 i = 0; i < Q && ok; i++) { r = r * 1103515245u + 12345u; t = tm_us(); lseek(f, (off_t)((r >> 8) % (n * 16)) * 4096, SEEK_SET); ok = read(f, b, 4096) == 4096; ta += tm_us() - t; crash_main_beat++; if (i % 16 == 15) bar(2 * N + i + 1, 2 * N + Q); }
        close(f); remove(SDT_FILE);
    }
    free(b);
    if (!ok || !tw || !tr) return false;
    *wr = (u32)((u64)n * 64 * 1000000 / tw); *rd = (u32)((u64)m * 64 * 1000000 / tr); *acc = ta / Q;
    BOOTLOG("SDTEST", "read_kbs=%lu write_kbs=%lu access_us=%lu wrong=%lu", (unsigned long)*rd, (unsigned long)*wr, (unsigned long)*acc, (unsigned long)sum);
    return !sum;
}
static int sdtest_run(void)
{
    static const char *const l0[] = { "Testing the speed of your SD card...", "" };
    u32 rd = 0, wr = 0, ac = 0;
    msg_page("SD card", l0, 2); vb_wait();
    for (u32 t = tm_ms(); net_joining() && tm_ms() - t < 30000;) { ui_idle(); vb_wait(); top_tick(); }
    bool ok = sd_test(&rd, &wr, &ac);
    char a[48], b[48]; const char *l[4] = { a, b, "", "" };
    if (!ok) { l[0] = "The test failed."; l[1] = "Check the card and its free space."; }
    else {
        bool slow = rd < SD_SLOW_KBS || ac > SD_SLOW_US;
        snprintf(a, sizeof(a), "Read %lu.%lu MB/s, write %lu.%lu MB/s", (unsigned long)(rd / 1024), (unsigned long)(rd % 1024 * 10 / 1024), (unsigned long)(wr / 1024), (unsigned long)(wr % 1024 * 10 / 1024));
        snprintf(b, sizeof(b), "Access time %lu.%lu ms", (unsigned long)(ac / 1000), (unsigned long)(ac % 1000 / 100));
        l[2] = slow ? "This card is slow. Games can stutter" : "Your card is fast enough"; l[3] = slow ? "when they load data. Try another card." : "for OpenDSi.";
    }
    return ask("SD card", l, ok ? 4 : 2, "OK", NULL) == -2 ? -2 : 0;
}

// ---------------------------------------------------------- settings ----
__attribute__((noinline, section(".latez"))) int ui_settings(ui_setting_t *it, int n)
{
    ui_video(); polled = false; top_home();
    static int sel;
    for (;;) {
        row_t r[10]; memset(r, 0, sizeof(r));
        for (int i = 0; i < n; i++) { snprintf(r[i].label, 34, "%s", it[i].label); snprintf(r[i].val, 36, "%s", it[i].suffix); r[i].num = it[i].val; r[i].min = it[i].min; r[i].max = it[i].max; r[i].step = it[i].step; r[i].apply = it[i].apply; }
        static const char *const dk[] = { "Off", "On", "At night" };
        const char *const lb[6] = { "Dark mode", "Wi-Fi", "Region", "Look for updates", "Crash reports", "SD card test" }, *const vl[6] = { dk[ui_dark % 3], net_ui_ssid(), clock_zones[clock_zone()].name, upd_off ? "Off" : "On", rep_on == 1 ? "On" : "Off", "Start" };
        for (int i = 0; i < 6; i++) { snprintf(r[n + i].label, 34, "%s", lb[i]); snprintf(r[n + i].val, 36, "%s", vl[i]); }
        int cnt = n + 6, i = list_run("Settings", "LEFT / RIGHT: change    A: open    B: back", r, &cnt, sel, NULL);
        if (i < 0) return i == -2 ? UI_POLL : UI_BACK;
        sel = i;
        i -= n;
        if (!i) { ui_dark = (ui_dark + 1) % 3; ui_video(); top_home(); continue; }
        if (i == 3) { upd_off = !upd_off; continue; }
        if (i == 4) { rep_set(rep_on == 1 ? 2 : 1); continue; }
        if ((i == 1 ? wifi_run() : i == 2 ? region_run() : sdtest_run()) == -2) return UI_POLL;
    }
}

// ------------------------------------------------------- first setup ----
#define SETUP_FILE ODSI_DIR "/setup.cfg"
// Problem reports: asked one time, when the console has Wi-Fi. "No thanks" is the first button: a quick A at the start is not a yes. True: the caller has work.
__attribute__((noinline, section(".latez"))) static bool rep_ask(void)
{
    extern void cfg_save(void);
    static const char *const l[] = { "They help us fix games that crash.", "No files, saves or Wi-Fi data.", "You can turn this off in Settings." };
    { extern void nds_box_read(void); nds_box_read(); }                // the last DS game
    if (rep_cfg() || !isDSiMode() || !net_ui_state()) return false;
    ui_hints = 0; top_home();
    int a = ask("Send crash reports?", l, 3, "No thanks", "Yes");
    ui_hints = 1;
    if (a == -2) return true;
    if (a >= 0) { rep_set(a ? 1 : 2); cfg_save(); }
    return false;
}
static bool setup_needed(void)
{
    struct stat s;
    return stat(ODSI_DIR, &s) == 0 && stat(SETUP_FILE, &s) != 0;        // no SD card: no setup
}
static int ui_setup(void)
{
    mkdir("/roms", 0777); mkdir("/roms/gba", 0777); mkdir("/roms/nds", 0777);
    top_home();
    static const char *const hi[] = { "Welcome to OpenDSi!", "Three short steps: your region,", "an SD card test, and Wi-Fi." };
    static const char *const wf[] = { "With Wi-Fi you can add games from", "your computer or phone, and OpenDSi", "sets the clock. This is optional." };
    static const char *const end[] = { "OpenDSi is ready.", "Copy your games to the SD card:", "/roms/gba and /roms/nds" };
    int a = ask("First setup", hi, 3, "Start", "Skip");
    if (a == -2) return UI_POLL;
    if (!a) {
        if (region_run() == -2 || sdtest_run() == -2) return UI_POLL;
        a = ask("Wi-Fi", wf, 3, "Set up", "Not now");
        if (a == -2 || (!a && wifi_run() == -2)) return UI_POLL;
    }
    FILE *f = fopen(SETUP_FILE, "w");
    if (f) { fprintf(f, "done=%s\n", ODSI_VERSION); fclose(f); }
    if (ask("First setup", end, 3, "OK", NULL) == -2) return UI_POLL;
    return UI_BACK;
}

// ---------------------------------------------- restart into this file ----
// A restart (after a GBA game or a crash) goes through Unlaunch. It would start the file that starts at power-on, or show its list. This block
// tells it to start OpenDSi again (GBATEK, "2000800h - Unlaunch Auto-load feature"). The 1 KB is the start code of this program (crt0): its
// work is done. Without Unlaunch nothing reads it.
void ui_self(int argc, char **argv)
{
    const char *p = argc > 0 && argv && argv[0] ? argv[0] : "", *c = strchr(p, ':');
    struct stat s;
    snprintf(self_path, sizeof(self_path), "%s", c ? c + 1 : p);
    if (self_path[0] != '/') snprintf(self_path, sizeof(self_path), "%s", stat("/OpenDSi.nds", &s) ? "" : "/OpenDSi.nds");
    BOOTLOG("BOOT", "argv=%s self=%s", p, self_path);
}
void ui_restart_block(u16 *b)
{
    u16 *n = b + 0x38 / 2;
    if (!isDSiMode() || !self_path[0]) return;
    for (int i = 0; i < 0x200; i++) b[i] = 0;
    memcpy(b, "AutoLoadInfo", 12); b[6] = 0x3F0; b[8] = 1;
    for (const char *q = "sdmc:"; *q;) *n++ = (u8)*q++;
    for (const u8 *q = (const u8 *)self_path; *q;) {                     // UTF-8 -> 16 bit
        u32 v = *q++;
        if (v >= 0xE0 && q[0] && q[1]) { v = (v & 15) << 12 | (q[0] & 63u) << 6 | (q[1] & 63u); q += 2; }
        else if (v >= 0xC0 && q[0]) v = (v & 31) << 6 | (*q++ & 63u);
        *n++ = (u16)v;
    }
    b[7] = swiCRC16(0xFFFF, b + 8, 0x3F0);
    DC_FlushRange(b, 0x400);
}
void ui_restart_self(void) { uintptr_t at = 0x02000800; asm("" : "+r"(at)); ui_restart_block((u16 *)at); }

// UITEST n (autorun): the home screen and the browser with n made-up key presses; the log has the missed pictures and the time of each part.
static void test_log(const char *what)
{
    BOOTLOG("UITEST", "%s entries=%d open_us=%lu", what, nent, (unsigned long)ui_open_us);
    ui_close();
    for (int i = 0; i < 12; i++) if (ui_pn[i]) BOOTLOG("UITEST", "part=%d count=%lu max_us=%lu", i, (unsigned long)ui_pn[i], (unsigned long)ui_pm[i]);   // idle, scroll, list, top, row, fade, tabs, home fade, status, clock, copy bottom, copy top
    for (int i = 0; i < 8; i++) if (ui_bad[i].us) BOOTLOG("UITEST", "late us=%lu frame=%lu part=%lu part_us=%lu yield_us=%lu", (unsigned long)ui_bad[i].us, (unsigned long)ui_bad[i].frame, (unsigned long)ui_bad[i].part, (unsigned long)ui_bad[i].part_us, (unsigned long)ui_bad[i].yield_us);
    memset(ui_pn, 0, sizeof(ui_pn)); memset(ui_pm, 0, sizeof(ui_pm)); memset(ui_bad, 0, sizeof(ui_bad));
}
static u32 test_t0;                                                      // the Wi-Fi test may take 120 s, then the console restarts
static void test_idle(void) { ui_idle(); vb_wait(); if (tm_ms() - test_t0 > 120000) { BOOTLOG("UITEST", "timeout"); tm_flush(); systemReboot(); } }
static void wait_ms(u32 ms) { for (u32 t = tm_ms(); tm_ms() - t < ms;) test_idle(); }
static void test_wifi(void)                                              // UITEST 0 with /OpenDSi/host.off: the Wi-Fi screen's steps with the network of wifi.cfg
{
    ui_video();
    char ss[34], pw[65], s[34]; bool lk; int k = -1;
    net_test_cfg(ss, pw);
    u32 t = tm_ms(); bool ok = net_scan_open();
    BOOTLOG("UITEST", "wifi open=%d ms=%lu", ok, (unsigned long)(tm_ms() - t));
    for (int i = 0; i < 6; i++) { wait_ms(1000); int n = net_scan_n(); BOOTLOG("UITEST", "scan s=%d networks=%d", i + 1, n); }
    for (int i = 0; i < net_scan_n(); i++) { net_scan_get(i, s, &lk); if (!strcmp(s, ss)) k = i; }
    for (int pass = 0; pass < 2; pass++) {                               // first with a wrong password
        t = tm_ms(); if (k >= 0) net_join(k, pass ? pw : "wrongpass123");
        while (k >= 0 && !net_online() && !net_join_failed() && tm_ms() - t < 25000) test_idle();
        BOOTLOG("UITEST", "join found=%d right=%d online=%d ms=%lu", k >= 0, pass, net_online(), (unsigned long)(tm_ms() - t));
    }
    clock_start();
    t = tm_ms(); while (!clock_state() && tm_ms() - t < 12000) test_idle();
    BOOTLOG("UITEST", "clock=%d ms=%lu", clock_state(), (unsigned long)(tm_ms() - t));
    int z = clock_zone(); time_t a = time(NULL); clock_set_zone(z == 7 ? 15 : 7); time_t b = time(NULL); clock_set_zone(z); BOOTLOG("UITEST", "zone shift_min=%ld back_min=%ld", (long)(b - a) / 60, (long)(time(NULL) - a) / 60);
    u32 rd, wr, ac; ok = sd_test(&rd, &wr, &ac); BOOTLOG("UITEST", "sd ok=%d", ok);
    ok = net_scan_open(); wait_ms(4000);                                 // the Wi-Fi screen once more: the radio goes off and on, a new scan, a join
    BOOTLOG("UITEST", "again open=%d new=%d", ok, net_scan_new());
    t = tm_ms(); if (k >= 0) net_join(k, pw);
    while (k >= 0 && !net_online() && !net_join_failed() && tm_ms() - t < 25000) test_idle();
    BOOTLOG("UITEST", "join again online=%d ms=%lu", net_online(), (unsigned long)(tm_ms() - t));
    ui_close(); BOOTLOG("UITEST", "end");
}
static void test_update(void);
__attribute__((section(".text.test_ui"))) void ui_test(int n)
{
    if (n == 3) { int r = ui_upload(240); BOOTLOG("UITEST", "upload end=%d files=%d", r, up.files); tm_flush(); ui_close(); systemReboot(); for (;;) { crash_main_beat++; swiWaitForVBlank(); } }     // back to the installed version
    if (n == 4) { test_update(); return; }
    if (n == 2) { ui_restart_self(); BOOTLOG("UITEST", "restart self=%s", self_path); tm_flush(); systemReboot(); for (;;) { crash_main_beat++; swiWaitForVBlank(); } }
    if (!n) { test_t0 = tm_ms(); test_wifi(); BOOTLOG("UITEST", "restart"); tm_flush(); systemReboot(); }      // always back to the installed version
    char p[256];
    if (n == 1) { p[0] = 0; ui_video(); top_home(); int r = keyboard("Password for My Network", p, 63); BOOTLOG("UITEST", "keyboard=%d text=%s", r, p); ui_close(); return; }
    bool q = n < 0; if (q) { n = -n; ui_nonet = true; }         // as for a user: no link to a computer
    demo_i = 0; demo_n = (u32)n; ui_home(false); test_log("home");
    demo_i = n > 200 ? (u32)n - 200 : 0; ui_home(false); demo_i = 0; ui_browse(UI_GBA, p, sizeof(p)); test_log("browser");
    demo_i = n > 60 ? (u32)n - 60 : 0; ui_browse(UI_GBA, p, sizeof(p)); demo_i = n > 60 ? (u32)n - 60 : 0; ui_home(false); test_log("home again");
    static int tv[3] = { 50, 10, 3 };
    ui_setting_t it[3] = { { "Game volume", &tv[0], 0, 100, 10, " %", NULL }, { "DSi volume", &tv[1], 0, 31, 1, " / 31", NULL }, { "Brightness", &tv[2], 1, 5, 1, " / 5", NULL } };
    demo_i = n > 200 ? (u32)n - 200 : 0; ui_settings(it, 3); test_log("settings");
    demo_i = n > 200 ? (u32)n - 200 : 0; ui_video(); polled = false; top_home(); region_run(); test_log("region");
    demo_n = 0; ui_nonet = false; BOOTLOG("UITEST", "end");
}

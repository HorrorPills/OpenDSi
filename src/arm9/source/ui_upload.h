// OpenDSi UI, third part (included by ui.c): the screen of the upload mode. The web server: upload.c.
static u32 u_t; static bool u_stop, u_look;
static void u_panel(void) { rfill(bot_buf, 10, 32, 236, 104, 12, C_LINE, 31); rfill(bot_buf, 11, 33, 234, 102, 11, C_CARD, 31); bot_rows(32, 136); }
static void u_mb(char *s, size_t n, u32 v) { snprintf(s, n, "%lu.%lu", (unsigned long)(v >> 20), (unsigned long)(((v & 0xFFFFF) * 10) >> 20)); }
static void u_button(const char *t)                                     // one button, always selected
{
    box_t b = { 64, 146, 128, 34 };
    for (int y = b.y; y < b.y + b.h; y++) memcpy(bot_buf + y * 256 + b.x, bg_bot + y * 256 + b.x, (size_t)b.w * 2);
    card(bot_buf, b.x, b.y, b.w, b.h - 2, 16, true);
    text_mid(bot_buf, &ui_font_m, b.x + b.w / 2, b.y, b.h - 2, t, C_WHITE);
    bot_rows(b.y, b.y + b.h);
}
void up_moved(const char *from, const char *to)                         // favorites and recent games follow a file
{
    lists_load();
    int i = fav_find(from), j = 0;
    if (i >= 0) {
        if (to) snprintf(favs[i], 256, "%s", to); else { memmove(favs[i], favs[i + 1], (size_t)(nfav - i - 1) * 256); nfav--; }
        qsort(favs, (size_t)nfav, 256, name_cmp);
        list_save(FAV_FILE, favs, nfav);
    }
    while (j < nrec && strcmp(recs[j], from)) j++;
    if (j == nrec) return;
    if (to) snprintf(recs[j], 256, "%s", to); else { memmove(recs[j], recs[j + 1], (size_t)(nrec - j - 1) * 256); nrec--; }
    list_save(REC_FILE, recs, nrec);
}
#define COLD __attribute__((noinline, section(".latez")))
// 1: the game is gone, 0: it stays, -2: the caller of the UI has work.
COLD static int delete_ask(const char *p)
{
    char nm[256];
    snprintf(nm, sizeof(nm), "%s", base(p));
    char *dot = strrchr(nm, '.'); if (dot) *dot = 0;
    fit(&ui_font_s, nm, 216);
    const char *ln[3] = { nm, "", "" };
    int r = 0; bool save = false;
    ui_hints = 0; top_status(true);
    if (strrchr(p, '/') == p || !strncasecmp(p, ODSI_DIR "/", sizeof(ODSI_DIR)) || !strncasecmp(p, "/_nds/", 6)) {   // OpenDSi itself, other loaders
        ln[1] = "This file is not in a game folder."; ln[2] = "OpenDSi does not delete it.";
        r = ask("Not deleted", ln, 3, "OK", NULL) == -2 ? -2 : 0;
    } else {
        ln[1] = "It is removed from the SD card.";
        r = ask("Delete this game?", ln, 2, "Keep", "Delete");
        if (r == 1 && up_has_save(p)) {                                             // both questions come before the first change
            ln[1] = "Your progress in this game."; 
            r = ask("Delete its save too?", ln, 2, "Keep save", "Delete");
            save = r == 1;
            if (r == 0) r = 1;
        }
        if (r == -1) r = 0;
    }
    if (r == 1) {
        pre_drop();                                                                 // the lists read in the background: old now
        int e = up_delete(p, save);
        if (e != 1) for (int i = 0; i < nent; i++) {
            char q[256]; ent_path(q, i);
            if (strcmp(q, p)) continue;
            memmove(ent + i, ent + i + 1, (size_t)(nent - i - 1) * sizeof(ent[0])); memmove(ent_isdir + i, ent_isdir + i + 1, (size_t)(nent - i - 1)); nent--;
            tabs_make(); break;
        }
        if (e) {
            ln[1] = e == 1 ? "The file is still on the card." : "The game is gone, its save is not."; ln[2] = "Is the SD card locked?";
            r = ask("The card said no", ln, 3, "OK", NULL) == -2 ? -2 : e == 2;
        }
    }
    ui_hints = 1;
    return r;
}
COLD static int game_delete(int cur)                                                // Y in the game list: the tab after it, -1: the caller of the UI has work
{
    char p[256]; bool star = bro_star;
    if (star) snprintf(p, sizeof(p), "%s", star_path(cur)); else ent_path(p, cur);
    int r = delete_ask(p);
    ui_where = 2; ti_look = -1; bro_panel = false; top_status(true);
    if (r == -2) return -1;
    return !nent || (star && star_n()) ? 0 : tab_of(cur < nent ? cur : nent - 1);      // the last game of a letter can be gone
}
static bool u_pressed(void)
{
    if (kd & (KEY_A | KEY_B)) return true;
    if (!(kd & KEY_TOUCH)) return false;
    touchPosition t; touchRead(&t);
    return t.px >= 64 && t.px < 192 && t.py >= 146;
}
static void u_wait(const char *ip)                                      // the address
{
    char s[40];
    u_panel();
    text_mid(bot_buf, &ui_font_s, 128, 41, 16, "Open this address in a browser:", C_TEXT);
    rfill(bot_buf, 26, 62, 204, 28, 10, C_PALE, 31);
    snprintf(s, sizeof(s), "http://%s", ip);
    text_mid(bot_buf, &ui_font_m, 128, 62, 28, s, C_CYAN);
    if (up.files) snprintf(s, sizeof(s), up.files == 1 ? "1 file added." : "%d files added.", up.files);
    text_mid(bot_buf, &ui_font_s, 128, 97, 16, up.files ? s : "Your computer or phone must be in", up.files ? C_CYAN : C_SOFT);
    if (!up.files) text_mid(bot_buf, &ui_font_s, 128, 113, 16, "the same network as this DSi.", C_SOFT);
}
static void u_run(void)                                                 // the file that arrives
{
    char s[104], a[16], b[16];
    u_panel();
    snprintf(s, sizeof(s), "%s", up.name); fit(&ui_font_s, s, 208);
    text_mid(bot_buf, &ui_font_s, 128, 45, 16, s, C_TEXT);
    rfill(bot_buf, 26, 72, 204, 10, 5, C_PALE, 31);
    u32 w = (u32)((u64)204 * up.done / (up.size ? up.size : 1));
    if (w > 9) rfill(bot_buf, 26, 72, (int)w, 10, 5, C_CYAN, 31);
    u_mb(a, sizeof(a), up.done); u_mb(b, sizeof(b), up.size);
    snprintf(s, sizeof(s), "%s of %s MB", a, b);
    draw_text(bot_buf, &ui_font_s, 27, cap_y(&ui_font_s, 88, 16), s, C_SOFT, 31);
    if (up.last) strcpy(s, "Finishing..."); else snprintf(s, sizeof(s), "%lu KB/s", (unsigned long)up.kbs);
    draw_text(bot_buf, &ui_font_s, 229 - text_w(&ui_font_s, s), cap_y(&ui_font_s, 88, 16), s, C_SOFT, 31);
    text_mid(bot_buf, &ui_font_s, 128, 112, 16, "Do not turn off the DSi.", C_SOFT);
}
static bool u_tick(void)                                                // called by the server while a file arrives
{
    crash_main_beat++;
    if (!up.busy) return true;                                          // the page itself or a list: too short for a screen
    keys_read();
    if (u_pressed()) u_stop = true;
    if (!u_look) { u_look = true; u_button("Stop"); u_run(); u_t = tm_ms(); vb_wait(); }
    else if (up.last || tm_ms() - u_t > 250) { u_t = tm_ms(); u_run(); vb_wait(); }
    return !u_stop;
}
int ui_upload(int test_s);
__attribute__((section(".text.up_screen"))) int ui_upload(int test_s)   // section: the area of ui_* has no room (odsi_arm9.ld)
{
    ui_video(); polled = false;
    if (!net_ui_state()) {                                               // Wi-Fi is off
        static const char *const l[] = { "To add games with your computer or", "phone, OpenDSi needs Wi-Fi." };
        top_home();
        int a = ask("Upload", l, 2, "Set up", "Cancel");
        if (a == -2 || (!a && wifi_run() == -2)) return UI_POLL;
        if (!net_ui_state()) return UI_BACK;
    }
    static const char *const con[] = { "Connecting...", "This can take a moment." };
    static const char *const bad[] = { "No connection to the network.", "Look at Settings, Wi-Fi." };
    int res = UI_BACK, files = 0; char ip[16] = "", now[16];
    ui_hints = 0; top_home();
    bool ok = net_serve(true), open = false, first = true;
    ui_where = 6; u_stop = u_look = false; up.files = 0; up.changed = false;
    for (u32 t0 = tm_ms(), ta = t0;;) {
        ui_idle(); vb_wait(); keys_read();
        if (polled) { res = UI_POLL; break; }
        if (test_s && tm_ms() - ta > (u32)test_s * 1000) break;
        top_tick();
        if (!net_online()) {                                             // joining, or the network went away
            if (open) { up_close(); open = false; first = true; t0 = tm_ms(); }
            if (first) { first = false; msg_page("Upload", con, 2); u_button("Cancel"); }
            if (u_pressed()) break;
            if (!ok || net_off_or_failed() || tm_ms() - t0 > 45000) {
                if (test_s) break;
                int a = ask("Upload", bad, 2, "Try again", "Cancel");
                if (a) { res = a == -2 ? UI_POLL : UI_BACK; break; }
                ok = net_serve(true); first = true; t0 = tm_ms();
            }
            continue;
        }
        net_ip(now);
        if (!open || strcmp(ip, now)) {
            int n = up.files; bool ch = up.changed;
            strcpy(ip, now);
            open = up_open(ip, 80, u_tick); up.files = n; up.changed = ch;
            if (!open) { first = true; ok = false; BOOTLOG("UPLOAD", "state=no_server"); static const char *const e[] = { "The upload mode did not start.", "Turn the DSi off and on." }; if (!test_s) ask("Upload", e, 2, "OK", NULL); break; }
            BOOTLOG("UPLOAD", "state=open ip=%s", ip);
            tt_n = 15; top_tick();                                       // "Connected" now: the first visitor can keep us busy for long
            msg_page("Upload", con, 0); u_wait(ip); u_button("Close"); u_look = false;
        }
        if (u_pressed()) break;
        for (int i = 0; i < 4; i++) { up_poll(); cothread_yield(); }
        if (u_look) { u_look = u_stop = false; u_wait(ip); u_button("Close"); }     // a file came, or was stopped
    }
    files = up.files;
    up_close(); net_serve(false);
    if (up.changed) { pre_drop(); sd_started = false; }                       // new lists, new free space
    net_radio_note("closed");
    BOOTLOG("UPLOAD", "state=closed files=%d pages=%d", files, up.seen);
    ui_hints = 1;
    return res;
}

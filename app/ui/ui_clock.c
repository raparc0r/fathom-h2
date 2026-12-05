/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* About > Clock: the date, time and time zone set by hand on a screen of their own, and the zone asked once. */
#include "ui/ui_internal.h"

/* ---- About > Clock, set by hand: Date and time, on a screen of its own ----
 * The date and time on one row, 2026 Nov 22 18:05, in the time zone below it
 * (its offset from UTC over the row). The wheel goes from field to field, the
 * zone last; Play on one changes it (arrows over and under it): the wheel then
 * changes its value, Play (or Back) keeps it. Back leaves, setting the clock
 * to what the row shows if a field was changed, and keeping the zone if it
 * was. A zone chosen before the time is changed shows the same moment in it;
 * after, the time typed is taken as that zone's. The H2's clock stays in UTC
 * (clock.tz only changes how it's shown); seconds start at :00. NTP or an
 * HTTPS answer sets it again when Wi-Fi can (device/main.c). */
enum { CK_ZONE = DT_FIELDS };          /* the places the wheel goes: the fields, then the zone */
struct clock_screen CK;

/* The time zone times are shown in (About > Clock: clock.tz; UTC unless chosen) */
int ui_zone(void) { return tz_find(settings_get("clock.tz", "UTC")); }

/* A month's short name (1-12), translated: for every date the interface or
 * the platform writes (the battery's days, About's clock, setting it) */
const char *ui_month(int mon)
{
    static const char *const MON[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return tr(MON[(mon + 11) % 12]);
}

/* A day's name (local: seconds since 1970 in the time zone), translated */
const char *ui_weekday(int64_t local)
{
    static const char *const DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    int64_t d = local >= 0 ? local / 86400 : -((-local + 86399) / 86400);
    return tr(DAYS[((d + 4) % 7 + 7) % 7]);       /* (1970-01-01 was a Thursday) */
}

/* Settings > Interface > Clock: the time of day on a 12-hour clock (clock.hours = 12) or
 * a 24-hour one (24, the default) */
int ui_clock_12h(void) { return settings_get_int("clock.hours", 24) == 12; }

void ui_time_text(int hour, int min, int h12, char *out, size_t cap)
{
    hour = (hour % 24 + 24) % 24;
    min = (min % 60 + 60) % 60;
    if (h12) snprintf(out, cap, "%d:%02d %s", hour % 12 ? hour % 12 : 12, min, tr(hour < 12 ? "AM" : "PM"));
    else snprintf(out, cap, "%d:%02d", hour, min);
}

void ui_clock_text(int64_t now, char *out, size_t cap)
{
    int z = ui_zone();
    dt_t t;
    dt_split(tz_to_local(z, now), &t);
    char d[8], date[48], hm[24];
    snprintf(d, sizeof d, "%d", t.day);
    snprintf(date, sizeof date, "%s %s", d, ui_month(t.mon));     /* (as the battery's days) */
    if (ui_clock_12h()) ui_time_text(t.hour, t.min, 1, hm, sizeof hm);
    else snprintf(hm, sizeof hm, "%02d:%02d", t.hour % 100, t.min % 100);
    snprintf(out, cap, "%s %d, %s%s", date, t.year, hm, z ? "" : " UTC");
}

void clock_close(void)
{
    overlay_close(&S.clk_ov);
    CK.ampm = NULL;                                   /* (gone with it) */
}

/* The clock now, as it reads in the zone shown (or 2026-01-01 while it isn't set) */
static void clock_now(void)
{
    int64_t now = (int64_t)time(NULL);
    dt_from_time(netclock_unset_at(now) ? 0 : tz_to_local(CK.zone, now), &S.clk);
}

/* The fields' values */
static void clock_update_values(void)
{
    const dt_t *d = &S.clk;
    char v[16];
    snprintf(v, sizeof v, "%d", d->year);
    lv_label_set_text(CK.val[DT_YEAR], v);
    lv_label_set_text(CK.val[DT_MONTH], ui_month(d->mon));
    snprintf(v, sizeof v, "%d", d->day);
    lv_label_set_text(CK.val[DT_DAY], v);
    if (CK.ampm) snprintf(v, sizeof v, "%d", d->hour % 12 ? d->hour % 12 : 12);   /* (a 12-hour clock: 1 to 12, then AM or PM) */
    else snprintf(v, sizeof v, "%02d", d->hour);
    lv_label_set_text(CK.val[DT_HOUR], v);
    snprintf(v, sizeof v, "%02d", d->min);
    lv_label_set_text(CK.val[DT_MIN], v);
    if (CK.ampm) lv_label_set_text(CK.ampm, tr(d->hour < 12 ? "AM" : "PM"));
}

/* ...the zone, which one is chosen, and whether it's being changed */
static void clock_update(void)
{
    if (!S.clk_ov) return;
    const theme_t *t = T();
    clock_update_values();
    lv_label_set_text(CK.zlbl, TZ_ZONES[CK.zone].name);
    char o[16];
    tz_offset_text(CK.zone, tz_to_utc(CK.zone, dt_to_time(&S.clk)), o, sizeof o);
    lv_label_set_text(CK.offs, o);
    for (int i = 0; i <= CK_ZONE; i++) {
        lv_obj_t *b = i < CK_ZONE ? CK.field[i] : CK.zfield, *l = i < CK_ZONE ? CK.val[i] : CK.zlbl;
        int on = CK.cur == i;
        fill(b, on ? t->select_bg : t->surface);
        lv_obj_set_style_text_color(l, C(on ? t->select_fg : t->text), 0);
    }
    lv_obj_update_layout(S.clk_ov);
    show(CK.up, CK.editing);
    show(CK.down, CK.editing);
    if (CK.editing) {
        lv_obj_t *b = CK.cur < CK_ZONE ? CK.field[CK.cur] : CK.zfield;
        lv_obj_align_to(CK.up, b, LV_ALIGN_OUT_TOP_MID, 0, -2);
        lv_obj_align_to(CK.down, b, LV_ALIGN_OUT_BOTTOM_MID, 0, 2);
    }
    lv_label_set_text(CK.hint, tr(CK.asking ? "Turn to your time zone, <Play> to keep it. <Back>: not now"
                                  : CK.editing ? "Turn to change, <Play> to keep it" : "Turn to choose, <Play> to change. <Back> when done"));
}

void clock_open(void)
{
    clock_close();
    CK.cur = DT_YEAR;
    CK.editing = CK.typed = 0;
    CK.zone = CK.zone0 = ui_zone();
    clock_now();
    const theme_t *t = T();
    int radius = t->corner == THEME_CORNER_ROUND ? (t->radius < 8 ? t->radius : 8) : 0;
    S.clk_ov = overlay_new();
    ui_cover_changed();                    /* (what is under it stops) */
    lv_obj_t *title = CK.title = lv_label_create(S.clk_ov);
    style_label(title, S.f->title, t->text);
    lv_label_set_text(title, tr("Date and time"));
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);
    CK.asking = 0;
    CK.offs = lv_label_create(S.clk_ov);                 /* the zone's offset: UTC+1 */
    style_label(CK.offs, S.f->meta, t->text_muted);
    lv_obj_set_width(CK.offs, UI_W);
    lv_obj_set_style_text_align(CK.offs, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(CK.offs, LV_ALIGN_TOP_MID, 0, 42);
    /* the row: year month day  hours:minutes */
    lv_obj_t *row = box(S.clk_ov, 0, 84, UI_W, 44);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 5, 0);
    for (int i = 0; i < DT_FIELDS; i++) {
        if (i == DT_HOUR) box(row, 0, 0, 6, 1);       /* (a wider gap between the date and the time) */
        if (i == DT_MIN) {                             /* hours:minutes */
            lv_obj_t *colon = lv_label_create(row);
            style_label(colon, S.f->title, t->text);
            lv_label_set_text(colon, ":");
        }
        CK.field[i] = box(row, 0, 0, LV_SIZE_CONTENT, 40);
        lv_obj_set_style_pad_hor(CK.field[i], 7, 0);
        lv_obj_set_style_radius(CK.field[i], radius, 0);
        CK.val[i] = lv_label_create(CK.field[i]);
        style_label(CK.val[i], S.f->title, t->text);
        lv_obj_center(CK.val[i]);
    }
    CK.ampm = NULL;                                   /* a 12-hour clock: AM or PM after the minutes (they change with the hours) */
    if (ui_clock_12h()) {
        CK.ampm = lv_label_create(row);
        style_label(CK.ampm, S.f->body, t->text);
    }
    /* a wide font (Pixel's): closer together, then smaller, to fit the screen */
    for (int pass = 0; pass < 2; pass++) {
        clock_update_values();
        lv_obj_update_layout(row);
        int32_t w = 0;
        for (uint32_t c = 0; c < lv_obj_get_child_count(row); c++) w += lv_obj_get_width(lv_obj_get_child(row, (int32_t)c));
        w += (int32_t)(lv_obj_get_child_count(row) - 1) * lv_obj_get_style_pad_column(row, 0);
        if (w <= UI_W - 12) break;
        lv_obj_set_style_pad_column(row, 2, 0);
        for (int i = 0; i < DT_FIELDS; i++) {
            lv_obj_set_style_pad_hor(CK.field[i], 4, 0);
            if (pass) style_label(CK.val[i], S.f->body, t->text);
        }
        if (pass && CK.ampm) style_label(CK.ampm, S.f->meta, t->text);
    }
    /* the time zone */
    CK.zfield = box(S.clk_ov, 0, 0, LV_SIZE_CONTENT, 38);
    lv_obj_set_style_min_width(CK.zfield, 180, 0);
    lv_obj_set_style_pad_hor(CK.zfield, 14, 0);
    lv_obj_set_style_radius(CK.zfield, radius, 0);
    lv_obj_align(CK.zfield, LV_ALIGN_TOP_MID, 0, 148);
    CK.zlbl = lv_label_create(CK.zfield);
    style_label(CK.zlbl, S.f->body, t->text);
    lv_obj_center(CK.zlbl);
    CK.up = lv_label_create(S.clk_ov);
    CK.down = lv_label_create(S.clk_ov);
    style_label(CK.up, &lv_font_montserrat_14, t->select_bg);
    style_label(CK.down, &lv_font_montserrat_14, t->select_bg);
    lv_label_set_text(CK.up, LV_SYMBOL_UP);
    lv_label_set_text(CK.down, LV_SYMBOL_DOWN);
    CK.hint = lv_label_create(S.clk_ov);
    style_label(CK.hint, S.f->meta, t->text_muted);
    lv_obj_set_width(CK.hint, UI_W - 24);
    lv_obj_set_style_text_align(CK.hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(CK.hint, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_move_background(S.clk_ov);                 /* toasts and the volume bar stay over it */
    clock_update();
}

/* Back: the clock set to what's shown if a field was changed, the zone kept if it was */
static void clock_leave(void)
{
    int zoned = CK.zone != CK.zone0;
    if (CK.typed) {
        if (!S.hooks.clock_set || S.hooks.clock_set(tz_to_utc(CK.zone, dt_to_time(&S.clk)))) {
            ui_toast("Couldn't set the clock", 2500);
            return;                                    /* (still here: Back again to leave it) */
        }
    }
    if (zoned) {
        settings_set("clock.tz", TZ_ZONES[CK.zone].name);
        settings_save();
    }
    clock_close();
    S.about_at = 0;                                    /* (About shows the new time) */
    if (CK.typed) ui_toast("Clock set", 1500);
    else if (zoned) ui_toast("Time zone set", 1500);
    render(R_CONTENT);
    CK.typed = 0;
    CK.zone0 = CK.zone;
}

/* A key while it's up: 1 if it was the clock's. */
int clock_key(ui_key_t k)
{
    switch (k) {
    case KEYS_PLAYERS:
        return 0;                                      /* the music's and the screen's, as anywhere */
    case UI_KEY_UP:
    case UI_KEY_DOWN: {
        int d = k == UI_KEY_DOWN ? 1 : -1;
        if (!CK.editing) {
            CK.cur = CK.cur + d < 0 ? 0 : CK.cur + d > CK_ZONE ? CK_ZONE : CK.cur + d;
        } else if (CK.cur < CK_ZONE) {
            dt_adjust(&S.clk, CK.cur, d);
            CK.typed = 1;
        } else {
            int n = tz_count();
            CK.zone = (CK.zone + d + n) % n;
            if (!CK.typed) clock_now();                /* (the same moment, in that zone) */
        }
        break;
    }
    case UI_KEY_OK:
        if (CK.asking) { clock_leave(); return 1; }   /* (asked: the zone kept, and done) */
        CK.editing = !CK.editing;
        break;
    case UI_KEY_BACK:
    case UI_KEY_BACK_LONG:
        if (CK.editing && !CK.asking) {
            CK.editing = 0;                            /* (kept, as Play) */
            break;
        }
        /* the time zone asked: <Back> is "not now", whatever zone the wheel
         * is on (that one was kept, as with <Play>) */
        if (CK.asking) CK.zone = CK.zone0;
        clock_leave();
        return 1;
    default: break;
    }
    clock_update();
    return 1;
}

/* The time zone, asked once: pending until nothing else is over the screen */
static int g_tz_ask;

void ui_ask_time_zone(void)
{
    if (settings_get("clock.tz", "")[0] || settings_get_int("clock.tz_asked", 0)) return;
    g_tz_ask = 1;
}

void tz_ask_now(void)
{
    if (!g_tz_ask || S.wn_ov || S.scan_ov || S.upd_ov || S.uni_ov || S.lyr_ov || S.clk_ov || S.asleep) return;
    ui_scan_t p;                                   /* (a fresh install's first scan: after it) */
    if (S.hooks.scan_progress && S.hooks.scan_progress(&p)) return;
    g_tz_ask = 0;
    settings_set_int("clock.tz_asked", 1);        /* (asked: never again, whatever the answer) */
    settings_save();
    clock_open();
    CK.asking = 1;
    CK.cur = CK_ZONE;                              /* on the zone, the wheel changing it */
    CK.editing = 1;
    lv_label_set_text(CK.title, tr("Your time zone"));
    clock_update();
}

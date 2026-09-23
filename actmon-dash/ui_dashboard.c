#include <stdint.h>
#include <stdio.h>

#include "pico/time.h"
#include "lvgl.h"

#include "AMOLED_1in75.h"
#include "serial_link.h"
#include "ui_dashboard.h"

// Seven pie-wedge "buttons" tiling the entire round display -- a
// rectangle placed off-center always wastes area against a curved
// boundary on at least one side, but a wedge's own edges (two straight
// radial sides plus an arc) can hug the boundary everywhere at once.
// Each wedge is two concentric lv_arc bands sharing the same angular
// range: a thin accent-colored rim at the true outer edge, and a dark
// body filling everything inward of that all the way to the center --
// matching the "dark panel, colored accent" look used elsewhere in this
// UI rather than a solid neon fill (an earlier version filled each
// wedge solid with its accent and used the same accent for its text,
// which made the text unreadable against its own background -- see
// add_wedge_label()'s comment). One full-screen invisible touch catcher
// buckets a tap into a wedge by angle; see wedge_index_for_point().
//
// Two earlier versions of this got the arc geometry wrong before
// landing here: the first sized the arc's bounding object to the
// *midpoint* radius of the intended band on the wrong assumption that
// lv_draw_arc centers its stroke on the object's own radius -- it
// doesn't. lv_draw_arc.c draws the OUTER edge at exactly the object's
// own radius and extends the band width inward from there (a part's
// width is clamped to that same radius, not to any midpoint), so that
// version's wedges only ever reached about halfway to the bezel. A
// second, corrected-geometry version reached the true edge but used a
// hybrid layout (wedges only in the four non-DISK positions, sized to
// dodge a middle-row rectangle) that fought itself on spacing. This
// version drops the rectangles entirely.
#define WEDGE_COUNT 7

// LVGL's own angle convention: 0 deg = 3 o'clock (east), increasing
// clockwise (lv_arc.c itself uses lv_atan2(dy,dx) to turn a drag point
// into this same space -- wedge_index_for_point() below makes the
// identical call so a touch point and a wedge's lv_arc_set_angles()
// range are directly comparable). 360/7 isn't a whole number, so each
// wedge's center angle is a precomputed table (WEDGE_CENTER_DEG, near
// WEDGE_DEFS below: round(idx * 360/7), then shifted so wedge 0 sits
// straight up) rather than a fixed per-wedge pitch -- the seven
// resulting gaps between wedges come out to 51 or 52 deg apiece
// (4x51 + 3x52 = 360), and the difference isn't visible.
// Filled arc per wedge, against that 51-52 deg pitch, so the leftover is
// the gap between neighbours: 50 leaves only 1-2 deg of background
// showing and the wedges read as one continuous pie separated by their
// own accent-coloured side lines, rather than as seven islands.
//
// Keep this EVEN. create_wedge() spans +-(WEDGE_VISIBLE_DEG / 2), and
// that integer division silently truncates an odd value -- 45 drew 44
// deg, which is where the original 7-8 deg gaps came from.
#define WEDGE_VISIBLE_DEG 50

// Outer edge sits well inside the round display's true ~225px safe
// radius (established by the sibling cyberdeck project's button grid on
// this same panel) so there's real, visible margin before the status
// ring outside it -- not sized right up against it, which is what made
// an earlier version of this UI crowd the ring with almost no breathing
// room. The rim is a thin accent-colored rind at that outer edge; the
// body is the dark fill inward of it, reaching all the way to center
// (a full pie slice, not an annulus with a hole) so no area goes to
// waste.
#define WEDGE_OUTER_R  205
#define WEDGE_RIM_W    6
#define WEDGE_BODY_R   (WEDGE_OUTER_R - WEDGE_RIM_W)

_Static_assert(WEDGE_RIM_W <= WEDGE_OUTER_R,
               "wedge rim width would be clamped by LVGL to the outer radius (see lv_draw_arc.c)");
// The body arc's width is passed as WEDGE_BODY_R itself (see
// create_wedge()) so it reaches all the way to center -- width equals
// its own object's radius exactly, which LVGL's width<=radius clamp
// (lv_draw_arc.c) allows without truncating it.

#define WEDGE_PULSE_DELTA 5
#define WEDGE_PULSE_MS    90

// The title runs tangent to the ring near the outer edge, where the
// circle's circumference is longest -- far more room than a horizontal
// chord through a point closer to center would give it (see
// create_wedge_title()). The value sits well inside that, in the
// remaining body area below the title, so it reads as centered in the
// space actually left over rather than in the wedge's full geometric
// centroid (which, before the title claimed the outer band, would have
// sat much closer to the title than feels centered now).
#define WEDGE_TITLE_R  175
#define WEDGE_VALUE_R      121 // all wedges except CPU, which already read right at the smaller radius below
#define WEDGE_VALUE_R_CPU   95

// Two-row wedges (R/W rates, or app name + energy score) share ONE
// anchor point (same as a single-value wedge) and stack their two rows
// with a plain vertical pixel offset from it. An earlier version
// offset each row radially along the wedge's own bisector instead --
// geometrically more "correct" (a flat Y offset only lines up with
// "further from center" for the two wedges sitting exactly at
// top/bottom), but for every angled wedge it moved each row sideways as
// well as vertically, since an angled bisector isn't a vertical line --
// visibly misaligning the two rows left/right instead of stacking them
// in a clean column. A plain Y offset keeps both rows sharing the same
// horizontal center, which reads as aligned, at the minor cost of the
// row spacing not being exactly "radial" for angled wedges -- not
// visually meaningful the way the misalignment was.
#define WEDGE_ROW0_Y_OFF -14
#define WEDGE_ROW1_Y_OFF  14

// Narrower than the six-wedge version's 110: seven wedges means each
// spans a smaller angle, so the chord available at a given radius
// shrinks too (at WEDGE_VALUE_R, roughly 2*121*sin(22.5) =~ 93px for
// this build's 45-deg visible span, vs the six-wedge version's ~104px
// at 54 deg) -- LV_LABEL_LONG_SCROLL_CIRCULAR still marquees anything
// that doesn't fit, so this is a fit/aesthetics choice, not a hard limit.
#define WEDGE_LABEL_W 84

#define BG_BLACK   lv_color_hex(0x0A0612)
#define PANEL_DARK lv_color_hex(0x160B26)

#define ACCENT_CPU         0x00F0FF // cyan
#define ACCENT_RAM         0xFF2CD6 // magenta
#define ACCENT_MEMPRESSURE 0x00FFA3 // spring green
#define ACCENT_DISK        0xFFE94D // yellow
#define ACCENT_DISKIO      0xFF7A1A // orange
#define ACCENT_NET         0x2979FF // electric blue
#define ACCENT_ENERGY      0xFF1E3C // red/pink

// Status ring hugging the panel's true edge, just outside the wedges'
// WEDGE_OUTER_R -- continuously cycling through the display's full color
// gamut while stats are arriving (see ring_rainbow_timer_cb()), solid
// red once the link has gone stale. Deliberately no shadow: at this
// radius LVGL's shadow blur mask allocation blows well past this
// build's 32KB LVGL heap and hangs the board on the first frame (hit
// once during the sibling cyberdeck project's development -- see its
// create_ring() comment).
#define RING_DIAMETER 460
#define RING_BORDER_W 5
#define RING_RED      lv_color_hex(0xFF1E3C)
#define RING_PULSE_DELTA_PX 14
#define RING_PULSE_MS       90

// Hue steps at 100% saturation/value, the standard way to sweep the
// full displayable color wheel smoothly -- not a literal scan of all
// 65536 RGB565 values (which wouldn't read as a clean color cycle: most
// of that space is desaturated/dim variants of the same hues).
#define RING_RAINBOW_STEP_MS  30
#define RING_RAINBOW_HUE_STEP 3

// A tap briefly overrides the rainbow (or stale-red) with solid green,
// as a "you pressed something" acknowledgement independent of the
// per-wedge tap flash below -- see flash_ring_green().
#define RING_TAP_FLASH_MS 150
#define RING_GREEN        lv_color_hex(0x39FF14)

// Every new stats line also briefly overrides the ring to solid white --
// a quick "new data just arrived" heartbeat blip, independent of the tap
// acknowledgement above. Shorter than the tap flash so the two read as
// visually distinct events (a quick blip vs. a deliberate acknowledgement).
#define RING_REPOLL_FLASH_MS    80
#define RING_REPOLL_FLASH_COLOR lv_color_hex(0xFFFFFF)

// A tap also briefly turns the pressed wedge's whole outline white and
// back, distinct from both the existing size-pulse (pulse_wedge()) and
// the alert flash (start_wedge_flash()) -- see flash_wedge_tap().
#define WEDGE_TAP_FLASH_MS    150
#define WEDGE_TAP_FLASH_COLOR lv_color_hex(0xFFFFFF)

// No stats line in this long counts as a dropped link, not a frozen
// live value -- comfortably above the Mac companion's ~5s send period
// (see activity_bridge.py's DEFAULT_INTERVAL_S) so one dropped or
// slightly-late line doesn't false-trigger it.
#define DASH_STALE_MS 12000

// Alert coloring: a wedge's whole outline (rim arc + both radial side
// lines) turns this red once its metric crosses the threshold the Mac
// companion checks (see activity_bridge.py's THRESH_* / ALERT_BIT_*),
// and stays red until the next update reports it back under threshold.
// ENERGY's own accent is already a red/pink, so a color change there
// would be invisible -- it flashes instead (see energy_flash_exec_cb()).
#define WEDGE_ALERT_RED lv_color_hex(0xFF0000)

typedef struct {
    lv_obj_t *rim; // the arc that pulses on tap -- see pulse_wedge()
    lv_obj_t *side_line[2]; // the two straight radial edges -- see create_wedge_side_line()
    lv_obj_t *row[2]; // row[1] unused (NULL) for single-value wedges
    lv_color_t accent; // this wedge's normal (non-alert) outline color
    bool is_alert; // current latched alert state, so re-applying every update is a no-op
} dash_wedge_t;

typedef struct {
    const char *header;
    uint32_t accent_hex;
    sl_button_t btn_code;
    int row_count;
    const lv_font_t *font;  // row[0] (the only row, if row_count == 1)
    const lv_font_t *font2; // row[1], unused if row_count == 1 -- lets ENERGY's number (row[0]) run bigger than its app name (row[1])

    // idx * 360/7, rounded, then rotated so W_CPU sits at 270 (straight
    // up) -- see the WEDGE_VISIBLE_DEG comment above for why this is a
    // per-wedge table instead of idx*pitch.
    int16_t center_deg;

    // Manual per-wedge downward correction, tuned by eye on hardware:
    // CPU and DISK I/O (the two wedges sitting exactly at top/bottom)
    // read right at the shared anchor position, but the angled wedges
    // don't all sit the same amount too high relative to their own
    // wedge -- this isn't derived from any wedge geometry. A newly
    // added wedge should start at 0, like CPU/DISK I/O/NETWORK did.
    int16_t extra_y;
} wedge_def_t;

// Clockwise from 12 o'clock. Order chosen so related metrics land next
// to each other: CPU/RAM/memory pressure together at top, the two disk
// metrics together at lower-right, network/energy together at
// lower-left.
enum { W_CPU = 0, W_RAM, W_MEMPRESSURE, W_DISK, W_DISKIO, W_NET, W_ENERGY };

// One row per wedge, every property it needs to be built and
// positioned -- deliberately not split across several WEDGE_COUNT-sized
// arrays keyed by the same enum (an earlier version of this file did
// that with center_deg and extra_y as separate tables), since keeping
// N parallel arrays in sync by hand is exactly the kind of thing that
// silently drifts the moment an eighth wedge gets added and one table
// is missed.
static const wedge_def_t WEDGE_DEFS[WEDGE_COUNT] = {
    [W_CPU]         = { "CPU",      ACCENT_CPU,         SL_BTN_CPU,         1, &lv_font_montserrat_28, &lv_font_montserrat_28, 270,  0 },
    [W_RAM]         = { "RAM",      ACCENT_RAM,         SL_BTN_RAM,         1, &lv_font_montserrat_28, &lv_font_montserrat_28, 321, 14 },
    [W_MEMPRESSURE] = { "PRESSURE", ACCENT_MEMPRESSURE, SL_BTN_MEMPRESSURE, 1, &lv_font_montserrat_28, &lv_font_montserrat_28,  13, 12 },
    [W_DISK]        = { "DISK",     ACCENT_DISK,        SL_BTN_DISK,        1, &lv_font_montserrat_28, &lv_font_montserrat_28,  64, 14 },
    [W_DISKIO]      = { "DISK I/O", ACCENT_DISKIO,      SL_BTN_DISKIO,      2, &lv_font_montserrat_16, &lv_font_montserrat_16, 116, 16 },
    [W_NET]         = { "NETWORK",  ACCENT_NET,         SL_BTN_NET,         2, &lv_font_montserrat_16, &lv_font_montserrat_16, 167,  0 },
    // Number (row[0]) bumped twice now (14 -> 16 -> 24) -- app name
    // (row[1]) stays at 14 so it keeps as much scroll-marquee room as
    // possible for long app names.
    [W_ENERGY]      = { "ENERGY",   ACCENT_ENERGY,      SL_BTN_ENERGY,      2, &lv_font_montserrat_24, &lv_font_montserrat_14, 219,  6 },
};

static dash_wedge_t s_wedges[WEDGE_COUNT];
static lv_obj_t *s_ring;
static bool s_ring_is_stale = true; // red until the first stats line ever arrives
static bool s_have_update = false;
static uint32_t s_last_update_ms = 0;

static void ring_pulse_exec_cb(void *var, int32_t v)
{
    lv_obj_t *ring = (lv_obj_t *)var;
    lv_obj_set_size(ring, v, v);
    lv_obj_center(ring);
}

static void pulse_ring(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_ring);
    lv_anim_set_exec_cb(&a, ring_pulse_exec_cb);
    lv_anim_set_values(&a, RING_DIAMETER, RING_DIAMETER + RING_PULSE_DELTA_PX);
    lv_anim_set_time(&a, RING_PULSE_MS);
    lv_anim_set_playback_time(&a, RING_PULSE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

// Only forces a color when going stale -- when NOT stale (and no tap
// flash is active), the rainbow timer (below) is already repainting the
// ring every RING_RAINBOW_STEP_MS on its own, so there's nothing to set
// here; it'll pick back up with the next tick, imperceptibly fast. Also
// called when a tap's green flash ends, to re-assert stale-red if the
// link is (still) down -- the rainbow timer's own stale check only ever
// skips a repaint, it never repaints red itself.
static void update_ring_color(void)
{
    if (s_ring_is_stale) {
        lv_obj_set_style_border_color(s_ring, RING_RED, 0);
    }
}

static uint16_t s_ring_hue = 0;
static bool s_ring_tap_flash = false;    // true while flash_ring_green()'s green override is showing
static bool s_ring_repoll_flash = false; // true while flash_ring_repoll()'s white override is showing

static void ring_rainbow_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_ring_is_stale || s_ring_tap_flash || s_ring_repoll_flash) {
        return; // stale-red or a flash override takes priority; don't fight it every tick
    }
    s_ring_hue = (uint16_t)((s_ring_hue + RING_RAINBOW_HUE_STEP) % 360);
    lv_obj_set_style_border_color(s_ring, lv_color_hsv_to_rgb(s_ring_hue, 100, 100), 0);
}

static void ring_tap_flash_end_cb(lv_timer_t *timer)
{
    (void)timer;
    s_ring_tap_flash = false;
    update_ring_color(); // re-assert stale-red if still stale; otherwise the rainbow timer repaints on its next tick
}

// Momentarily overrides the ring to solid green as a "tap registered"
// acknowledgement, independent of whatever it was showing (rainbow
// cycling, or stale-red) -- restored by ring_tap_flash_end_cb() above.
static void flash_ring_green(void)
{
    s_ring_tap_flash = true;
    lv_obj_set_style_border_color(s_ring, RING_GREEN, 0);
    lv_timer_t *t = lv_timer_create(ring_tap_flash_end_cb, RING_TAP_FLASH_MS, NULL);
    lv_timer_set_repeat_count(t, 1);
}

static void ring_repoll_flash_end_cb(lv_timer_t *timer)
{
    (void)timer;
    s_ring_repoll_flash = false;
    update_ring_color(); // re-assert stale-red if still stale; otherwise the rainbow timer repaints on its next tick
}

// Momentarily overrides the ring to solid white every time a fresh stats
// line is parsed (see ui_dashboard_update()) -- a quick "new data" blip,
// independent of the rainbow cycle, stale-red, and the tap acknowledgement
// above -- restored by ring_repoll_flash_end_cb() above.
static void flash_ring_repoll(void)
{
    s_ring_repoll_flash = true;
    lv_obj_set_style_border_color(s_ring, RING_REPOLL_FLASH_COLOR, 0);
    lv_timer_t *t = lv_timer_create(ring_repoll_flash_end_cb, RING_REPOLL_FLASH_MS, NULL);
    lv_timer_set_repeat_count(t, 1);
}

static void create_ring(lv_obj_t *parent)
{
    s_ring = lv_obj_create(parent);
    lv_obj_remove_style_all(s_ring);
    lv_obj_set_size(s_ring, RING_DIAMETER, RING_DIAMETER);
    lv_obj_center(s_ring);
    lv_obj_clear_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(s_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ring, RING_BORDER_W, 0);
    lv_obj_set_style_border_opa(s_ring, LV_OPA_COVER, 0);
    update_ring_color();
    lv_timer_create(ring_rainbow_timer_cb, RING_RAINBOW_STEP_MS, NULL);
}

static void wedge_pulse_exec_cb(void *var, int32_t v)
{
    lv_obj_set_style_arc_width((lv_obj_t *)var, v, LV_PART_INDICATOR);
}

static void pulse_wedge(lv_obj_t *rim)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, rim);
    lv_anim_set_exec_cb(&a, wedge_pulse_exec_cb);
    lv_anim_set_values(&a, WEDGE_RIM_W, WEDGE_RIM_W + WEDGE_PULSE_DELTA);
    lv_anim_set_time(&a, WEDGE_PULSE_MS);
    lv_anim_set_playback_time(&a, WEDGE_PULSE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

// Recolors a wedge's whole outline -- the rim arc plus both radial side
// lines -- to `color`. Used both to turn a wedge's alert on (WEDGE_ALERT_RED)
// and to restore it (the wedge's own stored accent).
static void set_wedge_outline_color(int idx, lv_color_t color)
{
    lv_obj_set_style_arc_color(s_wedges[idx].rim, color, LV_PART_INDICATOR);
    lv_obj_set_style_line_color(s_wedges[idx].side_line[0], color, 0);
    lv_obj_set_style_line_color(s_wedges[idx].side_line[1], color, 0);
}

// The color a wedge's outline should be at rest right now -- WEDGE_ALERT_RED
// while alerting (except ENERGY, whose alert is opacity-only; see
// apply_alerts()), otherwise its own accent.
static lv_color_t wedge_resting_color(int idx)
{
    if (s_wedges[idx].is_alert && idx != W_ENERGY) {
        return WEDGE_ALERT_RED;
    }
    return s_wedges[idx].accent;
}

static void wedge_tap_flash_end_cb(lv_timer_t *timer)
{
    int idx = (int)(intptr_t)timer->user_data;
    set_wedge_outline_color(idx, wedge_resting_color(idx));
}

// Momentarily turns the tapped wedge's whole outline white, then back
// to whatever color it should be at rest (which depends on alert state
// at the time it reverts, not when the tap happened, in case the alert
// state changes mid-flash). Independent of the alert flash's opacity
// ping-pong (start_wedge_flash()) -- a wedge already alerting keeps
// flashing its opacity under this color change without conflict, since
// they animate different style properties.
static void flash_wedge_tap(int idx)
{
    set_wedge_outline_color(idx, WEDGE_TAP_FLASH_COLOR);
    lv_timer_t *t = lv_timer_create(wedge_tap_flash_end_cb, WEDGE_TAP_FLASH_MS, (void *)(intptr_t)idx);
    lv_timer_set_repeat_count(t, 1);
}

// Every wedge in alert state flashes (opacity ping-pong), not just
// switches to a static color -- for the six non-ENERGY wedges this also
// means switching the outline to WEDGE_ALERT_RED first; ENERGY's own
// accent is already a red/pink (see WEDGE_DEFS), so a color change
// there would be invisible or barely visible, and it just flashes at
// that same color instead. The wedge index is packed into the anim's
// `var` (an int, not a real pointer) -- confirmed safe against this
// LVGL version's lv_anim.c, which only ever compares `var` for identity
// or passes it opaquely to exec_cb, never dereferences it.
#define WEDGE_FLASH_MS      400
#define WEDGE_FLASH_DIM_OPA 60

static void wedge_flash_exec_cb(void *var, int32_t v)
{
    int idx = (int)(intptr_t)var;
    lv_opa_t opa = (lv_opa_t)v;
    lv_obj_set_style_arc_opa(s_wedges[idx].rim, opa, LV_PART_INDICATOR);
    lv_obj_set_style_line_opa(s_wedges[idx].side_line[0], opa, 0);
    lv_obj_set_style_line_opa(s_wedges[idx].side_line[1], opa, 0);
}

static void start_wedge_flash(int idx)
{
    // Caller (apply_alerts()) already set is_alert = true before this
    // runs, so wedge_resting_color() correctly returns WEDGE_ALERT_RED
    // here for every wedge except ENERGY, whose own accent it leaves
    // untouched (ENERGY's alert is opacity-only).
    set_wedge_outline_color(idx, wedge_resting_color(idx));

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, (void *)(intptr_t)idx);
    lv_anim_set_exec_cb(&a, wedge_flash_exec_cb);
    lv_anim_set_values(&a, LV_OPA_COVER, WEDGE_FLASH_DIM_OPA);
    lv_anim_set_time(&a, WEDGE_FLASH_MS);
    lv_anim_set_playback_time(&a, WEDGE_FLASH_MS);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static void stop_wedge_flash(int idx)
{
    lv_anim_del((void *)(intptr_t)idx, wedge_flash_exec_cb);
    lv_obj_set_style_arc_opa(s_wedges[idx].rim, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_line_opa(s_wedges[idx].side_line[0], LV_OPA_COVER, 0);
    lv_obj_set_style_line_opa(s_wedges[idx].side_line[1], LV_OPA_COVER, 0);
    // Caller (apply_alerts()) already set is_alert = false before this
    // runs, so wedge_resting_color() correctly returns this wedge's own
    // accent here -- for ENERGY that's a harmless no-op, since its color
    // was never touched by the alert in the first place.
    set_wedge_outline_color(idx, wedge_resting_color(idx));
}

// Applies the Mac companion's per-wedge threshold bitmask (see
// activity_bridge.py's ALERT_BIT_*/THRESH_*) -- bit i corresponds to
// this file's W_* enum value i, not serial_link.h's differently-ordered
// sl_button_t (see sys_stats_t.alert_bits's comment). Only touches a
// wedge whose alert state actually changed, so this is safe to call
// every stats update without restarting a wedge's flash animation (or
// redundantly repainting the others) every second.
static void apply_alerts(uint8_t alert_bits)
{
    for (int i = 0; i < WEDGE_COUNT; i++) {
        bool is_alert = (alert_bits & (1u << i)) != 0;
        if (is_alert == s_wedges[i].is_alert) {
            continue;
        }
        s_wedges[i].is_alert = is_alert;

        if (is_alert) {
            start_wedge_flash(i);
        } else {
            stop_wedge_flash(i);
        }
    }
}

// Gives a label a FIXED pixel size (required for LV_LABEL_LONG_SCROLL_CIRCULAR
// to mean anything -- LVGL only scrolls text that overflows an explicit,
// non-content-fit size) and turns on that scroll mode, so a too-long app
// name or byte-rate string marquees across its wedge instead of
// overflowing into a neighbor. Pinning every value label to one
// unchanging rect also stops the "ghosting" a content-sized label
// produces on update: a label that resizes to fit new text invalidates a
// different-shaped area each time, which can leave stale pixels where
// the old, differently-sized text used to be.
//
// Height is a generous 2x the font's line height, not line height plus
// a small constant: lv_label's SCROLL_CIRCULAR mode checks horizontal
// overflow first and only checks vertical overflow if horizontal didn't
// already trigger (lv_label.c's lv_label_refr_text -- the `hor_anim ==
// false` guard before the size.y comparison). A too-tight height budget
// made every single-line label whose text happened to fit horizontally
// register as vertically overflowing too (by even one theme-padding
// pixel), looping a pointless vertical scroll that visibly dragged the
// text above/below the label's own box -- this is what "titles
// displaying outside the border" was. Only a label whose text is
// genuinely wider than `w` should ever animate at all.
static void style_scroll_label(lv_obj_t *label, int16_t w, const lv_font_t *font)
{
    lv_obj_set_style_pad_all(label, 0, 0);
    lv_obj_set_width(label, w);
    lv_obj_set_height(label, lv_font_get_line_height(font) * 2);
    lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
}

static lv_obj_t *add_wedge_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t accent,
                                  int16_t anchor_x, int16_t anchor_y)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, "--");
    // Body is dark (PANEL_DARK), so bright accent text reads clearly --
    // the opposite choice (accent-colored fill with accent-colored text)
    // is what made an earlier, solid-filled version of these wedges
    // unreadable.
    lv_obj_set_style_text_color(label, accent, 0);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    style_scroll_label(label, WEDGE_LABEL_W, font);
    lv_obj_align(label, LV_ALIGN_CENTER, anchor_x, anchor_y);
    return label;
}

// Converts a polar coordinate (deg, radius) around screen center into a
// pixel offset -- reused at several different radii per wedge (title,
// value, row split, the two rim-side line endpoints), using LVGL's own
// fixed-point sine (the same helper the cyberdeck project's visualizer
// uses) instead of libm, since every angle this file ever passes in is
// a compile-time constant. cos(deg) = sin(deg + 90).
static void wedge_anchor(int16_t deg, int16_t radius, int16_t *x, int16_t *y)
{
    *x = (int16_t)(((int32_t)lv_trigo_sin(deg + 90) * radius) / LV_TRIGO_SIN_MAX);
    *y = (int16_t)(((int32_t)lv_trigo_sin(deg) * radius) / LV_TRIGO_SIN_MAX);
}

// Wraps an angle difference into (-180, 180] -- the standard range for
// "which direction/candidate is closer" comparisons. Shared by
// wedge_title_angle_tenths() (picking the more-upright of two tangent
// candidates) and wedge_index_for_point() (nearest-wedge-center search).
static int16_t normalize_deg_diff(int16_t diff)
{
    while (diff > 180) {
        diff -= 360;
    }
    while (diff <= -180) {
        diff += 360;
    }
    return diff;
}

// A title tangent to the ring at its wedge's own angle would read
// upside-down for any wedge in the bottom half of the circle (rotating
// text to exactly match the tangent line at, say, 6 o'clock flips it
// 180 deg from upright). The standard fix for radial labels: there are
// two tangent directions 180 deg apart, and this picks whichever keeps
// the title closest to upright (smallest rotation magnitude) rather
// than always using the same one. Returns an angle in lv_img_set_angle's
// units (0.1 deg, 0..3599, clockwise).
static int16_t wedge_title_angle_tenths(int16_t deg)
{
    int16_t cand1 = normalize_deg_diff((int16_t)(deg - 270));
    int16_t cand2 = normalize_deg_diff((int16_t)(deg - 90));

    int16_t abs1 = (cand1 < 0) ? (int16_t)-cand1 : cand1;
    int16_t abs2 = (cand2 < 0) ? (int16_t)-cand2 : cand2;
    int16_t chosen = (abs1 <= abs2) ? cand1 : cand2;

    int32_t tenths = (int32_t)chosen * 10;
    if (tenths < 0) {
        tenths += 3600;
    }
    return (int16_t)tenths;
}

// Renders a wedge's title into a small offscreen buffer and rotates the
// whole thing tangent to the ring (see wedge_title_angle_tenths()) --
// lv_label has no rotation support in this LVGL version (transform_angle
// is only honored by lv_img's own draw function; grep the LVGL source
// for LV_STYLE_TRANSFORM_ANGLE and only lv_img.c reads it), but
// lv_canvas is built on lv_img (lv_canvas_class.base_class ==
// &lv_img_class) and so inherits real rotation for free. The canvas is
// filled with LV_COLOR_CHROMA_KEY and created LV_IMG_CF_TRUE_COLOR_CHROMA_KEYED
// so only the glyphs themselves are opaque -- otherwise the canvas's
// own rectangular backing would rotate into view as a visible dark
// diamond over the wedge. Titles are static text set once at startup
// and never redrawn, so this one-time rasterize-and-rotate costs
// nothing at runtime.
// 118, not the six-wedge version's 136: at WEDGE_TITLE_R with this
// build's 45-deg visible span, the available chord is
// 2*175*sin(22.5) =~ 134px -- 118 leaves a comfortable margin.
#define TITLE_CANVAS_W 118
#define TITLE_CANVAS_H 24
static lv_color_t s_title_buf[WEDGE_COUNT][TITLE_CANVAS_W * TITLE_CANVAS_H];

static void create_wedge_title(lv_obj_t *scr, int idx, const char *text, lv_color_t accent,
                                int16_t deg, int16_t ax, int16_t ay)
{
    const lv_font_t *font = &lv_font_montserrat_16;

    lv_obj_t *canvas = lv_canvas_create(scr);
    lv_canvas_set_buffer(canvas, s_title_buf[idx], TITLE_CANVAS_W, TITLE_CANVAS_H,
                          LV_IMG_CF_TRUE_COLOR_CHROMA_KEYED);
    lv_canvas_fill_bg(canvas, LV_COLOR_CHROMA_KEY, LV_OPA_COVER);

    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = font;
    dsc.color = accent;
    dsc.align = LV_TEXT_ALIGN_CENTER;
    lv_canvas_draw_text(canvas, 0, (TITLE_CANVAS_H - lv_font_get_line_height(font)) / 2,
                         TITLE_CANVAS_W, &dsc, text);

    lv_obj_clear_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(canvas, LV_ALIGN_CENTER, ax, ay);
    lv_img_set_pivot(canvas, TITLE_CANVAS_W / 2, TITLE_CANVAS_H / 2);
    lv_img_set_antialias(canvas, true);
    lv_img_set_angle(canvas, wedge_title_angle_tenths(deg));
}

// Builds one lv_arc spanning [start,end] at the given angular range,
// with its own bounding object sized so its OUTER edge lands exactly at
// outer_r (see this file's top comment for why that's the correct way
// to size it, not outer_r's midpoint with some inner radius).
static lv_obj_t *create_arc_band(lv_obj_t *parent, uint16_t start, uint16_t end,
                                  int16_t outer_r, int16_t width, lv_color_t color)
{
    lv_obj_t *arc = lv_arc_create(parent);
    lv_obj_remove_style_all(arc);
    lv_obj_set_size(arc, outer_r * 2, outer_r * 2);
    lv_obj_center(arc);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(arc, start, end);
    lv_arc_set_angles(arc, start, end);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, color, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, false, LV_PART_INDICATOR);
    lv_obj_set_style_width(arc, 0, LV_PART_KNOB);
    lv_obj_set_style_height(arc, 0, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(arc, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);
    return arc;
}

// A wedge's two straight radial sides can't be drawn with lv_arc (which
// only strokes curves) -- these run from screen center out to the rim's
// outer edge at exactly the wedge's start/end angle, so together with
// the rim arc they close a full border around all three of a wedge's
// edges (the outer curve plus both straight sides; there's no separate
// inner edge to border since the body reaches all the way to center).
// lv_line doesn't copy its point array, so it has to stay alive for as
// long as the line object does -- s_wedge_side_pts (static storage)
// backs every line created here.
#define WEDGE_SIDE_LINE_W 4
static lv_point_t s_wedge_side_pts[WEDGE_COUNT][2][2];

static lv_obj_t *create_wedge_side_line(lv_obj_t *parent, lv_point_t pts[2], lv_color_t color)
{
    lv_obj_t *line = lv_line_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_pos(line, 0, 0);
    lv_obj_set_size(line, AMOLED_1IN75_WIDTH, AMOLED_1IN75_HEIGHT);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_line_set_points(line, pts, 2);
    lv_obj_set_style_line_color(line, color, 0);
    lv_obj_set_style_line_width(line, WEDGE_SIDE_LINE_W, 0);
    lv_obj_set_style_line_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_style_line_rounded(line, false, 0);
    return line;
}

static void create_wedge(lv_obj_t *scr, int idx)
{
    const wedge_def_t *def = &WEDGE_DEFS[idx];
    lv_color_t accent = lv_color_hex(def->accent_hex);
    int16_t deg = def->center_deg;
    int16_t half = WEDGE_VISIBLE_DEG / 2;
    uint16_t start = (uint16_t)((deg - half + 360) % 360);
    uint16_t end = (uint16_t)((deg + half) % 360);

    // Dark body first (fills the whole wedge from center out), thin
    // accent rim drawn after so it's on top at the outer edge.
    create_arc_band(scr, start, end, WEDGE_BODY_R, WEDGE_BODY_R, PANEL_DARK);
    lv_obj_t *rim = create_arc_band(scr, start, end, WEDGE_OUTER_R, WEDGE_RIM_W, accent);

    int16_t sx, sy, ex, ey;
    wedge_anchor((int16_t)start, WEDGE_OUTER_R, &sx, &sy);
    wedge_anchor((int16_t)end, WEDGE_OUTER_R, &ex, &ey);
    lv_point_t center = { AMOLED_1IN75_WIDTH / 2, AMOLED_1IN75_HEIGHT / 2 };

    s_wedge_side_pts[idx][0][0] = center;
    s_wedge_side_pts[idx][0][1] = (lv_point_t){ center.x + sx, center.y + sy };
    lv_obj_t *side0 = create_wedge_side_line(scr, s_wedge_side_pts[idx][0], accent);

    s_wedge_side_pts[idx][1][0] = center;
    s_wedge_side_pts[idx][1][1] = (lv_point_t){ center.x + ex, center.y + ey };
    lv_obj_t *side1 = create_wedge_side_line(scr, s_wedge_side_pts[idx][1], accent);

    int16_t tx, ty;
    wedge_anchor(deg, WEDGE_TITLE_R, &tx, &ty);
    create_wedge_title(scr, idx, def->header, accent, deg, tx, ty);

    s_wedges[idx].rim = rim;
    s_wedges[idx].side_line[0] = side0;
    s_wedges[idx].side_line[1] = side1;
    s_wedges[idx].accent = accent;
    s_wedges[idx].is_alert = false;

    int16_t value_r = (idx == W_CPU) ? WEDGE_VALUE_R_CPU : WEDGE_VALUE_R;
    int16_t vx, vy;
    wedge_anchor(deg, value_r, &vx, &vy);
    vy = (int16_t)(vy + def->extra_y);

    if (def->row_count == 1) {
        s_wedges[idx].row[0] = add_wedge_label(scr, def->font, accent, vx, vy);
    } else {
        s_wedges[idx].row[0] = add_wedge_label(scr, def->font, accent, vx, (int16_t)(vy + WEDGE_ROW0_Y_OFF));
        s_wedges[idx].row[1] = add_wedge_label(scr, def->font2, accent, vx, (int16_t)(vy + WEDGE_ROW1_Y_OFF));
    }
}

// Buckets a touch point into whichever wedge's center angle it's
// closest to (not by radius, and not by a fixed pitch-based bucket
// width) -- the visible gap between wedges is purely cosmetic
// (WEDGE_VISIBLE_DEG is well under the ~51-52 deg the wedges are
// actually spaced by), so a tap landing in that gap still reliably
// resolves to whichever wedge is nearest, rather than being a dead
// zone. A true nearest-center search (rather than a fixed +-half-pitch
// bucket) is used because WEDGE_CENTER_DEG's seven wedges aren't evenly
// spaced (360/7 isn't a whole number) -- this works regardless of
// whether the gaps between wedges are even.
static int wedge_index_for_point(lv_coord_t px, lv_coord_t py)
{
    int32_t dx = px - AMOLED_1IN75_WIDTH / 2;
    int32_t dy = py - AMOLED_1IN75_HEIGHT / 2;
    if (dx == 0 && dy == 0) {
        return -1; // dead center -- not part of any wedge
    }
    uint16_t deg = lv_atan2((int)dy, (int)dx);

    int best = -1;
    int16_t best_abs_diff = 0;
    for (int i = 0; i < WEDGE_COUNT; i++) {
        int16_t diff = normalize_deg_diff((int16_t)deg - WEDGE_DEFS[i].center_deg);
        int16_t abs_diff = (diff < 0) ? (int16_t)-diff : diff;
        if (best < 0 || abs_diff < best_abs_diff) {
            best = i;
            best_abs_diff = abs_diff;
        }
    }
    return best;
}

static void catcher_event_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    int idx = wedge_index_for_point(p.x, p.y);
    if (idx < 0) {
        return;
    }
    serial_link_send_button(WEDGE_DEFS[idx].btn_code);
    pulse_wedge(s_wedges[idx].rim);
    pulse_ring();
    flash_wedge_tap(idx);
    flash_ring_green();
}

static void set_pct_label(lv_obj_t *label, const char *pct)
{
    char buf[8]; // pct is always 0-100 (see serial_link.h) -- "100%" + NUL fits comfortably
    snprintf(buf, sizeof(buf), "%s%%", pct);
    lv_label_set_text(label, buf);
}

static void set_rw_labels(dash_wedge_t *w, const char *read_str, const char *write_str)
{
    char buf[SL_FIELD_MAX + 2]; // "R "/"W " prefix + the field's own max length
    snprintf(buf, sizeof(buf), "R %s", read_str);
    lv_label_set_text(w->row[0], buf);
    snprintf(buf, sizeof(buf), "W %s", write_str);
    lv_label_set_text(w->row[1], buf);
}

void ui_dashboard_update(const sys_stats_t *stats)
{
    set_pct_label(s_wedges[W_CPU].row[0], stats->cpu_pct);
    set_pct_label(s_wedges[W_RAM].row[0], stats->ram_pct);
    set_pct_label(s_wedges[W_MEMPRESSURE].row[0], stats->mem_pressure);
    set_pct_label(s_wedges[W_DISK].row[0], stats->disk_pct);

    set_rw_labels(&s_wedges[W_DISKIO], stats->disk_read, stats->disk_write);
    set_rw_labels(&s_wedges[W_NET], stats->net_read, stats->net_write);

    // Number on top, app name on bottom -- the opposite order from
    // DISK I/O/NETWORK's R-on-top/W-on-bottom, per request.
    lv_label_set_text(s_wedges[W_ENERGY].row[0], stats->energy_val);
    lv_label_set_text(s_wedges[W_ENERGY].row[1], stats->energy_app);

    apply_alerts(stats->alert_bits);
    flash_ring_repoll();

    s_last_update_ms = to_ms_since_boot(get_absolute_time());
    s_have_update = true;
}

// Resets every wedge's displayed value back to the same "--" placeholder
// shown before the first stats line ever arrives (see add_wedge_label()).
// Without this, a stale link only changed the ring -- the numbers stayed
// frozen at their last reading indefinitely, which reads as live data
// even when it's long since stopped being true (e.g. the board staying
// powered through a Mac shutdown/reboot cycle while the Mac companion
// daemon isn't running to send anything).
static void reset_wedge_values(void)
{
    for (int i = 0; i < WEDGE_COUNT; i++) {
        lv_label_set_text(s_wedges[i].row[0], "--");
        if (s_wedges[i].row[1]) {
            lv_label_set_text(s_wedges[i].row[1], "--");
        }
    }
}

void ui_dashboard_task(void)
{
    uint32_t now = to_ms_since_boot(get_absolute_time());
    bool stale = (!s_have_update) || (now - s_last_update_ms > DASH_STALE_MS);
    if (stale != s_ring_is_stale) {
        s_ring_is_stale = stale;
        update_ring_color();
        pulse_ring();
        if (stale) {
            reset_wedge_values();
            apply_alerts(0); // also clear any latched alert outlines -- their values are no longer known-good either
        }
    }
}

void ui_dashboard_init(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, BG_BLACK, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // Full-screen invisible touch target -- see wedge_index_for_point()
    // for why a single catcher plus angle math is used instead of six
    // individually-clickable shapes (LVGL's click hit-testing is
    // bounding-box based, and a pie wedge's real hit area isn't one).
    lv_obj_t *catcher = lv_obj_create(scr);
    lv_obj_remove_style_all(catcher);
    lv_obj_set_size(catcher, AMOLED_1IN75_WIDTH, AMOLED_1IN75_HEIGHT);
    lv_obj_center(catcher);
    lv_obj_add_flag(catcher, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(catcher, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(catcher, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(catcher, catcher_event_cb, LV_EVENT_CLICKED, NULL);

    for (int i = 0; i < WEDGE_COUNT; i++) {
        create_wedge(scr, i);
    }

    create_ring(scr);

    s_have_update = false;
    s_last_update_ms = 0;
}

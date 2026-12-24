#include <pebble.h>

// ROOT CAUSE, FOUND AND FIXED: strtol() itself faults on this Pebble Time 2 /
// Emery hardware+toolchain combination - confirmed by isolating a bare
// strtol() call with nothing else running (no AppMessage, no UI, nothing).
// Likely a broken/missing libc implementation for this target. Fixed by
// parsing hex digits manually (hex_nibble/parse_hex_color below) instead of
// using the C library at all. No more <stdlib.h>, no more strlen() either,
// since that was the only other libc string function in this path.
// strncpy/strftime/snprintf are fine - they're already proven working
// elsewhere in this exact codebase on real hardware; only strtol/strlen were
// the confirmed-broken ones.

#define MAX_INTENSITY 20
#define STEP 2

// AppMessage buffers, sized to what we actually send/receive rather than
// app_message_open()'s platform maximum.
// Inbox is 256, not 128: the motor_labels setting is a string of up to ~100
// characters ("dolce=Inner,Outer;edge=..."), which wouldn't fit beside the
// dictionary header in 128 bytes.
#define APP_MESSAGE_INBOX_SIZE 256
#define APP_MESSAGE_OUTBOX_SIZE 128

#define UI_STYLE_BASIC 0
#define UI_STYLE_DISCRETE 1

#define DISCRETE_FACE_ANALOG 0
#define DISCRETE_FACE_CHRONO 1

#define BATTERY_SOURCE_WATCH 0
#define BATTERY_SOURCE_TOY 1

#define SECONDARY_DISPLAY_DATE 0
#define SECONDARY_DISPLAY_STEPS 1
#define SECONDARY_DISPLAY_HR 2

// Emery/Gabbro only - how a tap/knock toggles play/pause (see TOUCH_MODE_*
// state and apply_touch_mode()).
#define TOUCH_MODE_ACCEL 0
#define TOUCH_MODE_TOUCHSCREEN 1
#define TOUCH_MODE_OFF 2
// Touchscreen, plus with a two-motor toy the left half of the screen swipes
// motor 1 and the right half motor 2.
#define TOUCH_MODE_MIXER 3

// How the phone reaches the toy: Wi-Fi = PebbleKit JS -> Lovense Remote's
// Game Mode; Bluetooth = the Android companion app talks to the toy directly.
// Sent with every command so whichever side isn't selected stays quiet.
#define LINK_MODE_WIFI 0
#define LINK_MODE_BLUETOOTH 1

#define BT_STATE_CONNECTING 0
#define BT_STATE_CONNECTED 1
#define BT_STATE_DISCONNECTED 2
#define BT_BLINK_INTERVAL_MS 650

#define PERSIST_KEY_UI_STYLE 1
#define PERSIST_KEY_BASIC_BG 2
#define PERSIST_KEY_BASIC_TEXT 3
#define PERSIST_KEY_BASIC_ACCENT 4
#define PERSIST_KEY_DISCRETE_BEZEL 5
#define PERSIST_KEY_DISCRETE_BG 6
#define PERSIST_KEY_DISCRETE_TEXT 7
#define PERSIST_KEY_DISCRETE_ACTIVE 8
#define PERSIST_KEY_DISCRETE_FACE 9
#define PERSIST_KEY_BATTERY_SOURCE 10
#define PERSIST_KEY_SECONDARY_DISPLAY 11
#define PERSIST_KEY_TOUCH_MODE 12
#define PERSIST_KEY_AUTO_TIMEOUT 13
#define PERSIST_KEY_LINK_MODE 14
#define PERSIST_KEY_BOTH_MODE 15
#define PERSIST_KEY_TZ_OFFSET 16
#define PERSIST_KEY_GMT_24H 17
#define PERSIST_KEY_MOTOR_LABELS 18
#define PERSIST_KEY_DUAL_HINT_SHOWN 19

// --- Two-motor toys (Dolce, Edge, Gemini, Hyphy) ---
// The phone reports how many motors the current target can drive separately
// (toy_motors). With 2, the watch keeps a level per motor plus a focus:
// Both (UP/DOWN move both), Motor 1 or Motor 2. Hold SELECT steps Both ->
// Motor 1 -> Motor 2 before moving on to the next toy. The watch owns both
// levels and sends them with every command, so nothing shown can go stale.
#define FOCUS_BOTH 0
#define FOCUS_A 1
#define FOCUS_B 2

// What UP/DOWN do while the focus is Both (both_mode setting).
#define BOTH_MODE_SAME 0 // default: a press puts both motors at one level
#define BOTH_MODE_GAP 1  // both move together, keeping any difference

#define MOTOR_LABEL_MAX 7


#define PATTERN_STEADY 0
#define PATTERN_PULSE 1
#define PATTERN_WAVE 2
#define PATTERN_ALTERNATE 3 // two-motor targets only: the motors take turns
#define PATTERN_COUNT 4

#if defined(PBL_ROUND)
#define BASIC_BAR_SIZE 26 // height of the bottom bar on round displays
#else
#define BASIC_BAR_SIZE 20 // width of the right-edge bar on rectangular displays
#endif

// Discrete-mode layout reference: the design spec's device-pixel numbers are
// tuned for Pebble Time 2 (Emery), 200x228. On other rectangular platforms
// (aplite/basalt/diorite, 144x168) every Emery-derived constant is scaled
// down proportionally via layout_scale_permille()/emery_px() below, rather
// than clipping - matching how frame_update_proc/day_row_update_proc already
// degrade gracefully to any rectangular size instead of hardcoding one
// platform. Chalk (round) uses its own hand-tuned numbers, unscaled.
#define REF_W 200
#define REF_H 228

// Haptic confirmation when cycling patterns: buzz count matches position in
// the list above (1 buzz = Steady, 2 = Pulse, 3 = Wave). Works identically
// in both UI styles and needs nothing on screen, so it's the one piece of
// feedback that doesn't compromise Discrete mode's disguise.
static const uint32_t HAPTIC_STEADY[] = { 100 };
static const uint32_t HAPTIC_PULSE[] = { 100, 100, 100 };
static const uint32_t HAPTIC_WAVE[] = { 100, 100, 100, 100, 100 };
static const uint32_t HAPTIC_ALTERNATE[] = { 100, 100, 100, 100, 100, 100, 100 };
static const VibePattern HAPTIC_PATTERNS[PATTERN_COUNT] = {
  { .durations = HAPTIC_STEADY, .num_segments = ARRAY_LENGTH(HAPTIC_STEADY) },
  { .durations = HAPTIC_PULSE, .num_segments = ARRAY_LENGTH(HAPTIC_PULSE) },
  { .durations = HAPTIC_WAVE, .num_segments = ARRAY_LENGTH(HAPTIC_WAVE) },
  { .durations = HAPTIC_ALTERNATE, .num_segments = ARRAY_LENGTH(HAPTIC_ALTERNATE) },
};

// Focus changes use long (300ms) pulses so they can't be mistaken for the
// short pattern buzzes above: Motor 1 = one long, Motor 2 = two long,
// Both = long then short.
static const uint32_t HAPTIC_FOCUS_BOTH[] = { 300, 150, 100 };
static const uint32_t HAPTIC_FOCUS_A[] = { 300 };
static const uint32_t HAPTIC_FOCUS_B[] = { 300, 150, 300 };
static const VibePattern HAPTIC_FOCUS[3] = {
  { .durations = HAPTIC_FOCUS_BOTH, .num_segments = ARRAY_LENGTH(HAPTIC_FOCUS_BOTH) },
  { .durations = HAPTIC_FOCUS_A, .num_segments = ARRAY_LENGTH(HAPTIC_FOCUS_A) },
  { .durations = HAPTIC_FOCUS_B, .num_segments = ARRAY_LENGTH(HAPTIC_FOCUS_B) },
};

static Window *s_window;

// Basic UI - openly labeled remote control layout. Only exists in memory
// while Basic is the active style; built/torn down on switch, not just
// hidden, so we're never paying for both UIs' layers at once.
static Layer *s_basic_container;
static TextLayer *s_intensity_layer;
static TextLayer *s_status_layer;
static Layer *s_pattern_layer; // vector glyph (Steady/Pulse/Wave), not text
static TextLayer *s_tip_layer;
static TextLayer *s_basic_toy_layer; // persistent "<toy name> - <battery>%" row
static Layer *s_pair_layer; // two-motor readout, shown in place of s_intensity_layer
static Layer *s_button_bar_layer; // vector-drawn chevrons/pause-play - no bitmaps, no ActionBarLayer

// Discrete UI - looks like a plain analog or digital watchface (see
// s_discrete_face). Vibration level is encoded only through hand/needle
// position and color, never a digit - so unlike the old single Discrete
// face, there's nothing here to "disguise" via idle digit-swapping. Same
// lazy build/teardown as Basic. Not every pointer below is used by every
// face/platform combination - build_discrete_ui only creates what the
// current face+platform need, and teardown_discrete_ui destroys whichever
// of these are non-NULL.
static Layer *s_discrete_container;
static Layer *s_frame_layer;
static Layer *s_day_row_layer;    // 1d/rect only - reuses the one-layer-7-letters trick
static Layer *s_status_row_layer; // both faces - "BT" label + status dot + battery, one layer
static Layer *s_hands_layer;      // 1b only - ticks + hour/minute/level hands + cap
static Layer *s_subdial_layer;    // 1d only - ring + ticks + needle + cap (motor 1)
static Layer *s_subdial_b_layer;  // 1d with a two-motor toy only - motor 2's sub-dial
static Layer *s_register_layer;   // 1d/rect only - Steady/Pulse/Wave totalizer
static TextLayer *s_time_layer;   // 1d only - digital "HH:MM"
static TextLayer *s_date_layer;   // both faces - also doubles as the toy-name reveal target
static char s_date_text[24] = ""; // last real date string, restored after a toy-name reveal
static AppTimer *s_toy_display_timer = NULL;
static int s_current_wday = 0; // 0=Sunday, read by the day-row draw callback

static int s_intensity = 0;
static bool s_active = false; // true = vibrating, false = paused
static int s_ui_style = UI_STYLE_BASIC;
static int s_discrete_face = DISCRETE_FACE_ANALOG;
static int s_pattern = PATTERN_STEADY;
static int s_bt_state = BT_STATE_CONNECTING; // optimistic-unknown until the first real signal
static AppTimer *s_bt_blink_timer = NULL;
static bool s_bt_blink_on = false;
static char s_toy_name[24] = "All Toys";
static int s_battery_source = BATTERY_SOURCE_WATCH;
static int s_secondary_display = SECONDARY_DISPLAY_DATE;
static int s_toy_battery = -1; // 0-100, or -1 = unknown (not persisted - meaningless until resent)
static int s_touch_mode = TOUCH_MODE_ACCEL; // Emery/Gabbro only - see TOUCH_MODE_*

// Two-motor state - see FOCUS_*. s_intensity doubles as motor 1's level.
static int s_level_b = 0;
static int s_focus = FOCUS_BOTH;
static int s_toy_motors = 1;
static char s_toy_model[16] = "";
static int s_both_mode = BOTH_MODE_SAME;
// Set from sending next_toy until the phone answers with the new target.
static bool s_next_toy_pending = false;
static int s_tz_offset_minutes = 0; // second time zone for the GMT hand, minutes from UTC
static bool s_gmt_24h = false;
static char s_motor_labels[112] = ""; // "dolce=Inner,Outer;edge=Base,Tip" from settings
static char s_label_a[MOTOR_LABEL_MAX + 1] = "";
static char s_label_b[MOTOR_LABEL_MAX + 1] = "";
static char s_reveal_text[32] = ""; // focus-change reveal, e.g. "Dolce 2" or "Inner"
static char s_tip_text[48] = "";

static bool is_dual(void) {
  return s_toy_motors == 2;
}

static int clamp_level(int level) {
  return level < 0 ? 0 : (level > MAX_INTENSITY ? MAX_INTENSITY : level);
}

// Patterns offered for the current target: Alternate only makes sense with
// two motors.
static int available_pattern_count(void) {
  return is_dual() ? PATTERN_COUNT : PATTERN_COUNT - 1;
}

// Accelerometer mode: two knocks within ACCEL_DOUBLE_TAP_WINDOW_MS toggle
// play/pause. A single knock just arms the window - shaking the watch
// doesn't reliably produce a matched pair, unlike a deliberate double-knock.
static AppTimer *s_accel_tap_window_timer = NULL;
#define ACCEL_DOUBLE_TAP_WINDOW_MS 400

// Touchscreen mode: raw touch_service state for building tap/double-tap/
// long-press gestures ourselves (the SDK's tap_recognizer only recognizes a
// single tap, and there's no long-press recognizer at all).
static GPoint s_touch_down_point;
static bool s_touch_moved;
static bool s_touch_long_press_fired;
static AppTimer *s_touch_long_press_timer = NULL;
static AppTimer *s_touch_tap_window_timer = NULL;
#define TOUCH_LONG_PRESS_MS 600
#define TOUCH_DOUBLE_TAP_WINDOW_MS 400
#define TOUCH_MOVE_THRESHOLD_PX 15

// Idle behavior is Discrete-only now (the level hand/needle reverting to
// real seconds while idle) - Basic mode no longer reacts to s_idle at all,
// so reset_idle_timer() only arms the timer while Discrete is active.
static bool s_idle = false; // true after IDLE_TIMEOUT_MS with no button press
static AppTimer *s_idle_timer = NULL;
#define IDLE_TIMEOUT_MS 10000

// Safety auto-pause: after s_auto_timeout_minutes of continuous vibration
// with no interaction, force a pause. 0 = off. Both timers are only ever
// armed while s_active - see reset_idle_timer().
static int s_auto_timeout_minutes = 3;
static int s_link_mode = LINK_MODE_WIFI;
static AppTimer *s_auto_timeout_timer = NULL;
static AppTimer *s_timeout_warning_timer = NULL;
#define TIMEOUT_WARNING_LEAD_MS 15000
#define TIMEOUT_WARNING_PULSE_MS 1750

// Gesture-control-change hint card: brief slide-in explanation shown whenever
// the phone changes touch_play_mode, so the new gesture set is discoverable
// without needing to already know it. Created once in window_load and
// reused for every trigger, rather than torn down/rebuilt with the Basic/
// Discrete UI - show_gesture_hint_card() re-parents it to the top of the
// root layer on every trigger, so it stays above whichever container is
// currently built regardless of intervening switch_ui_style() rebuilds.
static Layer *s_hint_card_layer = NULL;
static bool s_hint_card_visible = false;
static AppTimer *s_hint_card_dismiss_timer = NULL;
static PropertyAnimation *s_hint_card_anim = NULL;
static char s_hint_card_text[140];
static GPoint s_hint_touch_down_point;
#define HINT_CARD_HEIGHT 54
#define HINT_CARD_HEIGHT_ROUND 84
#define HINT_CARD_ANIM_MS 220
#define HINT_CARD_AUTO_DISMISS_MS 6000
#define HINT_CARD_SWIPE_THRESHOLD_PX 15

#if defined(PBL_TOUCH)
// Swipe-to-set-intensity overlay: a vertical drag on the touchscreen sets
// intensity directly from finger position (bottom = 0, top = MAX_INTENSITY),
// live during the drag, in both Basic and Discrete. Full-screen layer
// created once in window_load (like the hint card above) so it survives
// Basic/Discrete switches; switch_ui_style() re-raises it above whichever
// container it just (re)built so it stays topmost.
static Layer *s_swipe_overlay_layer = NULL;
// Child of s_swipe_overlay_layer, frame kept in sync with the fill boundary
// every redraw - Pebble clips a layer's drawing to its own frame by default,
// which is what actually reveals only the part of the (re-drawn, white)
// number sitting over the wash. graphics_draw_text's own `box` argument
// can't do this by itself: text always draws from the top of the box you
// give it, so a shorter box only ever reveals the top of the glyph, never
// lets you reveal just the bottom while keeping the glyph's position fixed.
static Layer *s_swipe_number_white_layer = NULL;
static int s_swipe_intensity = 0;            // 0-MAX_INTENSITY, live during a drag
static uint8_t s_swipe_fade_progress = 255;  // 255 = fully visible, 0 = gone
static Animation *s_swipe_fade_anim = NULL;
static int s_swipe_last_sent = -1;           // last quantized value pushed via send_command_msg
// Which motor(s) this drag sets: the focus, or in Mixer mode with a
// two-motor toy, the half of the screen the finger went down on.
static int s_swipe_target = FOCUS_BOTH;
// Computed once in swipe_overlay_update_proc and reused by
// swipe_overlay_white_update_proc, which lays out the exact same string in
// the exact same font over the exact same bounds right after it - the white
// layer is a child of the overlay layer, so Pebble always redraws it
// immediately after its parent within the same frame, making this a safe
// same-frame hand-off rather than a stale cache. Avoids computing text
// layout twice per frame during a live swipe drag, which can redraw many
// times a second.
static GSize s_swipe_text_size;
#define SWIPE_FADE_MS 120
#endif

static GColor s_basic_bg_color;
static GColor s_basic_text_color;
static GColor s_basic_accent_color;
static GColor s_basic_pattern_color; // computed - accent blended toward text, for readability on dark accents
static GColor s_discrete_bezel_color;  // "bg" role in the design spec - bezel/outside-the-face color
static GColor s_discrete_bg_color;     // "face" role in the design spec - dial/card background
static GColor s_discrete_text_color;
static GColor s_discrete_muted_color;  // computed - blend(face, text), for secondary elements
static GColor s_discrete_active_color; // vibrating-state signal color, default Lovense pink, independent of presets

static const char *WEEKDAY_LETTERS[7] = { "S", "M", "T", "W", "T", "F", "S" };

static void update_discrete_display(void);
static void update_basic_display(void);
static void update_basic_toy_row(void);
static void click_config_provider(void *context);
static void select_pattern(int pattern);
static void cycle_pattern(int direction);
static void apply_touch_mode(void);
static void dismiss_gesture_hint_card(void);
static void send_command_msg(const char *command, int intensity);
static void send_command_levels(const char *command, int level_a, int level_b);
static void show_hint_card_text(const char *text);
static void rebuild_discrete_face(void);

static void log_heap(const char *label) {
  APP_LOG(APP_LOG_LEVEL_INFO, "[heap] %s: free=%d used=%d",
          label, (int)heap_bytes_free(), (int)heap_bytes_used());
}

static int hex_nibble(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return 0;
}

static GColor parse_hex_color(const char *hex) {
  int r = 0, g = 0, b = 0;
  // Checking each character directly instead of strlen() - avoids relying
  // on any more libc string functions than necessary, given strtol() turned
  // out to be broken on this platform.
  if (hex && hex[0] == '#' && hex[1] && hex[2] && hex[3] && hex[4] && hex[5] && hex[6]) {
    r = hex_nibble(hex[1]) * 16 + hex_nibble(hex[2]);
    g = hex_nibble(hex[3]) * 16 + hex_nibble(hex[4]);
    b = hex_nibble(hex[5]) * 16 + hex_nibble(hex[6]);
  }
  return GColorFromRGB(r, g, b);
}

// 8-bit-packed representation of a GColor already in hand - lets
// inbox_received_callback compare an incoming color against the one
// currently applied without round-tripping through persist storage, so it
// can skip the persist_write_int()/apply_*_colors() work entirely when
// nothing changed.
static uint32_t packed_from_color(GColor c) {
  GColor8 raw = c;
  return (uint32_t)raw.argb;
}

static GColor color_from_packed(int packed) {
  GColor8 c;
  c.argb = (uint8_t)packed;
  return c;
}

static GColor blend_colors(GColor a, GColor b) {
#if !defined(PBL_COLOR)
  // On 1-bit displays an RGB blend just quantizes to whichever of black/
  // white is nearest, with no dithering - and the common default (white
  // bg + black text) produces a ~66%-bright gray that rounds to white,
  // making the "muted" element vanish entirely against a white
  // background. Confirmed on real aplite/diorite hardware: the BT status
  // row and 6 of 7 day-of-week letters were invisible. GColorDarkGray is
  // a named palette entry that always renders as a checkerboard dither on
  // 1-bit displays instead of quantizing to a solid color, guaranteeing
  // visibility regardless of which colors were actually being blended.
  return GColorDarkGray;
#else
  // A plain 50/50 blend, done on GColor8's 2-bit-per-channel values (each
  // channel is 0-3, representing 0/85/170/255). Used to derive "secondary"
  // colors (a muted date/day-row tone, a readable pattern-label tint) from
  // whatever colors are actually chosen, instead of a hardcoded constant
  // that only looks right against a pale background.
  GColor8 ca = a;
  GColor8 cb = b;
  int ar = (ca.argb >> 4) & 0x3;
  int ag = (ca.argb >> 2) & 0x3;
  int ab = ca.argb & 0x3;
  int br = (cb.argb >> 4) & 0x3;
  int bg = (cb.argb >> 2) & 0x3;
  int bb = cb.argb & 0x3;
  int r = ((ar + br + 1) / 2) * 85;
  int g = ((ag + bg + 1) / 2) * 85;
  int b_val = ((ab + bb + 1) / 2) * 85;
  return GColorFromRGB(r, g, b_val);
#endif
}

// Weighted blend toward `bg` - `weight` is `fg`'s share, 0-255 (255 = pure
// fg/opaque, 0 = pure bg/invisible). Used by the swipe-intensity overlay:
// Pebble's solid fills (graphics_fill_rect et al.) ignore GColor8's alpha
// channel entirely - confirmed on real Emery/Gabbro hardware, where a
// "translucent" wash rendered fully opaque instead. Alpha compositing only
// applies to bitmaps. Pre-blending in software and filling with the solid
// result is the only way to get an actual translucent-looking wash.
static GColor blend_toward(GColor fg, GColor bg, uint8_t weight) {
  GColor8 cf = fg;
  GColor8 cb = bg;
  int fr = ((cf.argb >> 4) & 0x3) * 85;
  int fg_ = ((cf.argb >> 2) & 0x3) * 85;
  int fb = (cf.argb & 0x3) * 85;
  int br = ((cb.argb >> 4) & 0x3) * 85;
  int bg_ = ((cb.argb >> 2) & 0x3) * 85;
  int bb = (cb.argb & 0x3) * 85;
  int r = (fr * weight + br * (255 - weight)) / 255;
  int g = (fg_ * weight + bg_ * (255 - weight)) / 255;
  int b = (fb * weight + bb * (255 - weight)) / 255;
  return GColorFromRGB(r, g, b);
}

static void recompute_discrete_muted(void) {
  s_discrete_muted_color = blend_colors(s_discrete_bg_color, s_discrete_text_color);
}

static void recompute_basic_pattern_color(void) {
  s_basic_pattern_color = blend_colors(s_basic_accent_color, s_basic_text_color);
}

// --- Two-motor helpers ---

// Copies the custom labels for the current toy model out of the settings
// string "model=A,B;model=A,B" into s_label_a/s_label_b (empty = no custom
// label). Parsed by hand - no libc string functions on this platform (see
// the strtol note at the top of this file).
static void resolve_motor_labels(void) {
  s_label_a[0] = '\0';
  s_label_b[0] = '\0';
  if (!s_toy_model[0]) {
    return;
  }
  const char *p = s_motor_labels;
  while (*p) {
    const char *m = s_toy_model;
    const char *q = p;
    while (*m && *q && *q != '=' && *q == *m) {
      m++;
      q++;
    }
    bool match = (*m == '\0' && *q == '=');
    while (*q && *q != '=' && *q != ';') {
      q++;
    }
    if (*q == '=') {
      q++;
      if (match) {
        int i = 0;
        while (*q && *q != ',' && *q != ';' && i < MOTOR_LABEL_MAX) {
          s_label_a[i++] = *q++;
        }
        s_label_a[i] = '\0';
        while (*q && *q != ',' && *q != ';') {
          q++;
        }
        if (*q == ',') {
          q++;
          i = 0;
          while (*q && *q != ';' && i < MOTOR_LABEL_MAX) {
            s_label_b[i++] = *q++;
          }
          s_label_b[i] = '\0';
        }
        return;
      }
    }
    while (*q && *q != ';') {
      q++;
    }
    if (*q == ';') {
      q++;
    }
    p = q;
  }
}

// "Motor 1" / "Motor 2", or the custom label from settings.
static void motor_label(int motor, char *buf, size_t size) {
  const char *custom = (motor == FOCUS_B) ? s_label_b : s_label_a;
  if (custom[0]) {
    snprintf(buf, size, "%s", custom);
  } else {
    snprintf(buf, size, "Motor %d", motor == FOCUS_B ? 2 : 1);
  }
}

// Basic's tip line names what the *next* Hold SELECT will do, so the
// two-motor cycle teaches itself.
static const char *current_tip_text(void) {
  char next[16];
  if (!is_dual() || s_focus == FOCUS_B) {
    snprintf(next, sizeof(next), "toy");
  } else {
    motor_label(s_focus == FOCUS_BOTH ? FOCUS_A : FOCUS_B, next, sizeof(next));
    if (next[0] == 'M') {
      next[0] = 'm'; // "Hold SELECT: motor 1" reads better mid-sentence
    }
  }
  snprintf(s_tip_text, sizeof(s_tip_text), "Hold UP/DOWN: pattern\nHold SELECT: %s", next);
  return s_tip_text;
}

// --- Discrete-mode geometry helpers ---

// angle is in TRIG_MAX_ANGLE-scaled units, 0 = straight up (12 o'clock),
// increasing clockwise - the standard Pebble watch-hand convention.
static int32_t angle_for_fraction(int32_t numerator, int32_t denominator) {
  return (TRIG_MAX_ANGLE * numerator) / denominator;
}

// Conservative (min-of-both-axes) scale factor, in permille, of `bounds`
// against the Emery reference size - always 1000 on real Emery hardware.
static int32_t layout_scale_permille(GRect bounds) {
  int32_t w_ratio = ((int32_t)bounds.size.w * 1000) / REF_W;
  int32_t h_ratio = ((int32_t)bounds.size.h * 1000) / REF_H;
  return (w_ratio < h_ratio) ? w_ratio : h_ratio;
}

// The window's bounds never change at runtime on a given device, so this
// scale factor is really a per-platform constant - but several redraw
// callbacks (analog_hands_update_proc, chrono_subdial_update_proc,
// pattern_register_update_proc, handle_pattern_long_press) were each
// recomputing it via layout_scale_permille() on every single call, on every
// redraw. Cached here after the first call instead - computed once, reused
// for the rest of the app's lifetime.
static int32_t cached_layout_scale_permille(void) {
  static int32_t s_scale = 0;
  static bool s_scale_computed = false;
  if (!s_scale_computed) {
    s_scale = layout_scale_permille(layer_get_bounds(window_get_root_layer(s_window)));
    s_scale_computed = true;
  }
  return s_scale;
}

static int16_t emery_px(int16_t px, int32_t permille) {
  int16_t v = (int16_t)(((int32_t)px * permille) / 1000);
  return v > 0 ? v : 1; // never let a scaled width/length collapse to 0
}

// Fills a rectangle of the given width, spanning from `inner_offset` to
// `inner_offset + length` along the axis rotated `angle` clockwise from
// straight up, pivoting at `pivot`. inner_offset=0 => one end sits exactly
// on the pivot (hands, needles). inner_offset = radius - len => a short
// segment near the rim (ticks), never reaching the pivot.
static void draw_rotated_rect(GContext *ctx, GPoint pivot, int32_t angle,
                               int16_t width, int16_t inner_offset,
                               int16_t length, GColor color) {
  int32_t s = sin_lookup(angle);
  int32_t c = cos_lookup(angle);
  int16_t half_w = width / 2;
  int16_t near = inner_offset;
  int16_t far = inner_offset + length;

  GPoint near_c = {
    .x = (int16_t)(pivot.x + (s * near) / TRIG_MAX_RATIO),
    .y = (int16_t)(pivot.y - (c * near) / TRIG_MAX_RATIO),
  };
  GPoint far_c = {
    .x = (int16_t)(pivot.x + (s * far) / TRIG_MAX_RATIO),
    .y = (int16_t)(pivot.y - (c * far) / TRIG_MAX_RATIO),
  };
  if (half_w == 0) {
    // 1px wide (ticks and needles scaled down for the 144x168 watches): a
    // filled path would have no area at all, so draw a plain line.
    graphics_context_set_stroke_color(ctx, color);
    graphics_context_set_stroke_width(ctx, 1);
    graphics_draw_line(ctx, near_c, far_c);
    return;
  }
  int16_t perp_x = (int16_t)((c * half_w) / TRIG_MAX_RATIO);
  int16_t perp_y = (int16_t)((s * half_w) / TRIG_MAX_RATIO);
  if (half_w == 1) {
    // Truncating 1 * sin/cos gives 0 on both axes at any diagonal angle,
    // which collapsed thin needles to nothing everywhere except 12, 3, 6
    // and 9 o'clock. Round instead. Cardinal angles come out the same.
    perp_x = (int16_t)((c + (c >= 0 ? TRIG_MAX_RATIO / 2 : -TRIG_MAX_RATIO / 2)) / TRIG_MAX_RATIO);
    perp_y = (int16_t)((s + (s >= 0 ? TRIG_MAX_RATIO / 2 : -TRIG_MAX_RATIO / 2)) / TRIG_MAX_RATIO);
  }

  // A single GPath, created once and reused for every rotated-rect draw
  // (ticks, hands, needles - up to ~15 calls per redraw, and this redraws
  // once a second whenever the Analog face is idle or the Chrono face is
  // active) instead of gpath_create()/gpath_destroy() on every single call.
  // gpath_create() just copies the points pointer into the GPath struct, so
  // overwriting this same static array and calling gpath_draw_filled again
  // is equivalent to recreating the path from scratch, without repeatedly
  // round-tripping the heap in the hottest redraw path in the app.
  static GPoint s_rect_points[4];
  static GPath *s_rect_path = NULL;
  if (!s_rect_path) {
    GPathInfo info = { .num_points = 4, .points = s_rect_points };
    s_rect_path = gpath_create(&info);
  }

  s_rect_points[0] = GPoint((int16_t)(near_c.x - perp_x), (int16_t)(near_c.y - perp_y));
  s_rect_points[1] = GPoint((int16_t)(near_c.x + perp_x), (int16_t)(near_c.y + perp_y));
  s_rect_points[2] = GPoint((int16_t)(far_c.x  + perp_x), (int16_t)(far_c.y  + perp_y));
  s_rect_points[3] = GPoint((int16_t)(far_c.x  - perp_x), (int16_t)(far_c.y  - perp_y));

  graphics_context_set_fill_color(ctx, color);
  gpath_draw_filled(ctx, s_rect_path);
}

// Draws a small vector glyph encoding a Steady/Pulse/Wave pattern, centered
// within `frame`: Steady is a flat horizontal line, Pulse a square wave,
// Wave a sine-like curve approximated with short line segments sampling
// sin_lookup() - no floating point, matching angle_for_fraction/
// draw_rotated_rect's existing fixed-point trig idiom elsewhere in this
// file. Takes `pattern` explicitly rather than reading the global
// s_pattern, since the register redesign below needs to draw all three
// glyphs side by side regardless of which one is currently selected; the
// 6 o'clock tick and Basic-mode indicator just pass s_pattern. `stroke_width`
// is also explicit rather than derived from `frame` - the register's own
// design spec calls for 2px when a column is selected and 1px otherwise,
// which has nothing to do with the glyph's size. Shared by all call sites
// so "what Pulse looks like" has one definition.
static void draw_pattern_glyph(GContext *ctx, GRect frame, GColor color, int pattern,
                                uint8_t stroke_width) {
  int16_t cx = (int16_t)(frame.origin.x + frame.size.w / 2);
  int16_t cy = (int16_t)(frame.origin.y + frame.size.h / 2);
  int16_t half_w = (int16_t)(frame.size.w / 2);
  int16_t half_h = (int16_t)(frame.size.h / 2);

  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, stroke_width);

  if (pattern == PATTERN_PULSE) {
    // Square wave: low - up - high - down - low, three equal-width segments.
    int16_t third = (int16_t)((2 * half_w) / 3);
    GPoint p0 = { (int16_t)(cx - half_w), (int16_t)(cy + half_h) };
    GPoint p1 = { (int16_t)(p0.x + third), (int16_t)(cy + half_h) };
    GPoint p2 = { p1.x, (int16_t)(cy - half_h) };
    GPoint p3 = { (int16_t)(p2.x + third), (int16_t)(cy - half_h) };
    GPoint p4 = { p3.x, (int16_t)(cy + half_h) };
    GPoint p5 = { (int16_t)(cx + half_w), (int16_t)(cy + half_h) };
    graphics_draw_line(ctx, p0, p1);
    graphics_draw_line(ctx, p1, p2);
    graphics_draw_line(ctx, p2, p3);
    graphics_draw_line(ctx, p3, p4);
    graphics_draw_line(ctx, p4, p5);
  } else if (pattern == PATTERN_WAVE) {
    // One full sine cycle, sampled into 8 short segments via sin_lookup().
    const int samples = 8;
    GPoint prev = { (int16_t)(cx - half_w), cy };
    for (int i = 1; i <= samples; i++) {
      int32_t angle = (TRIG_MAX_ANGLE * i) / samples;
      GPoint pt = {
        .x = (int16_t)(cx - half_w + (2 * half_w * i) / samples),
        .y = (int16_t)(cy - (sin_lookup(angle) * half_h) / TRIG_MAX_RATIO),
      };
      graphics_draw_line(ctx, prev, pt);
      prev = pt;
    }
  } else if (pattern == PATTERN_ALTERNATE) {
    // Four dashes stepping high, low, high, low with no risers between them
    // - "one motor, then the other" - which keeps it distinct from Pulse's
    // connected square wave.
    int16_t quarter = (int16_t)((2 * half_w) / 4);
    for (int i = 0; i < 4; i++) {
      int16_t x0 = (int16_t)(cx - half_w + i * quarter);
      int16_t y = (int16_t)((i % 2 == 0) ? cy - half_h : cy + half_h);
      graphics_draw_line(ctx, GPoint((int16_t)(x0 + 1), y), GPoint((int16_t)(x0 + quarter - 2), y));
    }
  } else { // PATTERN_STEADY
    graphics_draw_line(ctx, GPoint((int16_t)(cx - half_w), cy), GPoint((int16_t)(cx + half_w), cy));
  }
}

// --- Discrete UI drawing: shared elements ---

static void frame_update_proc(Layer *layer, GContext *ctx) {
  // Draws the face fill and bezel as one opaque layer, so it doubles as the
  // background for everything else in Discrete mode. Both colors come from
  // the phone's settings page. Already matches the 1b/1d design spec's bezel
  // geometry exactly (inset 8px device, corner radius 13px device on
  // rectangular platforms) - carried over unchanged from the original face.
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, s_discrete_bezel_color);
#if defined(PBL_ROUND)
  // Round hardware (Chalk) clips anything drawn outside the physical circle
  // automatically, so a full-bleed square fill already reads as a solid
  // bezel disc with no extra work. The inner face needs an explicit circle
  // though - an inset rectangle would just show sharp corners inside the
  // round clip, not a smaller circle.
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  graphics_context_set_fill_color(ctx, s_discrete_bg_color);
  GPoint center = grect_center_point(&bounds);
#if defined(PBL_PLATFORM_GABBRO)
  // 6px read as a hairline on gabbro's larger screen in the emulator - 8px
  // keeps the bezel visually proportional to Chalk's.
  int16_t radius = (bounds.size.w / 2) - 8;
#else
  int16_t radius = (bounds.size.w / 2) - 6;
#endif
  graphics_fill_circle(ctx, center, radius);
#else
  // Perfectly square outer fill, flush to the true screen edge with zero
  // corner radius - any positive radius here leaves a small gap at the
  // real corners showing the window background through, since a rounded
  // rect's corner-cut area falls entirely outside bounds' true corner
  // pixels. The physical screen's own rounded bezel/glass already softens
  // square corners on real hardware; no software-side rounding is needed
  // for the outer fill. Border thickness matches the 8px device inset the
  // design spec calls for on both new faces.
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  GRect inner = GRect(bounds.origin.x + 8, bounds.origin.y + 8,
                       bounds.size.w - 16, bounds.size.h - 16);
  graphics_context_set_fill_color(ctx, s_discrete_bg_color);
  graphics_fill_rect(ctx, inner, 13, GCornersAll);
#endif
}

#if !defined(PBL_ROUND)
static void day_row_update_proc(Layer *layer, GContext *ctx) {
  // Draws all 7 weekday letters in one layer instead of 7 separate
  // TextLayers - same visual result, far fewer allocated objects. Reused by
  // 1d on rectangular platforms only (1b has no day row; Chalk drops it on
  // both faces for lack of vertical room).
  GRect bounds = layer_get_bounds(layer);
  int usable = bounds.size.w - 16;
  int day_width = usable / 7;
  int start_x = (bounds.size.w - usable) / 2;
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);

  for (int i = 0; i < 7; i++) {
    GRect cell = GRect(start_x + i * day_width, 0, day_width, bounds.size.h);
    graphics_context_set_text_color(ctx, (i == s_current_wday) ? s_discrete_text_color : s_discrete_muted_color);
    graphics_draw_text(ctx, WEEKDAY_LETTERS[i], font, cell,
                        GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
}
#endif

static void status_row_update_proc(Layer *layer, GContext *ctx) {
  // "BT" label (always muted - the dot alone carries the connection state)
  // + a small status dot (connecting=blinking muted ring, connected=muted
  // disc, disconnected=red disc, never the active pink) + right-aligned
  // battery percentage. One layer instead of separate TextLayers plus a
  // dot element, positioned differently per face/platform by
  // build_analog_face/build_chrono_face but drawn identically here.
  GRect bounds = layer_get_bounds(layer);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);

  GRect bt_rect = GRect(0, 0, 40, bounds.size.h);
  graphics_context_set_text_color(ctx, s_discrete_muted_color);
  graphics_draw_text(ctx, "BT", font, bt_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);

  // Dot offset from "BT" with a bit of breathing room (was flush against
  // the label at x=18, looked unpolished).
  GPoint dot_center = GPoint(26, bounds.size.h / 2);
  if (s_bt_state == BT_STATE_CONNECTING) {
    if (s_bt_blink_on) {
      graphics_context_set_stroke_color(ctx, s_discrete_muted_color);
      graphics_context_set_stroke_width(ctx, 2);
      // graphics_draw_arc() full-sweep instead of graphics_draw_circle() -
      // see the sub-dial ring comment in chrono_subdial_update_proc for why.
      GRect dot_rect = GRect((int16_t)(dot_center.x - 5), (int16_t)(dot_center.y - 5), 10, 10);
      graphics_draw_arc(ctx, dot_rect, GOvalScaleModeFitCircle, 0, 2 * TRIG_MAX_ANGLE);
    }
  } else {
    graphics_context_set_fill_color(ctx, s_bt_state == BT_STATE_CONNECTED ? s_discrete_muted_color : GColorRed);
    graphics_fill_circle(ctx, dot_center, 5);
  }

  static char battery_buf[8];
  BatteryChargeState battery = battery_state_service_peek();
  snprintf(battery_buf, sizeof(battery_buf), "%d%%", battery.charge_percent);
  GRect batt_rect = GRect(bounds.size.w - 50, 0, 50, bounds.size.h);
  graphics_context_set_text_color(ctx, s_discrete_muted_color);
  graphics_draw_text(ctx, battery_buf, font, batt_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
}

// --- Face 1b: Analog dial ---

static void analog_hands_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  GPoint center = grect_center_point(&bounds);
  int16_t tick_radius = bounds.size.w / 2; // the layer is sized to exactly 2*tick_radius

#if defined(PBL_PLATFORM_GABBRO)
  int16_t quarter_w = 5, quarter_len = 14;
  int16_t hour_tick_w = 3, hour_tick_len = 8;
  int16_t hour_hand_w = 8, hour_hand_len = 49;
  int16_t minute_hand_w = 8, minute_hand_len = 69;
  int16_t level_hand_w = 5, level_hand_len = 74;
  int16_t gmt_w = 3, gmt_head = 12;
  int16_t cap_radius = 5;
#elif defined(PBL_ROUND)
  int16_t quarter_w = 4, quarter_len = 10;
  int16_t hour_tick_w = 2, hour_tick_len = 6;
  int16_t hour_hand_w = 7, hour_hand_len = 36;
  int16_t minute_hand_w = 7, minute_hand_len = 51;
  int16_t level_hand_w = 4, level_hand_len = 55;
  int16_t gmt_w = 2, gmt_head = 8;
  int16_t cap_radius = 4;
#else
  int32_t k = cached_layout_scale_permille();
  int16_t quarter_w = emery_px(4, k), quarter_len = emery_px(11, k);
  int16_t hour_tick_w = emery_px(2, k), hour_tick_len = emery_px(7, k);
  int16_t hour_hand_w = emery_px(7, k), hour_hand_len = emery_px(39, k);
  int16_t minute_hand_w = emery_px(7, k), minute_hand_len = emery_px(55, k);
  int16_t level_hand_w = emery_px(4, k), level_hand_len = emery_px(60, k);
  int16_t gmt_w = emery_px(3, k), gmt_head = emery_px(10, k);
  int16_t cap_radius = emery_px(4, k);
#endif

  // Quarter ticks (0/90/180/270deg) in text; the other 8 hour ticks in muted.
  // q==2 (180deg) is straight down - 6 o'clock, per this function's own
  // "0 = up, clockwise" angle convention (angle_for_fraction(2,4) = 180deg).
  // That's the one quarter tick replaced with the pattern glyph below.
  for (int q = 0; q < 4; q++) {
    if (q == 2) {
      // Shifted up a few px from the tick's own radial position - centering
      // exactly on it put the glyph's lowest stroke pixels right on the
      // hands_layer's own clipping edge (bottom-cut on real hardware).
      int16_t clip_margin = 3;
      GPoint glyph_mid = { center.x, (int16_t)(center.y + tick_radius - quarter_len / 2 - clip_margin) };
      int16_t glyph_w = (int16_t)(quarter_len * 2);
      int16_t glyph_h = quarter_len;
      GRect glyph_frame = GRect((int16_t)(glyph_mid.x - glyph_w / 2), (int16_t)(glyph_mid.y - glyph_h / 2),
                                 glyph_w, glyph_h);
      draw_pattern_glyph(ctx, glyph_frame, s_discrete_text_color, s_pattern, 2);
      continue;
    }
    draw_rotated_rect(ctx, center, angle_for_fraction(q, 4), quarter_w,
                       tick_radius - quarter_len, quarter_len, s_discrete_text_color);
  }
  for (int hr = 0; hr < 12; hr++) {
    if (hr % 3 == 0) {
      continue; // already drawn as a quarter tick above
    }
    draw_rotated_rect(ctx, center, angle_for_fraction(hr, 12), hour_tick_w,
                       tick_radius - hour_tick_len, hour_tick_len, s_discrete_muted_color);
  }

  time_t now = time(NULL);
  struct tm *t = localtime(&now);
  int hour12 = t->tm_hour % 12;
  int32_t hour_angle = angle_for_fraction(hour12 * 60 + t->tm_min, 12 * 60);
  int32_t minute_angle = angle_for_fraction(t->tm_min, 60);
  draw_rotated_rect(ctx, center, hour_angle, hour_hand_w, 0, hour_hand_len, s_discrete_text_color);

  // GMT hand (two-motor toys only): motor 2's level, styled like the
  // second-time-zone hand on a travel watch - thin shaft, arrow tip reaching
  // the tick ring. While idle it shows the second time zone from settings
  // (UTC by default), the same way the level hand falls back to real
  // seconds, so at rest the face is a genuine dual-time watch. Drawn
  // between the hour and minute hands, as on a real GMT watch.
  if (is_dual()) {
    int32_t gmt_angle;
    if (s_idle) {
      // time() is UTC on SDK 3+; the phone sends the zone's offset. Done by
      // hand (no gmtime) to stay off libc time conversions entirely.
      int32_t zone_secs = (int32_t)((time(NULL) + (time_t)s_tz_offset_minutes * 60) % 86400);
      if (zone_secs < 0) {
        zone_secs += 86400;
      }
      gmt_angle = s_gmt_24h ? angle_for_fraction(zone_secs, 86400)
                            : angle_for_fraction(zone_secs % 43200, 43200);
    } else {
      gmt_angle = angle_for_fraction(s_level_b, 20);
    }
    bool gmt_lit = s_active && s_focus != FOCUS_A;
    GColor gmt_color = gmt_lit ? s_discrete_active_color : s_discrete_muted_color;
    int16_t shaft_w = gmt_w;
#if !defined(PBL_COLOR)
    // No colour to show focus on 1-bit screens: the focused hand gets thicker.
    if (s_focus == FOCUS_B) {
      shaft_w = (int16_t)(gmt_w + 1);
    }
    gmt_color = s_discrete_text_color;
#endif
    int16_t reach = (int16_t)(tick_radius - 2);
    int16_t shaft_len = (int16_t)(reach - gmt_head);
    // 1px outline in the face colour keeps it readable where it crosses the hour hand.
    draw_rotated_rect(ctx, center, gmt_angle, (int16_t)(shaft_w + 2), 0, shaft_len, s_discrete_bg_color);
    draw_rotated_rect(ctx, center, gmt_angle, shaft_w, 0, shaft_len, gmt_color);
    static GPoint s_head_points[3];
    static GPath *s_head_path = NULL;
    if (!s_head_path) {
      GPathInfo info = { .num_points = 3, .points = s_head_points };
      s_head_path = gpath_create(&info);
    }
    int32_t sn = sin_lookup(gmt_angle);
    int32_t cs = cos_lookup(gmt_angle);
    int16_t half = (int16_t)(gmt_head / 2);
    GPoint tip = { (int16_t)(center.x + (sn * reach) / TRIG_MAX_RATIO),
                   (int16_t)(center.y - (cs * reach) / TRIG_MAX_RATIO) };
    GPoint base = { (int16_t)(center.x + (sn * shaft_len) / TRIG_MAX_RATIO),
                    (int16_t)(center.y - (cs * shaft_len) / TRIG_MAX_RATIO) };
    s_head_points[0] = tip;
    s_head_points[1] = GPoint((int16_t)(base.x + (cs * half) / TRIG_MAX_RATIO),
                              (int16_t)(base.y + (sn * half) / TRIG_MAX_RATIO));
    s_head_points[2] = GPoint((int16_t)(base.x - (cs * half) / TRIG_MAX_RATIO),
                              (int16_t)(base.y - (sn * half) / TRIG_MAX_RATIO));
    graphics_context_set_fill_color(ctx, gmt_color);
    gpath_draw_filled(ctx, s_head_path);
  }

  draw_rotated_rect(ctx, center, minute_angle, minute_hand_w, 0, minute_hand_len, s_discrete_text_color);

  // Rounded tips: a filled circle at each hand's far end, same radius as its
  // own half-width, so the hand reads as a stadium/capsule shape instead of
  // a hard-cut rectangle. Level hand is excluded - it keeps a flat tip, same
  // as before, since its length (not just position) already carries meaning
  // while idle (a sweeping second hand shouldn't visually change shape).
  GPoint hour_tip = {
    .x = (int16_t)(center.x + (sin_lookup(hour_angle) * hour_hand_len) / TRIG_MAX_RATIO),
    .y = (int16_t)(center.y - (cos_lookup(hour_angle) * hour_hand_len) / TRIG_MAX_RATIO),
  };
  GPoint minute_tip = {
    .x = (int16_t)(center.x + (sin_lookup(minute_angle) * minute_hand_len) / TRIG_MAX_RATIO),
    .y = (int16_t)(center.y - (cos_lookup(minute_angle) * minute_hand_len) / TRIG_MAX_RATIO),
  };
  graphics_context_set_fill_color(ctx, s_discrete_text_color);
  graphics_fill_circle(ctx, hour_tip, hour_hand_w / 2);
  graphics_fill_circle(ctx, minute_tip, minute_hand_w / 2);

  // Level hand: while idle it reverts to true elapsed seconds (an ordinary
  // running second hand); the instant a button is pressed (s_idle clears)
  // it snaps to the vibration-level position instead. Color always reflects
  // vibration state regardless of idle - only position is disguised.
  int32_t level_angle = s_idle
    ? angle_for_fraction(t->tm_sec, 60)
    : angle_for_fraction(s_intensity, 20); // level*18deg == level/20 of a full turn
  bool level_lit = s_active && (!is_dual() || s_focus != FOCUS_B);
  GColor level_color = level_lit ? s_discrete_active_color : s_discrete_muted_color;
  draw_rotated_rect(ctx, center, level_angle, level_hand_w, 0, level_hand_len, level_color);

  graphics_context_set_fill_color(ctx, s_discrete_text_color);
  graphics_fill_circle(ctx, center, cap_radius);
}

// --- Face 1d: Chrono sub-dial ---

// One chronograph sub-dial showing `level`. `lit` is whether this dial's
// motor is in focus (always true for a single-motor toy).
static void draw_subdial(Layer *layer, GContext *ctx, int level, bool lit) {
  GRect bounds = layer_get_bounds(layer);
  GPoint center = grect_center_point(&bounds);
  int16_t ring_radius = bounds.size.w / 2;

#if defined(PBL_PLATFORM_GABBRO)
  int16_t tick_w = 3, tick_len = 7;
  int16_t tick_radius = 28;
  int16_t needle_w = 7, needle_len = 27;
  int16_t cap_radius = 4;
  uint8_t ring_stroke = 3;
#elif defined(PBL_ROUND)
  int16_t tick_w = 2, tick_len = 5;
  int16_t tick_radius = 20;
  int16_t needle_w = 5, needle_len = 19;
  int16_t cap_radius = 3;
  uint8_t ring_stroke = 2;
#else
  int32_t k = cached_layout_scale_permille();
  int16_t tick_w = emery_px(2, k), tick_len = emery_px(5, k);
  int16_t tick_radius = emery_px(21, k);
  int16_t needle_w = emery_px(5, k), needle_len = emery_px(20, k);
  int16_t cap_radius = emery_px(3, k);
  uint8_t ring_stroke = 2;
#endif

  // Ring: muted whenever not vibrating (paused, at any level), active while
  // vibrating - matches the spec's "muted when paused/level0" (both cases
  // read the same on the ring, unlike the needle which distinguishes them).
  bool active_here = s_active && lit;
  GColor ring_color = active_here ? s_discrete_active_color : s_discrete_muted_color;
  GColor needle_color = active_here
    ? s_discrete_active_color
    : (level == 0 ? s_discrete_muted_color : s_discrete_text_color);
  GColor cap_color = (level == 0) ? s_discrete_muted_color : s_discrete_text_color;
#if !defined(PBL_COLOR)
  // 1-bit screens: show focus with a heavier ring instead of colour.
  if (is_dual() && lit && s_focus != FOCUS_BOTH) {
    ring_stroke = (uint8_t)(ring_stroke + 1);
  }
#endif

  graphics_context_set_stroke_color(ctx, ring_color);
  graphics_context_set_stroke_width(ctx, ring_stroke);
  // graphics_draw_circle() uses an older midpoint-circle algorithm that can
  // render flattened/straight-line artifacts on the left and right edges
  // on real hardware at certain radii (confirmed on a real Pebble Time 2 -
  // never showed up in the emulator, which apparently rasterizes circles
  // more precisely). graphics_draw_arc() swept a full 360 degrees uses a
  // different, more robust rendering path and is the modern recommended
  // way to draw a full circle outline.
  GRect ring_rect = GRect((int16_t)(center.x - ring_radius), (int16_t)(center.y - ring_radius),
                           (int16_t)(ring_radius * 2), (int16_t)(ring_radius * 2));
  graphics_draw_arc(ctx, ring_rect, GOvalScaleModeFitCircle, 0, 2 * TRIG_MAX_ANGLE);

  for (int q = 0; q < 4; q++) {
    draw_rotated_rect(ctx, center, angle_for_fraction(q, 4), tick_w,
                       tick_radius - tick_len, tick_len, s_discrete_muted_color);
  }

  // Needle always shows vibration level - no idle-revert here (unlike 1b's
  // hand): Digital's main clock always shows real HH:MM:SS now, so the
  // sub-dial doesn't need to also pretend to be an ordinary chronograph at
  // rest.
  int32_t needle_angle = angle_for_fraction(level, 20);
  draw_rotated_rect(ctx, center, needle_angle, needle_w, 0, needle_len, needle_color);

  graphics_context_set_fill_color(ctx, cap_color);
  graphics_fill_circle(ctx, center, cap_radius);
}

// Motor 1 (or the only motor) - the left dial when there are two.
static void chrono_subdial_update_proc(Layer *layer, GContext *ctx) {
  draw_subdial(layer, ctx, s_intensity, !is_dual() || s_focus != FOCUS_B);
}

// Motor 2 - the right dial, two-motor toys only.
static void chrono_subdial_b_update_proc(Layer *layer, GContext *ctx) {
  draw_subdial(layer, ctx, s_level_b, s_focus != FOCUS_A);
}

// Shared between drawing and touch hit-testing (handle_pattern_long_press)
// so the two can never drift apart - "the column you can press" and "the
// column that's drawn there" are computed by the same formula.
static int16_t pattern_register_col_x(int16_t bounds_w, int16_t col_w, int index) {
  int count = available_pattern_count();
  return (int16_t)(((int32_t)(bounds_w - col_w) * index) / (count - 1));
}

#if !defined(PBL_ROUND)
static void pattern_register_update_proc(Layer *layer, GContext *ctx) {
  // Three columns (Steady/Pulse/Wave as I/II/III), space-between, reading
  // as a chrono totalizer. Only the currently selected pattern gets a
  // marker triangle + bold numeral + long underline; at level 0 nothing is
  // marked (all three muted, no triangle), per spec.
  GRect bounds = layer_get_bounds(layer);
  int32_t k = cached_layout_scale_permille();
  int16_t col_w = emery_px(26, k);
  int16_t tri_w = emery_px(7, k), tri_h = emery_px(4, k);
  int16_t underline_sel_w = emery_px(14, k), underline_sel_h = emery_px(2, k);
  int16_t underline_unsel_w = emery_px(8, k), underline_unsel_h = emery_px(1, k);
  int16_t gap = emery_px(2, k);
  int16_t glyph_h = emery_px(10, k);

  bool any_selected = s_intensity > 0 || (is_dual() && s_level_b > 0);

  for (int i = 0; i < available_pattern_count(); i++) {
    bool selected = any_selected && (i == s_pattern);
    GColor color = selected ? s_discrete_text_color : s_discrete_muted_color;
    int16_t col_x = pattern_register_col_x(bounds.size.w, col_w, i);
    int16_t y = 0;

    if (selected) {
      GPoint tri_pts[3] = {
        { (int16_t)(col_x + col_w / 2 - tri_w / 2), y },
        { (int16_t)(col_x + col_w / 2 + tri_w / 2), y },
        { (int16_t)(col_x + col_w / 2), (int16_t)(y + tri_h) },
      };
      GPathInfo tri_info = { .num_points = 3, .points = tri_pts };
      GPath *tri = gpath_create(&tri_info);
      graphics_context_set_fill_color(ctx, s_discrete_text_color);
      gpath_draw_filled(ctx, tri);
      gpath_destroy(tri);
      y = (int16_t)(y + tri_h + gap);
    }

    GRect glyph_frame = GRect(col_x, y, col_w, glyph_h);
    draw_pattern_glyph(ctx, glyph_frame, color, i, selected ? 2 : 1);

    int16_t underline_w = selected ? underline_sel_w : underline_unsel_w;
    int16_t underline_h = selected ? underline_sel_h : underline_unsel_h;
    GRect underline = GRect((int16_t)(col_x + (col_w - underline_w) / 2),
                             (int16_t)(bounds.size.h - underline_h), underline_w, underline_h);
    graphics_context_set_fill_color(ctx, color);
    graphics_fill_rect(ctx, underline, 0, GCornerNone);
  }
}
#endif

static void bt_blink_handler(void *data) {
  s_bt_blink_on = !s_bt_blink_on;
  if (s_status_row_layer) {
    layer_mark_dirty(s_status_row_layer);
  }
  s_bt_blink_timer = app_timer_register(BT_BLINK_INTERVAL_MS, bt_blink_handler, NULL);
}

static void stop_bt_blink(void) {
  if (s_bt_blink_timer) {
    app_timer_cancel(s_bt_blink_timer);
    s_bt_blink_timer = NULL;
  }
}

static void start_bt_blink_if_connecting(void) {
  // Only meaningful while the status row actually exists - no timer churn
  // while Basic mode is active.
  if (s_bt_state == BT_STATE_CONNECTING && s_status_row_layer && !s_bt_blink_timer) {
    s_bt_blink_on = true;
    s_bt_blink_timer = app_timer_register(BT_BLINK_INTERVAL_MS, bt_blink_handler, NULL);
  }
}

static void update_toy_connection_glyph(void) {
  if (s_status_row_layer) {
    layer_mark_dirty(s_status_row_layer);
  }
}

static void toy_display_timeout_handler(void *data) {
  s_toy_display_timer = NULL;
  if (s_date_layer) {
    text_layer_set_text(s_date_layer, s_date_text);
  }
  if (s_tip_layer) {
    text_layer_set_text(s_tip_layer, current_tip_text());
  }
}

static void show_text_briefly(const char *text) {
  // Discrete mode has no dedicated toy-reveal element in the new layouts
  // (the design spec's mockups don't include one) - reuses the date layer
  // for the same brief-reveal-then-restore behavior the original face had.
  if (s_date_layer) {
    text_layer_set_text(s_date_layer, text);
  }
  if (s_tip_layer) {
    text_layer_set_text(s_tip_layer, text);
  }
  if (s_toy_display_timer) {
    app_timer_cancel(s_toy_display_timer);
  }
  s_toy_display_timer = app_timer_register(5000, toy_display_timeout_handler, NULL);
  update_basic_toy_row();
}

static void show_toy_name_briefly(void) {
  show_text_briefly(s_toy_name);
}

// Brief reveal after a focus change: "Dolce 2", or the custom label alone.
static void show_focus_briefly(void) {
  if (s_focus == FOCUS_BOTH) {
    snprintf(s_reveal_text, sizeof(s_reveal_text), "%s", s_toy_name);
  } else {
    const char *custom = (s_focus == FOCUS_B) ? s_label_b : s_label_a;
    if (custom[0]) {
      snprintf(s_reveal_text, sizeof(s_reveal_text), "%s", custom);
    } else {
      snprintf(s_reveal_text, sizeof(s_reveal_text), "%s %d", s_toy_name, s_focus == FOCUS_B ? 2 : 1);
    }
  }
  show_text_briefly(s_reveal_text);
}

// --- Basic UI drawing ---

// Two-motor readout for Basic: a figure, a level bar and a label per motor.
// The focused motor gets the large figure and a solid accent bar; the other
// stays readable but smaller and muted. On Both, the two figures are the
// same size with a link mark between them. One layer for the whole pair
// (not 6 TextLayers) to keep memory down on the original Pebble.
static void pair_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  bool narrow = bounds.size.w < 150;
  GFont big = fonts_get_system_font(narrow ? FONT_KEY_LECO_32_BOLD_NUMBERS : FONT_KEY_LECO_36_BOLD_NUMBERS);
  GFont small = fonts_get_system_font(narrow ? FONT_KEY_LECO_20_BOLD_NUMBERS : FONT_KEY_LECO_26_BOLD_NUMBERS_AM_PM);
  GFont label_font = fonts_get_system_font(FONT_KEY_GOTHIC_14);
  GColor muted = blend_colors(s_basic_bg_color, s_basic_text_color);
  int16_t col_w = (int16_t)(bounds.size.w / 2);
  int16_t num_h = narrow ? 34 : 40;
  int16_t bar_y = (int16_t)(num_h + 2);
  int16_t bar_w = (int16_t)(col_w - (narrow ? 14 : 24));

  for (int m = 0; m < 2; m++) {
    int motor = (m == 0) ? FOCUS_A : FOCUS_B;
    int level = (m == 0) ? s_intensity : s_level_b;
    bool on = (s_focus == FOCUS_BOTH) || (s_focus == motor);
    int16_t x = (int16_t)(m * col_w);

    char num[4];
    snprintf(num, sizeof(num), "%d", level);
    GFont font = on ? big : small;
    GSize size = graphics_text_layout_get_content_size(num, font, GRect(x, 0, col_w, num_h),
                                                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter);
    int16_t text_y = (int16_t)(num_h - size.h - 2);
    GRect num_rect = GRect(x, text_y, col_w, size.h + 4);
#if !defined(PBL_COLOR)
    if (on && s_focus != FOCUS_BOTH) {
      // 1-bit screens: focus is an inverted box rather than a colour.
      graphics_context_set_fill_color(ctx, s_basic_text_color);
      graphics_fill_rect(ctx, GRect((int16_t)(x + (col_w - size.w) / 2 - 5), (int16_t)(text_y + 2),
                                    (int16_t)(size.w + 10), (int16_t)(size.h + 2)), 4, GCornersAll);
      graphics_context_set_text_color(ctx, s_basic_bg_color);
    } else {
      graphics_context_set_text_color(ctx, on ? s_basic_text_color : muted);
    }
#else
    graphics_context_set_text_color(ctx, on ? s_basic_text_color : muted);
#endif
    graphics_draw_text(ctx, num, font, num_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

    int16_t bx = (int16_t)(x + (col_w - bar_w) / 2);
    int16_t bh = on ? 4 : 2;
    graphics_context_set_fill_color(ctx, muted);
    graphics_fill_rect(ctx, GRect(bx, (int16_t)(bar_y + bh / 2), bar_w, 1), 0, GCornerNone);
    int16_t fill_w = (int16_t)((bar_w * level) / MAX_INTENSITY);
    if (fill_w > 0) {
      graphics_context_set_fill_color(ctx, on ? s_basic_accent_color : muted);
      graphics_fill_rect(ctx, GRect(bx, bar_y, fill_w, bh), 1, GCornersAll);
    }

    char label[16];
    motor_label(motor, label, sizeof(label));
    graphics_context_set_text_color(ctx, on ? s_basic_text_color : muted);
    graphics_draw_text(ctx, label, label_font, GRect(x, (int16_t)(bar_y + 4), col_w, 18),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }

  if (s_focus == FOCUS_BOTH) {
    // Link mark: two interlocking rounded links between the figures.
    int16_t cx = col_w;
    int16_t cy = (int16_t)(num_h / 2 + 2);
    graphics_context_set_stroke_color(ctx, s_basic_accent_color);
    graphics_context_set_stroke_width(ctx, 2);
    graphics_draw_round_rect(ctx, GRect((int16_t)(cx - 9), (int16_t)(cy - 4), 11, 8), 4);
    graphics_draw_round_rect(ctx, GRect((int16_t)(cx - 2), (int16_t)(cy - 4), 11, 8), 4);
  }
}

static void pattern_glyph_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  draw_pattern_glyph(ctx, bounds, s_basic_pattern_color, s_pattern, 2);
}

static void button_bar_update_proc(Layer *layer, GContext *ctx) {
  // Vector-drawn stand-in for an ActionBarLayer: up/down chevrons and a
  // pause/play glyph, drawn with GPath/rect fills instead of loading PNG
  // resources into GBitmaps. No bitmaps, no ActionBarLayer object.
  GRect bounds = layer_get_bounds(layer);
  int w = bounds.size.w;
  int h = bounds.size.h;

  graphics_context_set_fill_color(ctx, s_basic_accent_color);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  graphics_context_set_fill_color(ctx, GColorWhite);

#if defined(PBL_ROUND)
  // A vertical strip on the right gets clipped near the top/bottom on a
  // round screen, so this becomes a horizontal row along the bottom
  // instead: up chevron, pause/play, down chevron, left to right.
  int cy = h / 2;
  int up_cx = w / 6;
  int down_cx = w - w / 6;
  int mid_cx = w / 2;

  GPoint up_pts[3] = { { up_cx - 6, cy + 5 }, { up_cx + 6, cy + 5 }, { up_cx, cy - 6 } };
  GPathInfo up_info = { .num_points = 3, .points = up_pts };
  GPath *up_path = gpath_create(&up_info);
  gpath_draw_filled(ctx, up_path);
  gpath_destroy(up_path);

  GPoint down_pts[3] = { { down_cx - 6, cy - 5 }, { down_cx + 6, cy - 5 }, { down_cx, cy + 6 } };
  GPathInfo down_info = { .num_points = 3, .points = down_pts };
  GPath *down_path = gpath_create(&down_info);
  gpath_draw_filled(ctx, down_path);
  gpath_destroy(down_path);

  if (s_active) {
    graphics_fill_rect(ctx, GRect(mid_cx - 7, cy - 6, 4, 12), 0, GCornerNone);
    graphics_fill_rect(ctx, GRect(mid_cx + 3, cy - 6, 4, 12), 0, GCornerNone);
  } else {
    GPoint play_pts[3] = { { mid_cx - 6, cy - 7 }, { mid_cx - 6, cy + 7 }, { mid_cx + 7, cy } };
    GPathInfo play_info = { .num_points = 3, .points = play_pts };
    GPath *play_path = gpath_create(&play_info);
    gpath_draw_filled(ctx, play_path);
    gpath_destroy(play_path);
  }
#else
  int cx = w / 2;
  int up_cy = h / 6;
  int down_cy = h - h / 6;
  int mid_cy = h / 2;

  GPoint up_pts[3] = { { cx, up_cy - 6 }, { cx - 7, up_cy + 5 }, { cx + 7, up_cy + 5 } };
  GPathInfo up_info = { .num_points = 3, .points = up_pts };
  GPath *up_path = gpath_create(&up_info);
  gpath_draw_filled(ctx, up_path);
  gpath_destroy(up_path);

  GPoint down_pts[3] = { { cx, down_cy + 6 }, { cx - 7, down_cy - 5 }, { cx + 7, down_cy - 5 } };
  GPathInfo down_info = { .num_points = 3, .points = down_pts };
  GPath *down_path = gpath_create(&down_info);
  gpath_draw_filled(ctx, down_path);
  gpath_destroy(down_path);

  if (s_active) {
    // Pause glyph: two bars.
    graphics_fill_rect(ctx, GRect(cx - 6, mid_cy - 7, 4, 14), 0, GCornerNone);
    graphics_fill_rect(ctx, GRect(cx + 2, mid_cy - 7, 4, 14), 0, GCornerNone);
  } else {
    // Play glyph: a right-pointing triangle.
    GPoint play_pts[3] = { { cx - 5, mid_cy - 7 }, { cx - 5, mid_cy + 7 }, { cx + 7, mid_cy } };
    GPathInfo play_info = { .num_points = 3, .points = play_pts };
    GPath *play_path = gpath_create(&play_info);
    gpath_draw_filled(ctx, play_path);
    gpath_destroy(play_path);
  }
#endif
}

static void apply_basic_colors(void) {
  recompute_basic_pattern_color();
  if (s_ui_style == UI_STYLE_BASIC) {
    window_set_background_color(s_window, s_basic_bg_color);
  }
  if (!s_intensity_layer) {
    return; // Basic UI isn't currently built - just persisted for next time.
  }
  text_layer_set_text_color(s_intensity_layer, s_basic_text_color);
  text_layer_set_text_color(s_status_layer, s_basic_text_color);
  text_layer_set_text_color(s_tip_layer, s_basic_pattern_color);
  text_layer_set_text_color(s_basic_toy_layer, s_basic_text_color);
  layer_mark_dirty(s_pattern_layer); // reads s_basic_pattern_color itself on redraw
  layer_mark_dirty(s_pair_layer);
  layer_mark_dirty(s_button_bar_layer);
}

static void apply_discrete_colors(void) {
  recompute_discrete_muted();
  if (s_ui_style == UI_STYLE_DISCRETE) {
    window_set_background_color(s_window, s_discrete_bg_color);
  }
  if (!s_discrete_container) {
    return; // Discrete UI isn't currently built - just persisted for next time.
  }
  layer_mark_dirty(s_frame_layer);
  if (s_day_row_layer) {
    layer_mark_dirty(s_day_row_layer);
  }
  if (s_status_row_layer) {
    layer_mark_dirty(s_status_row_layer);
  }
  if (s_hands_layer) {
    layer_mark_dirty(s_hands_layer);
  }
  if (s_subdial_layer) {
    layer_mark_dirty(s_subdial_layer);
  }
  if (s_register_layer) {
    layer_mark_dirty(s_register_layer);
  }
  if (s_date_layer) {
    text_layer_set_text_color(s_date_layer, s_discrete_muted_color);
  }
  if (s_time_layer) {
    text_layer_set_text_color(s_time_layer, s_discrete_text_color);
  }
}

static void update_basic_display(void) {
  if (!s_intensity_layer) {
    return;
  }
  static char intensity_buf[16];
  snprintf(intensity_buf, sizeof(intensity_buf), "%d", s_intensity);
  text_layer_set_text(s_intensity_layer, intensity_buf);
  if (s_pair_layer) {
    // Only one of the two readouts shows: the pair for a two-motor toy (and
    // never while a swipe is hiding the readouts - see set_basic_readouts_hidden).
    bool readouts_hidden = layer_get_hidden(text_layer_get_layer(s_status_layer));
    layer_set_hidden(text_layer_get_layer(s_intensity_layer), readouts_hidden || is_dual());
    layer_set_hidden(s_pair_layer, readouts_hidden || !is_dual());
    layer_mark_dirty(s_pair_layer);
  }
  text_layer_set_text(s_status_layer, s_active ? "VIBRATING" : "PAUSED");
  layer_mark_dirty(s_pattern_layer);
  layer_mark_dirty(s_button_bar_layer);
}

static void update_basic_toy_row(void) {
  if (!s_basic_toy_layer) {
    return;
  }
  int pct;
  if (s_battery_source == BATTERY_SOURCE_TOY) {
    pct = s_toy_battery;
  } else {
    BatteryChargeState battery = battery_state_service_peek();
    pct = battery.charge_percent;
  }
  static char row_buf[40];
  if (pct >= 0) {
    snprintf(row_buf, sizeof(row_buf), "%s - %d%%", s_toy_name, pct);
  } else {
    snprintf(row_buf, sizeof(row_buf), "%s - --", s_toy_name);
  }
  text_layer_set_text(s_basic_toy_layer, row_buf);
}

static void update_discrete_display(void) {
  // Level/pattern/active-state changes redraw immediately from here - no
  // timer needed, since idle-vs-active is the only thing that ever needs a
  // per-second refresh (handled by apply_idle_state's SECOND_UNIT ticking).
  if (!s_discrete_container) {
    return;
  }
  if (s_discrete_face == DISCRETE_FACE_ANALOG) {
    if (s_hands_layer) {
      layer_mark_dirty(s_hands_layer);
    }
  } else {
    if (s_subdial_layer) {
      layer_mark_dirty(s_subdial_layer);
    }
    if (s_subdial_b_layer) {
      layer_mark_dirty(s_subdial_b_layer);
    }
    if (s_register_layer) {
      layer_mark_dirty(s_register_layer);
    }
  }
}

static void update_display(void) {
  update_basic_display();
  update_discrete_display();
}

static void update_time_display(struct tm *tick_time) {
  s_current_wday = tick_time->tm_wday;
  if (s_day_row_layer) {
    layer_mark_dirty(s_day_row_layer);
  }

  if (!s_discrete_container) {
    return;
  }

  // Round (Chalk/Gabbro) Analog has no room for anything but the date - the
  // face is small and a walking/heart icon crowded next to the hands looked
  // bad. Rect Analog has the room (see build_analog_face's aperture) and
  // Digital always did, so both of those honor the full secondary_display
  // setting (date/steps/heart-rate) the same way.
#if defined(PBL_ROUND)
  bool secondary_allowed = (s_discrete_face == DISCRETE_FACE_CHRONO);
#else
  bool secondary_allowed = true;
#endif
  bool show_steps = secondary_allowed && (s_secondary_display == SECONDARY_DISPLAY_STEPS);
  bool show_hr = secondary_allowed && (s_secondary_display == SECONDARY_DISPLAY_HR);

  static char date_buf[24];
  if (show_steps) {
    // Diagnostic: distinguish "genuinely zero steps" from "can't read
    // steps at all" (no permission granted, unsupported, or no samples
    // yet) instead of silently showing 0 for all of these - a real
    // hardware test showed 0 even after fixing the sum_today() bug below,
    // and this is the only way to tell which case it actually is.
    time_t now = time(NULL);
    struct tm *today_tm = localtime(&now);
    struct tm start_tm = *today_tm;
    start_tm.tm_hour = 0;
    start_tm.tm_min = 0;
    start_tm.tm_sec = 0;
    time_t start_of_today = mktime(&start_tm);
    HealthServiceAccessibilityMask access =
        health_service_metric_accessible(HealthMetricStepCount, start_of_today, now);
    if (access & HealthServiceAccessibilityMaskNoPermission) {
      snprintf(date_buf, sizeof(date_buf), "\xF0\x9F\x9A\xB6 no-perm");
    } else if (access & HealthServiceAccessibilityMaskNotSupported) {
      snprintf(date_buf, sizeof(date_buf), "\xF0\x9F\x9A\xB6 n/a");
    } else {
      // health_service_peek_current_value() is explicitly documented as
      // NOT applicable to accumulator metrics like HealthMetricStepCount
      // (always returns 0 for them) - that was the original real-hardware
      // bug. sum_today() is the correct call for "today's step count so
      // far". A genuine 0 here (access has neither flag above set) means
      // permission is granted and the metric is supported, but no steps
      // have been recorded yet today.
      HealthValue steps = health_service_sum_today(HealthMetricStepCount);
      // Walking-person Noto emoji (U+1F6B6) ahead of the count - confirmed
      // rendering correctly on real Pebble Time 2 hardware, despite not
      // being an officially-documented third-party capability (Pebble's
      // public FONT_KEY_* system fonts don't list emoji, but the text
      // renderer evidently falls back to an emoji-capable font for
      // unmapped codepoints, the same way notification text does).
      snprintf(date_buf, sizeof(date_buf), "\xF0\x9F\x9A\xB6 %d", (int)steps);
    }
  } else if (show_hr) {
    time_t now = time(NULL);
    HealthServiceAccessibilityMask access =
        health_service_metric_accessible(HealthMetricHeartRateBPM, now - 300, now);
    if (access & HealthServiceAccessibilityMaskNoPermission) {
      snprintf(date_buf, sizeof(date_buf), "\xE2\x9D\xA4 no-perm");
    } else if (access & HealthServiceAccessibilityMaskNotSupported) {
      snprintf(date_buf, sizeof(date_buf), "\xE2\x9D\xA4 n/a");
    } else {
      // Unlike steps (an accumulator metric - see sum_today() above), heart
      // rate is instantaneous, so peek_current_value() is the right call
      // here, not the same bug in reverse.
      HealthValue bpm = health_service_peek_current_value(HealthMetricHeartRateBPM);
      snprintf(date_buf, sizeof(date_buf), "\xE2\x9D\xA4 %d", (int)bpm);
    }
  } else if (s_discrete_face == DISCRETE_FACE_ANALOG) {
    strftime(date_buf, sizeof(date_buf), "%a %d", tick_time);
  } else {
    strftime(date_buf, sizeof(date_buf), "%a %d %b", tick_time);
  }
  strncpy(s_date_text, date_buf, sizeof(s_date_text) - 1);
  s_date_text[sizeof(s_date_text) - 1] = '\0';
  if (s_date_layer && !s_toy_display_timer) { // don't clobber an active toy-name reveal
    text_layer_set_text(s_date_layer, s_date_text);
  }

  if (s_discrete_face == DISCRETE_FACE_CHRONO && s_time_layer) {
    static char time_buf[16];
    const char *time_fmt = clock_is_24h_style() ? "%H:%M:%S" : "%I:%M:%S";
    strftime(time_buf, sizeof(time_buf), time_fmt, tick_time);
    text_layer_set_text(s_time_layer, time_buf);
  }

  // Analog's hand needs a redraw on every tick too, since while idle it
  // sweeps real seconds (and its hour/minute hands always track real time).
  // The Digital sub-dial has no time-based behavior anymore - it only
  // needs a redraw when level/pattern/active change, handled elsewhere.
  if (s_discrete_face == DISCRETE_FACE_ANALOG && s_hands_layer) {
    layer_mark_dirty(s_hands_layer);
  }
}

static void refresh_discrete_time(void) {
  time_t now = time(NULL);
  struct tm *current_time = localtime(&now);
  update_time_display(current_time);
}

static void tick_handler(struct tm *tick_time, TimeUnits units_changed) {
  update_time_display(tick_time);
}

static void apply_idle_state(void) {
  // Basic mode's tip layer no longer reacts to idle state - it always shows
  // TIP_DEFAULT_TEXT (still temporarily overridden by the separate 5s
  // toy-name-reveal timer). Digital always ticks per-second while active
  // (its clock shows real seconds continuously now); Analog only ticks
  // per-second while idle (to sweep its level hand through real seconds).
  tick_timer_service_unsubscribe();
  bool discrete_active = (s_ui_style == UI_STYLE_DISCRETE);
  bool need_seconds = discrete_active && (s_discrete_face == DISCRETE_FACE_CHRONO || s_idle);
  tick_timer_service_subscribe(need_seconds ? SECOND_UNIT : MINUTE_UNIT, tick_handler);
  refresh_discrete_time();
}

static void idle_timeout_handler(void *data) {
  s_idle_timer = NULL;
  s_idle = true;
  apply_idle_state();
}

static void auto_timeout_warning_pulse(void *data) {
  vibes_short_pulse();
  s_timeout_warning_timer = app_timer_register(TIMEOUT_WARNING_PULSE_MS, auto_timeout_warning_pulse, NULL);
}

static void auto_timeout_fire(void *data) {
  s_auto_timeout_timer = NULL;
  if (s_timeout_warning_timer) {
    app_timer_cancel(s_timeout_warning_timer);
    s_timeout_warning_timer = NULL;
  }
  // Force a pause, never a toggle - a stray re-fire must never resume playback.
  s_active = false;
  update_display();
  send_command_msg("pause", s_intensity);
}

// Cancels and, if still active, re-arms both auto-timeout timers from now.
// Called from reset_idle_timer() so every interaction path that already
// signals "the user is present" also pushes the safety timeout back out.
static void arm_auto_timeout_timers(void) {
  if (s_auto_timeout_timer) {
    app_timer_cancel(s_auto_timeout_timer);
    s_auto_timeout_timer = NULL;
  }
  if (s_timeout_warning_timer) {
    app_timer_cancel(s_timeout_warning_timer);
    s_timeout_warning_timer = NULL;
  }
  if (!s_active || s_auto_timeout_minutes <= 0) {
    return; // paused, or the safety timeout is set to Off - nothing to arm
  }
  uint32_t total_ms = (uint32_t)s_auto_timeout_minutes * 60000;
  uint32_t warning_ms = total_ms > TIMEOUT_WARNING_LEAD_MS ? total_ms - TIMEOUT_WARNING_LEAD_MS : 0;
  s_auto_timeout_timer = app_timer_register(total_ms, auto_timeout_fire, NULL);
  s_timeout_warning_timer = app_timer_register(warning_ms, auto_timeout_warning_pulse, NULL);
}

static void reset_idle_timer(void) {
  // Called on every real button press - cancels any pending idle timeout
  // and, if we were already idle, immediately reverts to the vibration-
  // level display before starting a fresh 10s countdown.
  if (s_idle_timer) {
    app_timer_cancel(s_idle_timer);
    s_idle_timer = NULL;
  }
  if (s_idle) {
    s_idle = false;
    apply_idle_state();
  }
  // Only Discrete mode has anything that reacts to idle state anymore -
  // don't bother arming the timer at all while Basic is active.
  if (s_ui_style == UI_STYLE_DISCRETE) {
    s_idle_timer = app_timer_register(IDLE_TIMEOUT_MS, idle_timeout_handler, NULL);
  }
  arm_auto_timeout_timers();
}

// level_a drives motor 1 (or the whole toy), level_b motor 2. A one-motor
// target ignores level_b; it's sent anyway so both phone sides read one
// shape of message.
static void send_command_levels(const char *command, int level_a, int level_b) {
  DictionaryIterator *iter;
  AppMessageResult result = app_message_outbox_begin(&iter);
  if (result != APP_MSG_OK) {
    APP_LOG(APP_LOG_LEVEL_ERROR, "outbox_begin failed: %d", (int)result);
    return;
  }

  dict_write_cstring(iter, MESSAGE_KEY_command, command);
  dict_write_int32(iter, MESSAGE_KEY_intensity, level_a);
  dict_write_int32(iter, MESSAGE_KEY_level_b, level_b);
  dict_write_int32(iter, MESSAGE_KEY_motor_focus, s_focus);
  dict_write_int32(iter, MESSAGE_KEY_pattern, s_pattern);
  dict_write_int32(iter, MESSAGE_KEY_link_mode, s_link_mode);

  result = app_message_outbox_send();
  if (result != APP_MSG_OK) {
    APP_LOG(APP_LOG_LEVEL_ERROR, "outbox_send failed: %d", (int)result);
  }
}

// Sends motor 1 at `intensity` and motor 2 at its own level (or the same
// level when the target has one motor).
static void send_command_msg(const char *command, int intensity) {
  send_command_levels(command, intensity, is_dual() ? s_level_b : intensity);
}

// Sends the current levels as "vibrate" while playing, else "ping" so every
// press still gets a connectivity check.
static void send_current_levels(void) {
  send_command_msg(s_active ? "vibrate" : "ping", s_intensity);
}

// UP/DOWN: moves whichever motor(s) the focus names. On Both, the default
// brings the motors to one level: if they differ, the first UP matches them
// at the higher level and the first DOWN at the lower one (so UP never slows
// a motor and DOWN never speeds one up), and later presses step them
// together. "Keep the gap" moves both by the same step and stops at the ends
// so the difference survives.
static void adjust_levels(int delta) {
  if (!is_dual() || s_focus == FOCUS_A) {
    s_intensity = clamp_level(s_intensity + delta);
  } else if (s_focus == FOCUS_B) {
    s_level_b = clamp_level(s_level_b + delta);
  } else if (s_both_mode == BOTH_MODE_GAP) {
    int hi = s_intensity > s_level_b ? s_intensity : s_level_b;
    int lo = s_intensity < s_level_b ? s_intensity : s_level_b;
    if (delta > 0 && hi + delta > MAX_INTENSITY) {
      delta = MAX_INTENSITY - hi;
    } else if (delta < 0 && lo + delta < 0) {
      delta = -lo;
    }
    s_intensity += delta;
    s_level_b += delta;
  } else if (s_intensity != s_level_b) {
    bool use_a = (delta > 0) == (s_intensity > s_level_b);
    s_intensity = use_a ? s_intensity : s_level_b;
    s_level_b = s_intensity;
  } else {
    s_intensity = clamp_level(s_intensity + delta);
    s_level_b = s_intensity;
  }
}

// The pair of levels a swipe to `value` gives for `target`, worked out from
// the committed levels without changing them (the drag is only committed on
// liftoff).
static void levels_for_swipe(int value, int target, int *a, int *b) {
  if (is_dual() && target == FOCUS_BOTH && s_both_mode == BOTH_MODE_SAME) {
    *a = value;
    *b = value;
    return;
  }
  int saved_a = s_intensity, saved_b = s_level_b, saved_focus = s_focus;
  s_focus = target;
  int base = (is_dual() && target == FOCUS_B) ? s_level_b : s_intensity;
  adjust_levels(value - base);
  *a = s_intensity;
  *b = is_dual() ? s_level_b : s_intensity;
  s_intensity = saved_a;
  s_level_b = saved_b;
  s_focus = saved_focus;
}

static void up_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_hint_card_visible) {
    dismiss_gesture_hint_card();
    return;
  }
  reset_idle_timer();
  adjust_levels(STEP);
  // update_display() -> update_discrete_display() already marks the
  // relevant layer (hands_layer for Analog, subdial/register for Chrono)
  // dirty, which is all a level-only change needs - it reads s_intensity
  // directly on its next redraw. A separate refresh_discrete_time() call
  // used to run right after this on every UP/DOWN press: harmless for
  // Analog's hands_layer (redundantly re-marking it dirty), but for Chrono
  // with the Steps/Heart Rate secondary display it meant a real Health
  // Service query on every single button press, to refresh a date/steps/HR
  // readout that has nothing to do with vibration level and is already
  // kept current by the regular per-second/per-minute tick handler.
  update_display();
  // Only push to the toy live if we're currently active. While paused this
  // just updates the level that resume will use - but we still ping the
  // phone so every button press gets a connectivity check.
  send_current_levels();
}

static void down_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_hint_card_visible) {
    dismiss_gesture_hint_card();
    return;
  }
  reset_idle_timer();
  adjust_levels(-STEP);
  // See up_click_handler's comment - update_display() alone is sufficient
  // for a level-only change.
  update_display();
  send_current_levels();
}

static void select_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_hint_card_visible) {
    dismiss_gesture_hint_card();
    return;
  }
  // Pause/resume at the current intensity - doesn't touch s_intensity.
  s_active = !s_active;
  // Toggle first so reset_idle_timer()'s auto-timeout arming sees the new state.
  reset_idle_timer();
  update_display();
  if (s_active) {
    send_command_msg("vibrate", s_intensity);
  } else {
    send_command_msg("pause", s_intensity);
  }
}

static void select_pattern(int pattern) {
  if (pattern == s_pattern) {
    return; // already selected - no redundant haptic/resend
  }
  reset_idle_timer();
  s_pattern = pattern;
  vibes_enqueue_custom_pattern(HAPTIC_PATTERNS[s_pattern]);
  update_display();
  // If we're actively vibrating, restart the toy on the newly selected
  // pattern right away. If paused, ping instead so this press still gets a
  // connectivity check.
  if (s_active) {
    send_command_msg("vibrate", s_intensity);
  } else {
    send_command_msg("ping", s_intensity);
  }
}

static void cycle_pattern(int direction) {
  // Alternate is only offered while a two-motor toy is the target.
  int count = available_pattern_count();
  int current = s_pattern < count ? s_pattern : 0;
  select_pattern((current + direction + count) % count);
}

#if defined(PBL_TOUCH)
static void gesture_toggle_play_pause(void) {
  s_active = !s_active;
  // Toggle first so reset_idle_timer()'s auto-timeout arming sees the new state.
  reset_idle_timer();
  update_display();
  vibes_short_pulse();
  send_command_msg(s_active ? "vibrate" : "pause", s_intensity);
}

// --- Accelerometer mode (default): two knocks toggle play/pause ---

static void accel_tap_window_expire(void *data) {
  s_accel_tap_window_timer = NULL; // only one knock arrived - not a double-knock
}

static void tap_handler(AccelAxisType axis, int32_t direction) {
  // Digital face only, per the design spec - Analog's disguise relies on
  // the whole face reading as an ordinary watch.
  if (s_ui_style != UI_STYLE_DISCRETE || s_discrete_face != DISCRETE_FACE_CHRONO) {
    return;
  }
  if (s_accel_tap_window_timer) {
    // Second knock within the window - confirmed double-knock. A single
    // knock alone (e.g. from shaking the watch) never gets this far, since
    // the first knock only arms the window rather than acting immediately.
    app_timer_cancel(s_accel_tap_window_timer);
    s_accel_tap_window_timer = NULL;
    gesture_toggle_play_pause();
  } else {
    s_accel_tap_window_timer = app_timer_register(ACCEL_DOUBLE_TAP_WINDOW_MS,
                                                   accel_tap_window_expire, NULL);
  }
}

// --- Touchscreen mode: the real capacitive touch sensor, not the
// accelerometer. There's no built-in long-press recognizer in the SDK (only
// tap/pan/swipe), so both gestures below are built from the raw
// touch_service event stream ourselves. ---

// A long press directly on the pattern register picks that specific pattern
// - all three are visible at once there, so "press the one you want" makes
// sense. Everywhere else only one glyph is ever shown at a time (Analog's
// 6 o'clock tick, or Gabbro's round Digital face, which has no register at
// all), so a long press there just cycles to the next pattern instead.
static void handle_pattern_long_press(GPoint point) {
#if !defined(PBL_ROUND)
  if (s_discrete_face == DISCRETE_FACE_CHRONO && s_register_layer) {
    GRect register_frame = layer_get_frame(s_register_layer);
    int32_t k = cached_layout_scale_permille();
    int16_t col_w = emery_px(26, k);
    for (int i = 0; i < available_pattern_count(); i++) {
      int16_t col_x = pattern_register_col_x(register_frame.size.w, col_w, i);
      GRect col_rect = GRect((int16_t)(register_frame.origin.x + col_x), register_frame.origin.y,
                              col_w, register_frame.size.h);
      if (grect_contains_point(&col_rect, &point)) {
        select_pattern(i);
        return;
      }
    }
    return; // missed every column - no-op rather than guessing which one
  }
#endif
  cycle_pattern(1);
}

static void touch_long_press_fire(void *data) {
  s_touch_long_press_timer = NULL;
  s_touch_long_press_fired = true;
  handle_pattern_long_press(s_touch_down_point);
}

static void touch_tap_window_expire(void *data) {
  s_touch_tap_window_timer = NULL; // only one quick tap arrived - not a double-tap
}

static void swipe_overlay_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);

  int fill_h = (int)((int32_t)bounds.size.h * s_swipe_intensity / MAX_INTENSITY);
  GColor accent = (s_ui_style == UI_STYLE_DISCRETE) ? s_discrete_bezel_color : s_basic_accent_color;
  GColor text_color = (s_ui_style == UI_STYLE_DISCRETE) ? s_discrete_text_color : s_basic_text_color;
  GColor bg_color = (s_ui_style == UI_STYLE_DISCRETE) ? s_discrete_bg_color : s_basic_bg_color;

  // See blend_toward()'s comment - real alpha transparency isn't available
  // for a solid fill on this hardware, so this pre-blends toward the active
  // background instead. Blending further toward pure background as the
  // overlay fades out makes it visibly dissolve rather than relying on
  // alpha (which wouldn't animate anyway, for the same reason).
  uint8_t wash_weight = (uint8_t)(((uint16_t)153 * s_swipe_fade_progress) / 255); // 153/255 ~= 60%
  GColor wash = blend_toward(accent, bg_color, wash_weight);

  GRect fill_rect = GRect(bounds.origin.x, bounds.origin.y + bounds.size.h - fill_h,
                           bounds.size.w, fill_h);
  graphics_context_set_fill_color(ctx, wash);
  graphics_fill_rect(ctx, fill_rect, 0, GCornerNone);

  char level_buf[4];
  snprintf(level_buf, sizeof(level_buf), "%d", s_swipe_intensity);
  GFont num_font = fonts_get_system_font(FONT_KEY_LECO_36_BOLD_NUMBERS);
  s_swipe_text_size = graphics_text_layout_get_content_size(
      level_buf, num_font, bounds, GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter);
  GSize text_size = s_swipe_text_size;
  int text_y = bounds.origin.y + (bounds.size.h - text_size.h) / 2;

  // Full glyph, fixed at true screen center regardless of fill height -
  // s_swipe_number_white_layer (a child, drawn after/on top of this) redraws
  // the same glyph in white, clipped to just the portion over the wash.
  graphics_context_set_text_color(ctx, text_color);
  if (is_dual() && s_swipe_target != FOCUS_BOTH) {
    // Names the motor this drag sets, just above the number.
    char label[16];
    motor_label(s_swipe_target, label, sizeof(label));
    graphics_draw_text(ctx, label, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                       GRect(bounds.origin.x, text_y - 24, bounds.size.w, 22),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
  graphics_draw_text(ctx, level_buf, num_font, GRect(bounds.origin.x, text_y, bounds.size.w, text_size.h),
                      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  if (s_swipe_number_white_layer) {
    int white_top = bounds.origin.y + bounds.size.h - fill_h;
    layer_set_frame(s_swipe_number_white_layer, GRect(bounds.origin.x, white_top, bounds.size.w, fill_h));
    layer_mark_dirty(s_swipe_number_white_layer);
  }
}

// Redraws the same glyph as swipe_overlay_update_proc's dark copy, in
// white, on top of it. This layer's frame is the fill-boundary sub-rect
// (set every redraw above), and Pebble clips a layer's own drawing to its
// frame by default - that clip is what reveals only the part of the number
// sitting over the wash. graphics_draw_text always draws from the top of
// the box it's given, so to land the glyph at the same absolute position
// as the dark copy, its box is offset by this layer's own frame origin
// (update_procs draw in the layer's local coordinate space).
static void swipe_overlay_white_update_proc(Layer *layer, GContext *ctx) {
  GRect frame = layer_get_frame(layer);
  GRect bounds = layer_get_bounds(window_get_root_layer(s_window));

  char level_buf[4];
  snprintf(level_buf, sizeof(level_buf), "%d", s_swipe_intensity);
  GFont num_font = fonts_get_system_font(FONT_KEY_LECO_36_BOLD_NUMBERS);
  // Reuses the layout swipe_overlay_update_proc (this layer's parent) just
  // computed for the identical string/font/bounds - see s_swipe_text_size's
  // comment.
  GSize text_size = s_swipe_text_size;
  int text_y = bounds.origin.y + (bounds.size.h - text_size.h) / 2;

  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, level_buf, num_font,
                      GRect(bounds.origin.x - frame.origin.x, text_y - frame.origin.y,
                            bounds.size.w, text_size.h),
                      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void swipe_fade_update(Animation *anim, AnimationProgress progress) {
  s_swipe_fade_progress = (uint8_t)(255 - (progress * 255 / ANIMATION_NORMALIZED_MAX));
  if (s_swipe_overlay_layer) {
    layer_mark_dirty(s_swipe_overlay_layer);
  }
}

// Basic mode's status/intensity/pattern readouts sit at the same vertical
// center the overlay's own split-color number occupies. The overlay is
// translucent (not a flat opaque cover), so leaving them visible underneath
// reads as garbled overlapping text during a drag instead of a clean
// readout - hide them for the duration of the gesture and restore once the
// overlay is fully gone. No-op in Discrete mode, which has no equivalent
// same-position text to collide with.
static void set_basic_readouts_hidden(bool hidden) {
  if (s_ui_style != UI_STYLE_BASIC) {
    return;
  }
  if (s_intensity_layer) {
    layer_set_hidden(text_layer_get_layer(s_intensity_layer), hidden || is_dual());
  }
  if (s_pair_layer) {
    layer_set_hidden(s_pair_layer, hidden || !is_dual());
  }
  if (s_status_layer) {
    layer_set_hidden(text_layer_get_layer(s_status_layer), hidden);
  }
  if (s_pattern_layer) {
    layer_set_hidden(s_pattern_layer, hidden);
  }
}

static void swipe_fade_stopped(Animation *anim, bool finished, void *context) {
  s_swipe_fade_anim = NULL;
  if (s_swipe_overlay_layer) {
    layer_set_hidden(s_swipe_overlay_layer, true);
  }
  set_basic_readouts_hidden(false);
}

static const AnimationImplementation s_swipe_fade_impl = {
  .update = swipe_fade_update,
};

// 120ms linear fade-out on liftoff, so the overlay doesn't just vanish.
static void trigger_swipe_fade(void) {
  if (s_swipe_fade_anim) {
    animation_unschedule(s_swipe_fade_anim);
    animation_destroy(s_swipe_fade_anim);
  }
  s_swipe_fade_anim = animation_create();
  animation_set_duration(s_swipe_fade_anim, SWIPE_FADE_MS);
  animation_set_curve(s_swipe_fade_anim, AnimationCurveLinear);
  animation_set_implementation(s_swipe_fade_anim, &s_swipe_fade_impl);
  AnimationHandlers handlers = { .stopped = swipe_fade_stopped };
  animation_set_handlers(s_swipe_fade_anim, handlers, NULL);
  animation_schedule(s_swipe_fade_anim);
}

static void touch_handler(const TouchEvent *event, void *context) {
  switch (event->type) {
    case TouchEvent_Touchdown:
      s_touch_down_point = GPoint(event->x, event->y);
      s_touch_moved = false;
      s_swipe_target = s_focus;
      if (s_touch_mode == TOUCH_MODE_MIXER && is_dual()) {
        GRect screen = layer_get_bounds(window_get_root_layer(s_window));
        s_swipe_target = (event->x < screen.size.w / 2) ? FOCUS_A : FOCUS_B;
      }
      s_touch_long_press_fired = false;
      if (s_touch_long_press_timer) {
        app_timer_cancel(s_touch_long_press_timer);
      }
      s_touch_long_press_timer = app_timer_register(TOUCH_LONG_PRESS_MS, touch_long_press_fire, NULL);
      // A fresh touch always wins over a fade left over from the previous
      // drag's liftoff.
      if (s_swipe_fade_anim) {
        animation_unschedule(s_swipe_fade_anim);
        animation_destroy(s_swipe_fade_anim);
        s_swipe_fade_anim = NULL;
      }
      s_swipe_fade_progress = 255;
      break;

    case TouchEvent_PositionUpdate: {
      if (!s_touch_moved) {
        int16_t dx = (int16_t)(event->x - s_touch_down_point.x);
        int16_t dy = (int16_t)(event->y - s_touch_down_point.y);
        bool moved = dx > TOUCH_MOVE_THRESHOLD_PX || dx < -TOUCH_MOVE_THRESHOLD_PX
                   || dy > TOUCH_MOVE_THRESHOLD_PX || dy < -TOUCH_MOVE_THRESHOLD_PX;
        if (!moved) {
          break;
        }
        s_touch_moved = true;
        if (s_touch_long_press_timer) {
          app_timer_cancel(s_touch_long_press_timer);
          s_touch_long_press_timer = NULL;
        }
        reset_idle_timer();
        s_swipe_last_sent = -1;
        if (s_swipe_overlay_layer) {
          layer_set_hidden(s_swipe_overlay_layer, false);
        }
        set_basic_readouts_hidden(true);
      }

      // Recomputed on every move past the first threshold-crossing (not
      // just once), so the overlay and the toy both track the finger live.
      Layer *window_layer = window_get_root_layer(s_window);
      GRect bounds = layer_get_bounds(window_layer);
      int raw = bounds.size.h > 0
        ? ((int)(bounds.size.h - event->y) * MAX_INTENSITY) / bounds.size.h
        : 0;
      int quantized = ((raw + STEP / 2) / STEP) * STEP;
      if (quantized < 0) {
        quantized = 0;
      } else if (quantized > MAX_INTENSITY) {
        quantized = MAX_INTENSITY;
      }
      s_swipe_intensity = quantized;
      if (s_swipe_overlay_layer) {
        // At 0 there's nothing to show - hide outright rather than drawing
        // an empty wash under a lone "0".
        layer_set_hidden(s_swipe_overlay_layer, quantized == 0);
        layer_mark_dirty(s_swipe_overlay_layer);
      }
      if (quantized != s_swipe_last_sent) {
        s_swipe_last_sent = quantized;
        int a, b;
        levels_for_swipe(quantized, s_swipe_target, &a, &b);
        send_command_levels(s_active ? "vibrate" : "ping", a, b);
      }
      break;
    }

    case TouchEvent_Liftoff:
      if (s_touch_long_press_timer) {
        app_timer_cancel(s_touch_long_press_timer);
        s_touch_long_press_timer = NULL;
      }
      if (s_touch_moved && s_swipe_last_sent >= 0) {
        // This drag was driving the swipe overlay - commit the live value
        // as the real level(s) and let the wash fade out. A Mixer drag on
        // one half also moves the focus to that motor, so the buttons carry
        // on where the finger left off.
        int a, b;
        levels_for_swipe(s_swipe_intensity, s_swipe_target, &a, &b);
        s_intensity = a;
        s_level_b = b;
        if (is_dual() && s_swipe_target != s_focus) {
          s_focus = s_swipe_target;
        }
        update_display();
        refresh_discrete_time();
        send_current_levels();
        if (s_swipe_intensity >= MAX_INTENSITY) {
          vibes_short_pulse();
        }
        trigger_swipe_fade();
      }
      if (s_touch_long_press_fired || s_touch_moved) {
        break; // already handled as a long press, or this was a drag
      }
      if (s_touch_tap_window_timer) {
        // Second quick tap within the window - confirmed double-tap.
        app_timer_cancel(s_touch_tap_window_timer);
        s_touch_tap_window_timer = NULL;
        gesture_toggle_play_pause();
      } else {
        s_touch_tap_window_timer = app_timer_register(TOUCH_DOUBLE_TAP_WINDOW_MS,
                                                       touch_tap_window_expire, NULL);
      }
      break;
  }
}

static void apply_touch_mode(void) {
  accel_tap_service_unsubscribe();
  touch_service_unsubscribe();
  if (s_touch_mode == TOUCH_MODE_ACCEL) {
    accel_tap_service_subscribe(tap_handler);
  } else if (s_touch_mode == TOUCH_MODE_TOUCHSCREEN || s_touch_mode == TOUCH_MODE_MIXER) {
    touch_service_subscribe(touch_handler, NULL);
  }
  // TOUCH_MODE_OFF: leave both unsubscribed - buttons only.
}
#else
static void apply_touch_mode(void) {
}
#endif // PBL_TOUCH

static void hint_card_dismiss_timeout(void *data);

static void hint_card_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, bounds, 10, GCornersAll);
  graphics_context_set_text_color(ctx, GColorWhite);
  int16_t pad = PBL_IF_ROUND_ELSE(8, 12);
  GRect text_rect = GRect(bounds.origin.x + pad, bounds.origin.y + 6,
                           bounds.size.w - 2 * pad, bounds.size.h - 12);
  graphics_draw_text(ctx, s_hint_card_text, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                      text_rect, GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
}

static void set_hint_card_text_for_mode(int mode) {
  const char *text;
  switch (mode) {
    case TOUCH_MODE_ACCEL:
      text = "Double-knock the watch to pause/resume.";
      break;
    case TOUCH_MODE_TOUCHSCREEN:
      text = "Double-tap: pause/resume. Long-press: change pattern. Swipe: set intensity.";
      break;
    case TOUCH_MODE_MIXER:
      text = "Swipe left half: motor 1. Right half: motor 2. Double-tap: pause/resume.";
      break;
    default: // TOUCH_MODE_OFF
      text = "Buttons only.";
      break;
  }
  strncpy(s_hint_card_text, text, sizeof(s_hint_card_text) - 1);
  s_hint_card_text[sizeof(s_hint_card_text) - 1] = '\0';
}

static void hint_card_anim_stopped(Animation *animation, bool finished, void *context) {
  s_hint_card_anim = NULL;
  if (!s_hint_card_visible && s_hint_card_layer) {
    layer_set_hidden(s_hint_card_layer, true);
  }
}

static void hint_card_anim_teardown(void) {
  if (s_hint_card_anim) {
    animation_unschedule((Animation *)s_hint_card_anim);
    property_animation_destroy(s_hint_card_anim);
    s_hint_card_anim = NULL;
  }
}

#if defined(PBL_TOUCH)
// Overrides whatever apply_touch_mode() subscribed while the hint card is up
// - the touch service only supports one subscriber at a time. Any drag past
// a small threshold dismisses immediately; no need to wait for Liftoff.
static void hint_touch_handler(const TouchEvent *event, void *context) {
  switch (event->type) {
    case TouchEvent_Touchdown:
      s_hint_touch_down_point = GPoint(event->x, event->y);
      break;
    case TouchEvent_PositionUpdate: {
      int16_t dx = (int16_t)(event->x - s_hint_touch_down_point.x);
      int16_t dy = (int16_t)(event->y - s_hint_touch_down_point.y);
      if (dx > HINT_CARD_SWIPE_THRESHOLD_PX || dx < -HINT_CARD_SWIPE_THRESHOLD_PX
          || dy > HINT_CARD_SWIPE_THRESHOLD_PX || dy < -HINT_CARD_SWIPE_THRESHOLD_PX) {
        dismiss_gesture_hint_card();
      }
      break;
    }
    case TouchEvent_Liftoff:
      break;
  }
}
#endif

// Where the hint card sits when shown (or, with shown false, just above the
// screen to slide in from). Round screens get a narrower, lower, taller
// card so the text clears the curved edge.
static GRect hint_card_frame(GRect bounds, bool shown) {
#if defined(PBL_ROUND)
  int16_t inset = (int16_t)(bounds.size.w / 6 + 4);
  int16_t h = HINT_CARD_HEIGHT_ROUND;
  int16_t y = shown ? (int16_t)(bounds.size.h / 8) : (int16_t)-h;
  return GRect(inset, y, (int16_t)(bounds.size.w - 2 * inset), h);
#else
  return GRect(0, shown ? 0 : -HINT_CARD_HEIGHT, bounds.size.w, HINT_CARD_HEIGHT);
#endif
}

static void show_hint_card_text(const char *text) {
  if (!s_hint_card_layer) {
    return;
  }
  if (text != s_hint_card_text) {
    strncpy(s_hint_card_text, text, sizeof(s_hint_card_text) - 1);
    s_hint_card_text[sizeof(s_hint_card_text) - 1] = '\0';
  }
  hint_card_anim_teardown();
  if (s_hint_card_dismiss_timer) {
    app_timer_cancel(s_hint_card_dismiss_timer);
  }

  Layer *window_layer = window_get_root_layer(s_window);
  layer_add_child(window_layer, s_hint_card_layer); // re-parent to the top
  layer_set_hidden(s_hint_card_layer, false);
  layer_mark_dirty(s_hint_card_layer);

  GRect bounds = layer_get_bounds(window_layer);
  GRect from = hint_card_frame(bounds, false);
  GRect to = hint_card_frame(bounds, true);
  s_hint_card_anim = property_animation_create_layer_frame(s_hint_card_layer, &from, &to);
  animation_set_duration((Animation *)s_hint_card_anim, HINT_CARD_ANIM_MS);
  AnimationHandlers handlers = { .stopped = hint_card_anim_stopped };
  animation_set_handlers((Animation *)s_hint_card_anim, handlers, NULL);
  animation_schedule((Animation *)s_hint_card_anim);

  s_hint_card_visible = true;
  s_hint_card_dismiss_timer = app_timer_register(HINT_CARD_AUTO_DISMISS_MS, hint_card_dismiss_timeout, NULL);

#if defined(PBL_TOUCH)
  touch_service_unsubscribe();
  touch_service_subscribe(hint_touch_handler, NULL);
#endif
}

static void show_gesture_hint_card(int mode) {
  set_hint_card_text_for_mode(mode);
  show_hint_card_text(s_hint_card_text);
}

static void dismiss_gesture_hint_card(void) {
  if (!s_hint_card_visible || !s_hint_card_layer) {
    return;
  }
  s_hint_card_visible = false;
  if (s_hint_card_dismiss_timer) {
    app_timer_cancel(s_hint_card_dismiss_timer);
    s_hint_card_dismiss_timer = NULL;
  }
  hint_card_anim_teardown();

  Layer *window_layer = window_get_root_layer(s_window);
  GRect bounds = layer_get_bounds(window_layer);
  GRect from = layer_get_frame(s_hint_card_layer);
  GRect to = hint_card_frame(bounds, false);
  s_hint_card_anim = property_animation_create_layer_frame(s_hint_card_layer, &from, &to);
  animation_set_duration((Animation *)s_hint_card_anim, HINT_CARD_ANIM_MS);
  AnimationHandlers handlers = { .stopped = hint_card_anim_stopped };
  animation_set_handlers((Animation *)s_hint_card_anim, handlers, NULL);
  animation_schedule((Animation *)s_hint_card_anim);

  // Hands touch input back to whichever gesture mode is actually active -
  // restores accelerometer/touchscreen/none per the current s_touch_mode.
  apply_touch_mode();
}

static void hint_card_dismiss_timeout(void *data) {
  s_hint_card_dismiss_timer = NULL;
  dismiss_gesture_hint_card();
}

static void up_long_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_hint_card_visible) {
    dismiss_gesture_hint_card();
    return;
  }
  cycle_pattern(1);
}

static void down_long_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_hint_card_visible) {
    dismiss_gesture_hint_card();
    return;
  }
  cycle_pattern(-1);
}

static void select_long_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_hint_card_visible) {
    dismiss_gesture_hint_card();
    return;
  }
  reset_idle_timer();
  if (is_dual() && s_focus != FOCUS_B) {
    // Two-motor toy: step the focus Both -> Motor 1 -> Motor 2 on the watch
    // before moving on to the next toy. Nothing on the toy changes, so the
    // phone only gets a connectivity ping, even while playing.
    s_focus = (s_focus == FOCUS_BOTH) ? FOCUS_A : FOCUS_B;
    vibes_enqueue_custom_pattern(HAPTIC_FOCUS[s_focus]);
    show_focus_briefly();
    update_display();
    send_command_msg("ping", s_intensity);
    return;
  }
  // Leaving the last motor (or a one-motor toy): back to Both for whichever
  // toy comes next. The levels stay as they are: with one toy connected the
  // "next" toy is this same one. handle_target_change() settles them if the
  // new target has a different number of motors.
  s_focus = FOCUS_BOTH;
  s_next_toy_pending = true;
  update_display();
  // Ask the phone to cycle to the next toy (or "All Toys"). It replies with
  // the new selection's name via MESSAGE_KEY_toy_name.
  send_command_msg("next_toy", s_intensity);
}

static void click_config_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, up_click_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, down_click_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, select_click_handler);
  window_long_click_subscribe(BUTTON_ID_UP, 700, up_long_click_handler, NULL);
  window_long_click_subscribe(BUTTON_ID_DOWN, 700, down_long_click_handler, NULL);
  window_long_click_subscribe(BUTTON_ID_SELECT, 700, select_long_click_handler, NULL);
}

static void battery_handler(BatteryChargeState state) {
  if (s_status_row_layer) {
    layer_mark_dirty(s_status_row_layer);
  }
  update_basic_toy_row();
}

// --- Lazy per-style UI construction: only the active style's layers exist
// in memory at any time. Switching styles tears down the old one and builds
// the new one, instead of creating both up front and just hiding one. ---

static void build_basic_ui(Layer *window_layer, GRect bounds) {
  if (s_basic_container) {
    return; // already built
  }
  log_heap("before build_basic_ui");

#if defined(PBL_ROUND)
  // Content uses the full width but leaves room at the bottom for the
  // horizontal button row instead of a right-edge vertical strip. Round
  // screens also need extra margin on all sides to stay clear of the
  // physical circular edge.
  int basic_width = bounds.size.w - 20;
  int content_x = 10;
  int content_h = bounds.size.h - BASIC_BAR_SIZE - 10;
#else
  int basic_width = bounds.size.w - BASIC_BAR_SIZE;
  int content_x = 0;
  int content_h = bounds.size.h;
#endif

  s_basic_container = layer_create(bounds);
  layer_add_child(window_layer, s_basic_container);

  s_basic_toy_layer = text_layer_create(GRect(content_x, 2, basic_width, 16));
  text_layer_set_background_color(s_basic_toy_layer, GColorClear);
  text_layer_set_font(s_basic_toy_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_text_alignment(s_basic_toy_layer, GTextAlignmentCenter);
  layer_add_child(s_basic_container, text_layer_get_layer(s_basic_toy_layer));

  s_intensity_layer = text_layer_create(GRect(content_x, content_h / 2 - 60, basic_width, 54));
  text_layer_set_background_color(s_intensity_layer, GColorClear);
  text_layer_set_font(s_intensity_layer, fonts_get_system_font(FONT_KEY_LECO_36_BOLD_NUMBERS));
  text_layer_set_text_alignment(s_intensity_layer, GTextAlignmentCenter);
  text_layer_set_text(s_intensity_layer, "0");
  layer_add_child(s_basic_container, text_layer_get_layer(s_intensity_layer));

  // Same slot as the single figure, a little taller for the bars and labels.
  s_pair_layer = layer_create(GRect(content_x, content_h / 2 - 66, basic_width, 62));
  layer_set_update_proc(s_pair_layer, pair_update_proc);
  layer_set_hidden(s_pair_layer, true);
  layer_add_child(s_basic_container, s_pair_layer);

  s_status_layer = text_layer_create(GRect(content_x, content_h / 2 - 6, basic_width, 26));
  text_layer_set_background_color(s_status_layer, GColorClear);
  text_layer_set_font(s_status_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
  text_layer_set_text_alignment(s_status_layer, GTextAlignmentCenter);
  text_layer_set_text(s_status_layer, "PAUSED");
  layer_add_child(s_basic_container, text_layer_get_layer(s_status_layer));

  // Small vector glyph (see draw_pattern_glyph) in place of the old
  // "STEADY"/"PULSE"/"WAVE" text label - centered in the same slot.
  int16_t pattern_glyph_w = 40, pattern_glyph_h = 16;
  GRect pattern_glyph_frame = GRect((int16_t)(content_x + (basic_width - pattern_glyph_w) / 2),
                                     (int16_t)(content_h / 2 + 20 + (22 - pattern_glyph_h) / 2),
                                     pattern_glyph_w, pattern_glyph_h);
  s_pattern_layer = layer_create(pattern_glyph_frame);
  layer_set_update_proc(s_pattern_layer, pattern_glyph_update_proc);
  layer_add_child(s_basic_container, s_pattern_layer);

#if defined(PBL_ROUND)
  s_tip_layer = text_layer_create(GRect(content_x + 4, content_h - 30, basic_width - 8, 34));
#else
  // Anchored to s_pattern_layer's own bottom edge (content_h/2 + 42) rather
  // than an independently-tuned bounds.size.h offset, so the two stay
  // non-overlapping on any screen height instead of two constants that only
  // happened to work on Emery - aplite/basalt/diorite (168px tall) were
  // already overlapping pattern_layer by 8px before this change.
  int pattern_bottom = content_h / 2 + 42;
  int tip_top = pattern_bottom + 4;
  int tip_bottom = bounds.size.h - 8; // keep clear of the physical bezel
  s_tip_layer = text_layer_create(GRect(2, tip_top, basic_width - 4, tip_bottom - tip_top));
#endif
  text_layer_set_background_color(s_tip_layer, GColorClear);
  text_layer_set_font(s_tip_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_text_alignment(s_tip_layer, GTextAlignmentCenter);
  text_layer_set_text(s_tip_layer, current_tip_text());
  layer_add_child(s_basic_container, text_layer_get_layer(s_tip_layer));

#if defined(PBL_ROUND)
  s_button_bar_layer = layer_create(GRect(0, bounds.size.h - BASIC_BAR_SIZE, bounds.size.w, BASIC_BAR_SIZE));
#else
  s_button_bar_layer = layer_create(GRect(bounds.size.w - BASIC_BAR_SIZE, 0, BASIC_BAR_SIZE, bounds.size.h));
#endif
  layer_set_update_proc(s_button_bar_layer, button_bar_update_proc);
  layer_add_child(s_basic_container, s_button_bar_layer);

  battery_state_service_subscribe(battery_handler);
  apply_basic_colors();
  update_basic_display();
  update_basic_toy_row();
  log_heap("after build_basic_ui");
}

static void teardown_basic_ui(void) {
  if (!s_basic_container) {
    return; // not built
  }
  battery_state_service_unsubscribe();
  text_layer_destroy(s_intensity_layer);
  s_intensity_layer = NULL;
  layer_destroy(s_pair_layer);
  s_pair_layer = NULL;
  text_layer_destroy(s_status_layer);
  s_status_layer = NULL;
  layer_destroy(s_pattern_layer);
  s_pattern_layer = NULL;
  text_layer_destroy(s_tip_layer);
  s_tip_layer = NULL;
  text_layer_destroy(s_basic_toy_layer);
  s_basic_toy_layer = NULL;
  layer_destroy(s_button_bar_layer);
  s_button_bar_layer = NULL;
  layer_destroy(s_basic_container);
  s_basic_container = NULL;
  log_heap("after teardown_basic_ui");
}

static void build_analog_face(GRect bounds) {
#if defined(PBL_PLATFORM_GABBRO)
  GRect hands_frame = GRect(50, 50, 160, 160);
  GRect date_frame = GRect(147, 119, 64, 22);
  GRect status_frame = GRect(75, 218, 110, 18);
#elif defined(PBL_ROUND)
  GRect hands_frame = GRect(90 - 59, 90 - 59, 118, 118);
  GRect date_frame = GRect(102, 83, 48, 19);
  GRect status_frame = GRect(55, 147, 70, 15);
#else
  int32_t k = cached_layout_scale_permille();
  int16_t cx = emery_px(100, k);
  int16_t cy = emery_px(120, k);
  int16_t r = emery_px(64, k);
  GRect hands_frame = GRect((int16_t)(cx - r), (int16_t)(cy - r), (int16_t)(2 * r), (int16_t)(2 * r));
  GRect date_frame = GRect(0, emery_px(22, k), bounds.size.w, emery_px(22, k));
  GRect status_frame = GRect(emery_px(30, k), emery_px(194, k), emery_px(140, k), emery_px(18, k));
#endif

  s_hands_layer = layer_create(hands_frame);
  layer_set_update_proc(s_hands_layer, analog_hands_update_proc);
  layer_add_child(s_discrete_container, s_hands_layer);

  s_date_layer = text_layer_create(date_frame);
  text_layer_set_background_color(s_date_layer, GColorClear);
  text_layer_set_text_color(s_date_layer, s_discrete_muted_color);
  text_layer_set_font(s_date_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18));
  text_layer_set_text_alignment(s_date_layer, GTextAlignmentCenter);
  layer_add_child(s_discrete_container, text_layer_get_layer(s_date_layer));

  s_status_row_layer = layer_create(status_frame);
  layer_set_update_proc(s_status_row_layer, status_row_update_proc);
  layer_add_child(s_discrete_container, s_status_row_layer);
}

static void build_chrono_face(GRect bounds) {
#if defined(PBL_PLATFORM_GABBRO)
  GRect status_frame = GRect(65, 38, 130, 22);
  GRect time_frame = GRect(0, 68, bounds.size.w, 56);
  GRect date_frame = GRect(0, 132, bounds.size.w, 22);
  GRect subdial_frame = GRect(95, 158, 70, 70);
  GRect subdial_a_frame = GRect(52, 156, 70, 70);
  GRect subdial_b_frame = GRect(138, 156, 70, 70);
#elif defined(PBL_ROUND)
  GRect status_frame = GRect(50, 28, 80, 17);
  GRect time_frame = GRect(0, 48, bounds.size.w, 42);
  GRect date_frame = GRect(0, 91, bounds.size.w, 16);
  GRect subdial_frame = GRect(65, 112, 50, 50);
  GRect subdial_a_frame = GRect(30, 108, 50, 50);
  GRect subdial_b_frame = GRect(100, 108, 50, 50);
#else
  int32_t k = cached_layout_scale_permille();
  GRect status_frame = GRect(emery_px(10, k), emery_px(10, k),
                              (int16_t)(bounds.size.w - 2 * emery_px(10, k)), emery_px(18, k));
  GRect day_row_frame = GRect(0, emery_px(34, k), bounds.size.w, 24);
  GRect time_frame = GRect(0, emery_px(63, k), bounds.size.w, emery_px(46, k));
  GRect date_frame = GRect(0, emery_px(105, k), bounds.size.w, emery_px(18, k));
  GRect subdial_frame = GRect(emery_px(75, k), emery_px(126, k), emery_px(50, k), emery_px(50, k));
  GRect register_frame = GRect(emery_px(55, k), emery_px(188, k), emery_px(90, k), emery_px(22, k));
  // Two-motor toy: a sub-dial per motor either side of center, and a wider
  // register to fit the fourth pattern (Alternate).
  GRect subdial_a_frame = GRect(emery_px(30, k), emery_px(128, k), emery_px(50, k), emery_px(50, k));
  GRect subdial_b_frame = GRect(emery_px(120, k), emery_px(128, k), emery_px(50, k), emery_px(50, k));
  if (is_dual()) {
    register_frame = GRect(emery_px(40, k), emery_px(188, k), emery_px(120, k), emery_px(22, k));
  }
#endif

#if !defined(PBL_ROUND)
  s_day_row_layer = layer_create(day_row_frame);
  layer_set_update_proc(s_day_row_layer, day_row_update_proc);
  layer_add_child(s_discrete_container, s_day_row_layer);
#endif

  s_status_row_layer = layer_create(status_frame);
  layer_set_update_proc(s_status_row_layer, status_row_update_proc);
  layer_add_child(s_discrete_container, s_status_row_layer);

  s_time_layer = text_layer_create(time_frame);
  text_layer_set_background_color(s_time_layer, GColorClear);
  text_layer_set_text_color(s_time_layer, s_discrete_text_color);
  text_layer_set_font(s_time_layer, fonts_get_system_font(FONT_KEY_BITHAM_34_MEDIUM_NUMBERS));
  text_layer_set_text_alignment(s_time_layer, GTextAlignmentCenter);
  layer_add_child(s_discrete_container, text_layer_get_layer(s_time_layer));

  s_date_layer = text_layer_create(date_frame);
  text_layer_set_background_color(s_date_layer, GColorClear);
  text_layer_set_text_color(s_date_layer, s_discrete_muted_color);
  // Bold-at-current-size, not GOTHIC_18 - only ~3px clearance to the
  // sub-dial below on both platforms, not enough room for the taller font.
  text_layer_set_font(s_date_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD));
  text_layer_set_text_alignment(s_date_layer, GTextAlignmentCenter);
  layer_add_child(s_discrete_container, text_layer_get_layer(s_date_layer));

  s_subdial_layer = layer_create(is_dual() ? subdial_a_frame : subdial_frame);
  layer_set_update_proc(s_subdial_layer, chrono_subdial_update_proc);
  layer_add_child(s_discrete_container, s_subdial_layer);

  if (is_dual()) {
    s_subdial_b_layer = layer_create(subdial_b_frame);
    layer_set_update_proc(s_subdial_b_layer, chrono_subdial_b_update_proc);
    layer_add_child(s_discrete_container, s_subdial_b_layer);
  }

#if !defined(PBL_ROUND)
  s_register_layer = layer_create(register_frame);
  layer_set_update_proc(s_register_layer, pattern_register_update_proc);
  layer_add_child(s_discrete_container, s_register_layer);
#endif
}

static void build_discrete_ui(Layer *window_layer, GRect bounds) {
  if (s_discrete_container) {
    return; // already built
  }
  log_heap("before build_discrete_ui");

  s_discrete_container = layer_create(bounds);
  layer_add_child(window_layer, s_discrete_container);

  s_frame_layer = layer_create(bounds);
  layer_set_update_proc(s_frame_layer, frame_update_proc);
  layer_add_child(s_discrete_container, s_frame_layer);

  if (s_discrete_face == DISCRETE_FACE_ANALOG) {
    build_analog_face(bounds);
  } else {
    build_chrono_face(bounds);
  }

  battery_state_service_subscribe(battery_handler);
  refresh_discrete_time();
  update_discrete_display();
  start_bt_blink_if_connecting();
  log_heap("after build_discrete_ui");
}

static void teardown_discrete_ui(void) {
  if (!s_discrete_container) {
    return; // not built
  }
  if (s_toy_display_timer) {
    app_timer_cancel(s_toy_display_timer);
    s_toy_display_timer = NULL;
  }
  stop_bt_blink();
  battery_state_service_unsubscribe();

  if (s_time_layer) {
    text_layer_destroy(s_time_layer);
    s_time_layer = NULL;
  }
  if (s_date_layer) {
    text_layer_destroy(s_date_layer);
    s_date_layer = NULL;
  }
  if (s_hands_layer) {
    layer_destroy(s_hands_layer);
    s_hands_layer = NULL;
  }
  if (s_subdial_layer) {
    layer_destroy(s_subdial_layer);
    s_subdial_layer = NULL;
  }
  if (s_subdial_b_layer) {
    layer_destroy(s_subdial_b_layer);
    s_subdial_b_layer = NULL;
  }
  if (s_register_layer) {
    layer_destroy(s_register_layer);
    s_register_layer = NULL;
  }
  if (s_day_row_layer) {
    layer_destroy(s_day_row_layer);
    s_day_row_layer = NULL;
  }
  if (s_status_row_layer) {
    layer_destroy(s_status_row_layer);
    s_status_row_layer = NULL;
  }
  layer_destroy(s_frame_layer);
  s_frame_layer = NULL;
  layer_destroy(s_discrete_container);
  s_discrete_container = NULL;
  log_heap("after teardown_discrete_ui");
}

static void switch_ui_style(void) {
  Layer *window_layer = window_get_root_layer(s_window);
  GRect bounds = layer_get_bounds(window_layer);
  bool discrete = (s_ui_style == UI_STYLE_DISCRETE);

  if (discrete) {
    teardown_basic_ui();
    build_discrete_ui(window_layer, bounds);
  } else {
    teardown_discrete_ui();
    build_basic_ui(window_layer, bounds);
  }

#if defined(PBL_TOUCH)
  // Keep the swipe-intensity overlay topmost above whichever container this
  // rebuild just (re)built.
  if (s_swipe_overlay_layer) {
    layer_insert_above_sibling(s_swipe_overlay_layer, discrete ? s_discrete_container : s_basic_container);
  }
#endif

  window_set_background_color(s_window, discrete ? s_discrete_bg_color : s_basic_bg_color);
  // Rebinding this here means buttons keep working no matter which UI (or
  // neither, momentarily) is currently built.
  window_set_click_config_provider(s_window, click_config_provider);

  apply_idle_state();  // establishes the correct tick rate for this style
  reset_idle_timer();  // starts (or restarts) the 10s idle countdown
}

static void rebuild_discrete_face(void) {
  if (s_ui_style != UI_STYLE_DISCRETE) {
    return; // just persisted for next time Discrete becomes active
  }
  Layer *window_layer = window_get_root_layer(s_window);
  GRect bounds = layer_get_bounds(window_layer);
  teardown_discrete_ui();
  build_discrete_ui(window_layer, bounds);
#if defined(PBL_TOUCH)
  // build_discrete_ui() just re-added s_discrete_container as window_layer's
  // newest child, which buries the swipe overlay (added once, much earlier,
  // in window_load) behind it - same re-raise switch_ui_style() already does
  // after its own rebuild. Without this, the overlay silently stops
  // rendering the moment the phone sends a discrete_face message, which
  // happens on every app launch (index.js's `ready` handler), not just when
  // the user actually changes the face.
  if (s_swipe_overlay_layer) {
    layer_insert_above_sibling(s_swipe_overlay_layer, s_discrete_container);
  }
#endif
  apply_idle_state();
}

// "hello" carries the current link_mode to whichever phone side is
// listening. Sent on launch and when link_mode changes, deferred a moment so
// it doesn't collide with an outbox send already in flight.
static bool s_hello_pending = false;
static AppTimer *s_hello_timer = NULL;

static void hello_timer_handler(void *context) {
  s_hello_timer = NULL;
  s_hello_pending = false;
  send_command_msg(s_active ? "vibrate" : "hello", s_intensity);
}

static void schedule_hello(void) {
  if (s_hello_timer) {
    app_timer_reschedule(s_hello_timer, 500);
  } else {
    s_hello_timer = app_timer_register(500, hello_timer_handler, NULL);
  }
}

// One-time card, in Basic only, the first time a two-motor toy is the
// target. Also checked on switching to Basic, in case the toy first turned
// up while the Discrete face was showing.
static void maybe_show_dual_hint(void) {
  if (!is_dual() || s_ui_style != UI_STYLE_BASIC
      || persist_read_bool(PERSIST_KEY_DUAL_HINT_SHOWN)) {
    return;
  }
  persist_write_bool(PERSIST_KEY_DUAL_HINT_SHOWN, true);
  char hint[96];
  snprintf(hint, sizeof(hint), "%s has 2 motors. Hold SELECT to control each one.", s_toy_name);
  if (hint[0] >= 'a' && hint[0] <= 'z') {
    hint[0] = (char)(hint[0] - 'a' + 'A'); // Game Mode reports model names in lower case
  }
  show_hint_card_text(hint);
}

// Called whenever the phone names the current target's motors. Starts the
// new target on Both, drops Alternate if it no longer applies, rebuilds the
// Digital face if it needs one sub-dial more or fewer, and shows the
// one-time two-motor hint in Basic.
static void handle_target_change(bool was_dual) {
  bool from_next_toy = s_next_toy_pending;
  s_next_toy_pending = false;
  if (was_dual && !is_dual()) {
    // Hold SELECT leaves from motor 2, so its level carries over. Otherwise
    // match what the phone does when it falls back to linked control: carry
    // on at the higher of the two levels.
    if (from_next_toy || s_level_b > s_intensity) {
      s_intensity = s_level_b;
    }
  }
  s_focus = FOCUS_BOTH;
  // A two-motor target keeps each motor's level; anything else has just one.
  if (!was_dual || !is_dual()) {
    s_level_b = s_intensity;
  }
  bool pattern_dropped = false;
  if (s_pattern >= available_pattern_count()) {
    s_pattern = PATTERN_STEADY;
    pattern_dropped = true;
  }
  if (was_dual != is_dual() && s_discrete_face == DISCRETE_FACE_CHRONO) {
    rebuild_discrete_face();
  }
  update_display();
  // Companions before 1.4.1 put every motor at motor 1's level on next_toy,
  // so repeat the levels over Bluetooth when leaving a toy where they differed.
  bool restore = from_next_toy && was_dual && s_link_mode == LINK_MODE_BLUETOOTH
                 && (!is_dual() || s_level_b != s_intensity);
  if ((pattern_dropped || restore) && s_active) {
    send_current_levels();
  }
  maybe_show_dual_hint();
}

static void inbox_received_callback(DictionaryIterator *iterator, void *context) {
  log_heap("inbox_received_callback start");

  // The phone resends its whole settings snapshot on every launch (see
  // pkjs's `ready` handler - "in case they were never pushed down before"),
  // not just when something actually changed. Every tuple handler below is
  // guarded so a same-value resync skips the persist_write_int() flash
  // write and whatever rebuild/side-effect it would otherwise trigger -
  // previously this meant a full UI teardown/rebuild, a handful of flash
  // writes, and (for touch_mode) the gesture hint card popping up on
  // literally every app open, not just when a setting actually changed.
  Tuple *ui_style_tuple = dict_find(iterator, MESSAGE_KEY_ui_style);
  if (ui_style_tuple) {
    int new_ui_style = (int)ui_style_tuple->value->int32;
    if (new_ui_style != s_ui_style) {
      s_ui_style = new_ui_style;
      persist_write_int(PERSIST_KEY_UI_STYLE, s_ui_style);
      switch_ui_style();
      maybe_show_dual_hint();
    }
  }

  Tuple *discrete_face_tuple = dict_find(iterator, MESSAGE_KEY_discrete_face);
  if (discrete_face_tuple) {
    int new_discrete_face = (int)discrete_face_tuple->value->int32;
    if (new_discrete_face != s_discrete_face) {
      s_discrete_face = new_discrete_face;
      persist_write_int(PERSIST_KEY_DISCRETE_FACE, s_discrete_face);
      rebuild_discrete_face();
    }
  }

  Tuple *toy_connected_tuple = dict_find(iterator, MESSAGE_KEY_toy_connected);
  if (toy_connected_tuple) {
    int raw = (int)toy_connected_tuple->value->int32;
    // Map by named constant, not raw passthrough, so any unexpected value
    // defaults to disconnected rather than silently misreading as connecting.
    s_bt_state = (raw == BT_STATE_CONNECTING) ? BT_STATE_CONNECTING
               : (raw == BT_STATE_CONNECTED) ? BT_STATE_CONNECTED
               : BT_STATE_DISCONNECTED;
    if (s_bt_state == BT_STATE_CONNECTING) {
      start_bt_blink_if_connecting();
    } else {
      stop_bt_blink();
    }
    update_toy_connection_glyph();
  }

  Tuple *toy_name_tuple = dict_find(iterator, MESSAGE_KEY_toy_name);
  if (toy_name_tuple) {
    strncpy(s_toy_name, toy_name_tuple->value->cstring, sizeof(s_toy_name) - 1);
    s_toy_name[sizeof(s_toy_name) - 1] = '\0';
    show_toy_name_briefly();
  }

  // The current target's motor count and model arrive with its name. A
  // change of target always starts back on Both.
  Tuple *toy_motors_tuple = dict_find(iterator, MESSAGE_KEY_toy_motors);
  Tuple *toy_model_tuple = dict_find(iterator, MESSAGE_KEY_toy_model);
  if (toy_motors_tuple || toy_model_tuple) {
    bool was_dual = is_dual();
    if (toy_motors_tuple) {
      s_toy_motors = (toy_motors_tuple->value->int32 == 2) ? 2 : 1;
    }
    if (toy_model_tuple) {
      strncpy(s_toy_model, toy_model_tuple->value->cstring, sizeof(s_toy_model) - 1);
      s_toy_model[sizeof(s_toy_model) - 1] = '\0';
    }
    resolve_motor_labels();
    handle_target_change(was_dual);
  }

  Tuple *both_mode_tuple = dict_find(iterator, MESSAGE_KEY_both_mode);
  if (both_mode_tuple) {
    int new_both_mode = (both_mode_tuple->value->int32 == BOTH_MODE_GAP) ? BOTH_MODE_GAP : BOTH_MODE_SAME;
    if (new_both_mode != s_both_mode) {
      s_both_mode = new_both_mode;
      persist_write_int(PERSIST_KEY_BOTH_MODE, s_both_mode);
    }
  }

  Tuple *tz_tuple = dict_find(iterator, MESSAGE_KEY_tz_offset_minutes);
  if (tz_tuple) {
    int new_tz = (int)tz_tuple->value->int32;
    if (new_tz >= -720 && new_tz <= 840 && new_tz != s_tz_offset_minutes) {
      s_tz_offset_minutes = new_tz;
      persist_write_int(PERSIST_KEY_TZ_OFFSET, s_tz_offset_minutes);
      if (s_hands_layer) {
        layer_mark_dirty(s_hands_layer);
      }
    }
  }

  Tuple *gmt_24h_tuple = dict_find(iterator, MESSAGE_KEY_gmt_24h);
  if (gmt_24h_tuple) {
    bool new_24h = gmt_24h_tuple->value->int32 != 0;
    if (new_24h != s_gmt_24h) {
      s_gmt_24h = new_24h;
      persist_write_bool(PERSIST_KEY_GMT_24H, s_gmt_24h);
      if (s_hands_layer) {
        layer_mark_dirty(s_hands_layer);
      }
    }
  }

  Tuple *labels_tuple = dict_find(iterator, MESSAGE_KEY_motor_labels);
  if (labels_tuple) {
    const char *incoming = labels_tuple->value->cstring;
    bool same = true;
    for (size_t i = 0; i < sizeof(s_motor_labels); i++) {
      if (incoming[i] != s_motor_labels[i]) {
        same = false;
        break;
      }
      if (!incoming[i]) {
        break;
      }
    }
    if (!same) {
      strncpy(s_motor_labels, incoming, sizeof(s_motor_labels) - 1);
      s_motor_labels[sizeof(s_motor_labels) - 1] = '\0';
      persist_write_string(PERSIST_KEY_MOTOR_LABELS, s_motor_labels);
      resolve_motor_labels();
      update_display();
    }
  }

  Tuple *toy_battery_tuple = dict_find(iterator, MESSAGE_KEY_toy_battery);
  if (toy_battery_tuple) {
    s_toy_battery = (int)toy_battery_tuple->value->int32;
    update_basic_toy_row();
  }

  Tuple *battery_source_tuple = dict_find(iterator, MESSAGE_KEY_battery_source);
  if (battery_source_tuple) {
    int new_battery_source = (int)battery_source_tuple->value->int32;
    if (new_battery_source != s_battery_source) {
      s_battery_source = new_battery_source;
      persist_write_int(PERSIST_KEY_BATTERY_SOURCE, s_battery_source);
      update_basic_toy_row();
    }
  }

  Tuple *secondary_display_tuple = dict_find(iterator, MESSAGE_KEY_secondary_display);
  if (secondary_display_tuple) {
    int new_secondary_display = (int)secondary_display_tuple->value->int32;
    if (new_secondary_display != s_secondary_display) {
      s_secondary_display = new_secondary_display;
      persist_write_int(PERSIST_KEY_SECONDARY_DISPLAY, s_secondary_display);
      refresh_discrete_time();
    }
  }

  Tuple *touch_mode_tuple = dict_find(iterator, MESSAGE_KEY_touch_play_mode);
  if (touch_mode_tuple) {
    int new_touch_mode = (int)touch_mode_tuple->value->int32;
    // This guard is the fix for the hint card appearing on every launch,
    // not just on an actual gesture-mode change - see the block comment
    // above.
    if (new_touch_mode != s_touch_mode) {
      s_touch_mode = new_touch_mode;
      persist_write_int(PERSIST_KEY_TOUCH_MODE, s_touch_mode);
      apply_touch_mode();
      show_gesture_hint_card(s_touch_mode);
    }
  }

  Tuple *auto_timeout_tuple = dict_find(iterator, MESSAGE_KEY_auto_timeout_minutes);
  if (auto_timeout_tuple) {
    int new_auto_timeout = (int)auto_timeout_tuple->value->int32;
    if (new_auto_timeout != s_auto_timeout_minutes) {
      s_auto_timeout_minutes = new_auto_timeout;
      persist_write_int(PERSIST_KEY_AUTO_TIMEOUT, s_auto_timeout_minutes);
      arm_auto_timeout_timers();
    }
  }

  Tuple *link_mode_tuple = dict_find(iterator, MESSAGE_KEY_link_mode);
  if (link_mode_tuple) {
    int new_link_mode = (link_mode_tuple->value->int32 == LINK_MODE_BLUETOOTH)
      ? LINK_MODE_BLUETOOTH : LINK_MODE_WIFI;
    if (new_link_mode != s_link_mode) {
      s_link_mode = new_link_mode;
      persist_write_int(PERSIST_KEY_LINK_MODE, s_link_mode);
      // Tell the companion right away rather than on the next button press,
      // so it can connect to (or let go of) the toy.
      s_hello_pending = true;
    }
  }

  Tuple *bg_tuple = dict_find(iterator, MESSAGE_KEY_basic_bg_color);
  if (bg_tuple) {
    GColor new_color = parse_hex_color(bg_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_basic_bg_color)) {
      s_basic_bg_color = new_color;
      persist_write_int(PERSIST_KEY_BASIC_BG, (int)packed_from_color(new_color));
      apply_basic_colors();
    }
  }

  Tuple *text_tuple = dict_find(iterator, MESSAGE_KEY_basic_text_color);
  if (text_tuple) {
    GColor new_color = parse_hex_color(text_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_basic_text_color)) {
      s_basic_text_color = new_color;
      persist_write_int(PERSIST_KEY_BASIC_TEXT, (int)packed_from_color(new_color));
      apply_basic_colors();
    }
  }

  Tuple *accent_tuple = dict_find(iterator, MESSAGE_KEY_basic_accent_color);
  if (accent_tuple) {
    GColor new_color = parse_hex_color(accent_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_basic_accent_color)) {
      s_basic_accent_color = new_color;
      persist_write_int(PERSIST_KEY_BASIC_ACCENT, (int)packed_from_color(new_color));
      apply_basic_colors();
    }
  }

  Tuple *discrete_bezel_tuple = dict_find(iterator, MESSAGE_KEY_discrete_bezel_color);
  if (discrete_bezel_tuple) {
    GColor new_color = parse_hex_color(discrete_bezel_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_discrete_bezel_color)) {
      s_discrete_bezel_color = new_color;
      persist_write_int(PERSIST_KEY_DISCRETE_BEZEL, (int)packed_from_color(new_color));
      apply_discrete_colors();
    }
  }

  Tuple *discrete_bg_tuple = dict_find(iterator, MESSAGE_KEY_discrete_bg_color);
  if (discrete_bg_tuple) {
    GColor new_color = parse_hex_color(discrete_bg_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_discrete_bg_color)) {
      s_discrete_bg_color = new_color;
      persist_write_int(PERSIST_KEY_DISCRETE_BG, (int)packed_from_color(new_color));
      apply_discrete_colors();
    }
  }

  Tuple *discrete_text_tuple = dict_find(iterator, MESSAGE_KEY_discrete_text_color);
  if (discrete_text_tuple) {
    GColor new_color = parse_hex_color(discrete_text_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_discrete_text_color)) {
      s_discrete_text_color = new_color;
      persist_write_int(PERSIST_KEY_DISCRETE_TEXT, (int)packed_from_color(new_color));
      apply_discrete_colors();
    }
  }

  Tuple *discrete_active_tuple = dict_find(iterator, MESSAGE_KEY_discrete_active_color);
  if (discrete_active_tuple) {
    GColor new_color = parse_hex_color(discrete_active_tuple->value->cstring);
    if (packed_from_color(new_color) != packed_from_color(s_discrete_active_color)) {
      s_discrete_active_color = new_color;
      persist_write_int(PERSIST_KEY_DISCRETE_ACTIVE, (int)packed_from_color(new_color));
      apply_discrete_colors();
    }
  }

  Tuple *command_tuple = dict_find(iterator, MESSAGE_KEY_command);
  if (command_tuple) {
    APP_LOG(APP_LOG_LEVEL_DEBUG, "Ack from phone: %s", command_tuple->value->cstring);
  }

  if (s_hello_pending) {
    schedule_hello();
  }

  log_heap("after inbox_received_callback");
}

static void inbox_dropped_callback(AppMessageResult reason, void *context) {
  APP_LOG(APP_LOG_LEVEL_ERROR, "Message dropped: %d", (int)reason);
}

static void window_load(Window *window) {
  log_heap("window_load start");
  switch_ui_style(); // builds whichever style s_ui_style currently indicates
  // A no-op on non-touch platforms. Subscribes for the window's whole
  // lifetime regardless of the current s_touch_mode/s_ui_style/
  // s_discrete_face - those can all change at runtime via AppMessage
  // without a window reload, so the handlers check them on every event
  // rather than this needing to resubscribe on every settings change; it's
  // only called again from inbox_received_callback when s_touch_mode itself
  // changes, to switch which service is actually subscribed.
  apply_touch_mode();

  // Created once here (not scoped to build_basic_ui/build_discrete_ui) so it
  // survives Basic/Discrete switches - show_gesture_hint_card() re-parents it
  // to the top of the root layer on every trigger.
  Layer *window_layer = window_get_root_layer(s_window);
  GRect bounds = layer_get_bounds(window_layer);
  s_hint_card_layer = layer_create(hint_card_frame(bounds, false));
  layer_set_update_proc(s_hint_card_layer, hint_card_update_proc);
  layer_set_hidden(s_hint_card_layer, true);
  layer_add_child(window_layer, s_hint_card_layer);

#if defined(PBL_TOUCH)
  // Also created once here, full-screen, and kept topmost by
  // switch_ui_style() re-raising it above whichever container it just
  // (re)built.
  s_swipe_overlay_layer = layer_create(bounds);
  layer_set_update_proc(s_swipe_overlay_layer, swipe_overlay_update_proc);
  layer_set_hidden(s_swipe_overlay_layer, true);
  layer_add_child(window_layer, s_swipe_overlay_layer);

  // Child of the overlay (not window_layer) so hiding/showing the overlay
  // cascades to this automatically. Initial frame is irrelevant -
  // swipe_overlay_update_proc repositions it every redraw.
  s_swipe_number_white_layer = layer_create(bounds);
  layer_set_update_proc(s_swipe_number_white_layer, swipe_overlay_white_update_proc);
  layer_add_child(s_swipe_overlay_layer, s_swipe_number_white_layer);
#endif

  log_heap("window_load end");
}

static void window_unload(Window *window) {
#if defined(PBL_TOUCH)
  accel_tap_service_unsubscribe();
  touch_service_unsubscribe();
  if (s_swipe_fade_anim) {
    animation_unschedule(s_swipe_fade_anim);
    animation_destroy(s_swipe_fade_anim);
    s_swipe_fade_anim = NULL;
  }
  layer_destroy(s_swipe_number_white_layer);
  s_swipe_number_white_layer = NULL;
  layer_destroy(s_swipe_overlay_layer);
  s_swipe_overlay_layer = NULL;
#endif
  teardown_basic_ui();
  teardown_discrete_ui();

  layer_destroy(s_hint_card_layer);
  s_hint_card_layer = NULL;
}

static void init(void) {
  log_heap("init start");

  s_ui_style = persist_exists(PERSIST_KEY_UI_STYLE)
    ? persist_read_int(PERSIST_KEY_UI_STYLE)
    : UI_STYLE_BASIC;

  s_basic_bg_color = persist_exists(PERSIST_KEY_BASIC_BG)
    ? color_from_packed(persist_read_int(PERSIST_KEY_BASIC_BG))
    : GColorWhite;
  s_basic_text_color = persist_exists(PERSIST_KEY_BASIC_TEXT)
    ? color_from_packed(persist_read_int(PERSIST_KEY_BASIC_TEXT))
    : GColorBlack;
  // Defaults match the "Lovense pink" preset, so a fresh install (before
  // the phone ever resends colors, and before Settings has been opened)
  // already looks like that preset rather than an arbitrary placeholder.
  s_basic_accent_color = persist_exists(PERSIST_KEY_BASIC_ACCENT)
    ? color_from_packed(persist_read_int(PERSIST_KEY_BASIC_ACCENT))
    : parse_hex_color("#ff2d89");

  s_discrete_bezel_color = persist_exists(PERSIST_KEY_DISCRETE_BEZEL)
    ? color_from_packed(persist_read_int(PERSIST_KEY_DISCRETE_BEZEL))
    : parse_hex_color("#ff2d89");
  s_discrete_bg_color = persist_exists(PERSIST_KEY_DISCRETE_BG)
    ? color_from_packed(persist_read_int(PERSIST_KEY_DISCRETE_BG))
    : GColorWhite;
  s_discrete_text_color = persist_exists(PERSIST_KEY_DISCRETE_TEXT)
    ? color_from_packed(persist_read_int(PERSIST_KEY_DISCRETE_TEXT))
    : GColorBlack;
  s_discrete_active_color = persist_exists(PERSIST_KEY_DISCRETE_ACTIVE)
    ? color_from_packed(persist_read_int(PERSIST_KEY_DISCRETE_ACTIVE))
    : parse_hex_color("#ff2d89"); // Lovense pink, per Lovense's own site

  s_discrete_face = persist_exists(PERSIST_KEY_DISCRETE_FACE)
    ? persist_read_int(PERSIST_KEY_DISCRETE_FACE)
    : DISCRETE_FACE_ANALOG;
  s_battery_source = persist_exists(PERSIST_KEY_BATTERY_SOURCE)
    ? persist_read_int(PERSIST_KEY_BATTERY_SOURCE)
    : BATTERY_SOURCE_WATCH;
  s_secondary_display = persist_exists(PERSIST_KEY_SECONDARY_DISPLAY)
    ? persist_read_int(PERSIST_KEY_SECONDARY_DISPLAY)
    : SECONDARY_DISPLAY_DATE;
  s_touch_mode = persist_exists(PERSIST_KEY_TOUCH_MODE)
    ? persist_read_int(PERSIST_KEY_TOUCH_MODE)
    : TOUCH_MODE_ACCEL;
  s_auto_timeout_minutes = persist_exists(PERSIST_KEY_AUTO_TIMEOUT)
    ? persist_read_int(PERSIST_KEY_AUTO_TIMEOUT)
    : 3;
  s_link_mode = persist_exists(PERSIST_KEY_LINK_MODE)
    ? persist_read_int(PERSIST_KEY_LINK_MODE)
    : LINK_MODE_WIFI;
  s_both_mode = persist_exists(PERSIST_KEY_BOTH_MODE)
    ? persist_read_int(PERSIST_KEY_BOTH_MODE)
    : BOTH_MODE_SAME;
  s_tz_offset_minutes = persist_exists(PERSIST_KEY_TZ_OFFSET)
    ? persist_read_int(PERSIST_KEY_TZ_OFFSET)
    : 0; // GMT
  s_gmt_24h = persist_exists(PERSIST_KEY_GMT_24H) && persist_read_bool(PERSIST_KEY_GMT_24H);
  if (persist_exists(PERSIST_KEY_MOTOR_LABELS)) {
    persist_read_string(PERSIST_KEY_MOTOR_LABELS, s_motor_labels, sizeof(s_motor_labels));
  }

  recompute_basic_pattern_color();
  recompute_discrete_muted();

  s_window = window_create();
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = window_load,
    .unload = window_unload,
  });

  app_message_register_inbox_received(inbox_received_callback);
  app_message_register_inbox_dropped(inbox_dropped_callback);
  app_message_open(APP_MESSAGE_INBOX_SIZE, APP_MESSAGE_OUTBOX_SIZE);
  schedule_hello();

  log_heap("init end");
  window_stack_push(s_window, true);
}

static void deinit(void) {
  // Full stop for safety when the app closes, regardless of whether we were
  // paused or active.
  send_command_msg("stop", 0);
  if (s_hello_timer) {
    app_timer_cancel(s_hello_timer);
  }
  if (s_idle_timer) {
    app_timer_cancel(s_idle_timer);
  }
  if (s_auto_timeout_timer) {
    app_timer_cancel(s_auto_timeout_timer);
  }
  if (s_timeout_warning_timer) {
    app_timer_cancel(s_timeout_warning_timer);
  }
  tick_timer_service_unsubscribe();
  log_heap("deinit start");
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}

/* Copyright 2023 Colin Lam (Ploopy Corporation)
 * Copyright 2020 Christopher Courtney, aka Drashna Jael're  (@drashna) <drashna@live.com>
 * Copyright 2019 Sunjun Kim
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include QMK_KEYBOARD_H

#include "rgblight.h"
#include "printf.h"

#include "../../../common/tmag5273wheel.h"
#include "pointing_device_gestures.h"

/* State variables for wheels. */
uint16_t leftwheel_deadzone_center = 0;
uint16_t rightwheel_deadzone_center = 0;

uint16_t leftwheel_current_position = 0;
uint16_t rightwheel_current_position = 0;
uint32_t last_scroll_time = 0;

/* Layer lighting. The user-selectable layer colours live in RAM so they can be
   changed from VIA; the blinky-only colour stays in flash. */
rgblight_segment_t righty_nav_layer_colour[] = RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_NAVBLUE} );
rgblight_segment_t lefty_nav_layer_colour[]  = RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_NAVGREEN} );
rgblight_segment_t control_layer_colour[]    = RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_RED} );
rgblight_segment_t gesture_layer_colour[]    = RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_GESTUREYELLOW} );
const rgblight_segment_t PROGMEM option_changed_layer_colour[] = RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_OPTIONCHANGED} );

/* Lighting layer definitions. Later layers take precedence, so these
   are defined in the order that they will be displayed in. */
const rgblight_segment_t* const PROGMEM my_rgb_layers[] = RGBLIGHT_LAYERS_LIST(
    righty_nav_layer_colour,
    lefty_nav_layer_colour,
    control_layer_colour,
    gesture_layer_colour,
    option_changed_layer_colour
);

/* Colour layer names. */
enum {
    RIGHTY_NAV_LAYER_COLOUR = 0,
    LEFTY_NAV_LAYER_COLOUR,
    CONTROL_LAYER_COLOUR,
    GESTURE_LAYER_COLOUR,
    OPTION_CHANGED_LAYER_COLOUR    
};

 /* EEPROM memory for the various persistent states that the A+ can have. 
    See eeconfig_init_user() for default values and meanings. */
typedef union {
  uint32_t raw;
  struct {
    bool    left_handed :1;
    bool    horizontal_scroll_arrows :1;
    bool    vertical_scroll_arrows :1;
    bool    drag_scroll_mode :1;
    uint8_t led_brightness: 8;
  };
} user_config_t;

user_config_t user_config;

/* One action per gesture direction, stored after user_config in the user
   EEPROM datablock and configured from VIA. */
static uint8_t gesture_actions[NUM_GESTURE_DIRECTIONS];

/* One hue/saturation pair per user-selectable layer colour, stored after the
   gesture actions. Brightness is shared with the base lighting through
   RGBLIGHT_LAYERS_RETAIN_VAL, so it is not stored per layer. */
typedef struct {
    uint8_t hue;
    uint8_t sat;
} layer_colour_t;

#define LAYER_COLOUR_COUNT 4
static layer_colour_t layer_colours[LAYER_COLOUR_COUNT];

/* Defaults match the historical constants: blue nav, green nav, red control,
   yellow gesture. */
static const layer_colour_t default_layer_colours[LAYER_COLOUR_COUNT] = {
    {180, 220}, /* HSV_NAVBLUE */
    {66, 240},  /* HSV_NAVGREEN */
    {0, 255},   /* HSV_RED */
    {10, 250},  /* HSV_GESTUREYELLOW */
};

/* What each scroll wheel does on each layer. The active layer picks the row, so
   handedness is encoded by the layer itself (layer 0 is the right-handed nav
   layer, layer 1 the mirrored left-handed one) and the mode lookup does not
   depend on user_config.left_handed. */
enum wheel_mode {
    WHEEL_MODE_NONE = 0,
    WHEEL_MODE_V_SCROLL,
    WHEEL_MODE_H_SCROLL,
    WHEEL_MODE_VOLUME,
    WHEEL_MODE_ZOOM,
    WHEEL_MODE_BRIGHTNESS,
    WHEEL_MODE_COUNT /* sentinel, not a valid mode */
};

#define WHEEL_LAYER_COUNT 3
#define WHEEL_COUNT 2

/* Indexed [layer][wheel]; wheel 0 is the left wheel (TMAG5273 D0), wheel 1 the
   right wheel (D1). */
static uint8_t wheel_modes[WHEEL_LAYER_COUNT][WHEEL_COUNT];

/* Defaults reproduce the historical behaviour exactly: right-handed nav has
   left = vertical / right = horizontal, the left-handed nav layer is mirrored,
   and the control layer makes both wheels adjust volume. */
static const uint8_t default_wheel_modes[WHEEL_LAYER_COUNT][WHEEL_COUNT] = {
    {WHEEL_MODE_V_SCROLL, WHEEL_MODE_H_SCROLL}, /* Layer 0: right-handed nav */
    {WHEEL_MODE_H_SCROLL, WHEEL_MODE_V_SCROLL}, /* Layer 1: left-handed nav */
    {WHEEL_MODE_VOLUME,   WHEEL_MODE_VOLUME  }, /* Layer 2: control */
};

/* Runtime scroll-speed configuration. The divisor/tick defaults come from
   tmag5273wheel.h; drag-scroll divisors are stored multiplied by 100 so that
   fractional divisors survive a round trip through VIA and EEPROM. */
typedef struct {
    uint8_t  hires_div_v;
    uint8_t  hires_div_h;
    uint16_t lowres_tick_v;
    uint16_t lowres_tick_h;
    uint16_t lowres_tick_v_macos;
    uint16_t lowres_tick_h_macos;
    uint16_t volume_tick;
    uint16_t drag_div_h;
    uint16_t drag_div_v;
    uint16_t drag_div_macos;
} scroll_speed_t;

static scroll_speed_t scroll_speed;

static const scroll_speed_t default_scroll_speed = {
    .hires_div_v         = TMAG5273_VERTICAL_WHEEL_SPEED_DIV,
    .hires_div_h         = TMAG5273_HORIZONAL_WHEEL_SPEED_DIV,
    .lowres_tick_v       = TMAG5273_LOWRES_TICK_SIZE,
    .lowres_tick_h       = TMAG5273_LOWRES_TICK_SIZE,
    .lowres_tick_v_macos = TMAG5273_LOWRES_TICK_SIZE_MACOS,
    .lowres_tick_h_macos = TMAG5273_LOWRES_TICK_SIZE_MACOS,
    .volume_tick         = TMAG5273_VOLUME_SCROLL_TICK_SIZE,
    .drag_div_h          = (uint16_t)(PLOOPY_DRAGSCROLL_DIVISOR_H * 100.0f + 0.5f),
    .drag_div_v          = (uint16_t)(PLOOPY_DRAGSCROLL_DIVISOR_V * 100.0f + 0.5f),
    .drag_div_macos      = (uint16_t)(PLOOPY_DRAGSCROLL_DIVISOR_MACOS * 100.0f + 0.5f),
};

/* Speed preset selected by PKC_BLINKY_SCROLL_SPEED. The stored value is an
   index into this table; the multiplier is num/den, so the effective speed is
   base * den / num (a larger divisor or tick means slower scrolling). */
typedef struct {
    uint8_t num;
    uint8_t den;
} scroll_preset_t;

#define SCROLL_PRESET_COUNT 4
static const scroll_preset_t scroll_presets[SCROLL_PRESET_COUNT] = {
    {1, 4}, /* 1/4 speed */
    {1, 2}, /* 1/2 speed */
    {1, 1}, /* 1x */
    {2, 1}, /* 2x */
};

#define SCROLL_PRESET_DEFAULT 2 /* 1x, i.e. no change from the base speeds */
static uint8_t scroll_speed_preset;

/* Lighting effect shown on the normal (nav) layer, selectable from VIA. "Solid"
   keeps the historical behaviour: the flat per-handedness nav colour. Every
   other value maps to a built-in rgblight animation, which is tinted with the
   nav colour (see apply_layer_lighting). The control, gesture and blink layers
   keep their solid indicator colours regardless of this setting. */
enum lighting_effect {
    LIGHTING_SOLID = 0,
    LIGHTING_BREATHING,
    LIGHTING_RAINBOW_MOOD,
    LIGHTING_RAINBOW_SWIRL,
    LIGHTING_SNAKE,
    LIGHTING_KNIGHT,
    LIGHTING_TWINKLE,
    LIGHTING_COUNT /* sentinel, not a valid effect */
};

static uint8_t lighting_effect;

#define GESTURE_ACTION_OFFSET sizeof(user_config_t)
#define LAYER_COLOUR_OFFSET (GESTURE_ACTION_OFFSET + sizeof(gesture_actions))
#define WHEEL_MODE_OFFSET (LAYER_COLOUR_OFFSET + sizeof(layer_colours))
#define SCROLL_SPEED_OFFSET (WHEEL_MODE_OFFSET + sizeof(wheel_modes))
#define SCROLL_PRESET_OFFSET (SCROLL_SPEED_OFFSET + sizeof(scroll_speed))
#define LIGHTING_EFFECT_OFFSET (SCROLL_PRESET_OFFSET + sizeof(scroll_speed_preset))

_Static_assert(sizeof(user_config_t) == 4, "user_config_t must remain 4 bytes");
_Static_assert(sizeof(scroll_speed_t) == 18, "scroll_speed_t layout changed");
_Static_assert(sizeof(user_config_t) + sizeof(gesture_actions) + sizeof(layer_colours) + sizeof(wheel_modes) + sizeof(scroll_speed) + sizeof(scroll_speed_preset) + sizeof(lighting_effect) == EECONFIG_USER_DATA_SIZE, "user datablock size does not match config.h");

/* Clamp loaded values so corrupted EEPROM cannot cause a divide by zero or an
   out-of-range mode. */
static void sanitize_scroll_config(void) {
    for (uint8_t layer = 0; layer < WHEEL_LAYER_COUNT; layer++) {
        for (uint8_t wheel = 0; wheel < WHEEL_COUNT; wheel++) {
            if (wheel_modes[layer][wheel] >= WHEEL_MODE_COUNT) {
                wheel_modes[layer][wheel] = WHEEL_MODE_NONE;
            }
        }
    }
    if (scroll_speed_preset >= SCROLL_PRESET_COUNT) {
        scroll_speed_preset = SCROLL_PRESET_DEFAULT;
    }
    if (scroll_speed.hires_div_v < 1) scroll_speed.hires_div_v = 1;
    if (scroll_speed.hires_div_h < 1) scroll_speed.hires_div_h = 1;
    if (scroll_speed.lowres_tick_v < 1) scroll_speed.lowres_tick_v = 1;
    if (scroll_speed.lowres_tick_h < 1) scroll_speed.lowres_tick_h = 1;
    if (scroll_speed.lowres_tick_v_macos < 1) scroll_speed.lowres_tick_v_macos = 1;
    if (scroll_speed.lowres_tick_h_macos < 1) scroll_speed.lowres_tick_h_macos = 1;
    if (scroll_speed.volume_tick < 1) scroll_speed.volume_tick = 1;
    if (scroll_speed.drag_div_h < 1) scroll_speed.drag_div_h = 1;
    if (scroll_speed.drag_div_v < 1) scroll_speed.drag_div_v = 1;
    if (scroll_speed.drag_div_macos < 1) scroll_speed.drag_div_macos = 1;
}

static void load_user_datablock(void) {
    eeconfig_read_user_datablock(&user_config, 0, sizeof(user_config));
    eeconfig_read_user_datablock(gesture_actions, GESTURE_ACTION_OFFSET, sizeof(gesture_actions));
    eeconfig_read_user_datablock(layer_colours, LAYER_COLOUR_OFFSET, sizeof(layer_colours));
    eeconfig_read_user_datablock(wheel_modes, WHEEL_MODE_OFFSET, sizeof(wheel_modes));
    eeconfig_read_user_datablock(&scroll_speed, SCROLL_SPEED_OFFSET, sizeof(scroll_speed));
    eeconfig_read_user_datablock(&scroll_speed_preset, SCROLL_PRESET_OFFSET, sizeof(scroll_speed_preset));
    eeconfig_read_user_datablock(&lighting_effect, LIGHTING_EFFECT_OFFSET, sizeof(lighting_effect));
    sanitize_scroll_config();
    if (lighting_effect >= LIGHTING_COUNT) {
        lighting_effect = LIGHTING_SOLID;
    }
}

static void save_user_config(void) {
    eeconfig_update_user_datablock(&user_config, 0, sizeof(user_config));
}

static void save_gesture_actions(void) {
    eeconfig_update_user_datablock(gesture_actions, GESTURE_ACTION_OFFSET, sizeof(gesture_actions));
}

static void save_layer_colours(void) {
    eeconfig_update_user_datablock(layer_colours, LAYER_COLOUR_OFFSET, sizeof(layer_colours));
}

static void save_wheel_modes(void) {
    eeconfig_update_user_datablock(wheel_modes, WHEEL_MODE_OFFSET, sizeof(wheel_modes));
}

static void save_scroll_speed(void) {
    eeconfig_update_user_datablock(&scroll_speed, SCROLL_SPEED_OFFSET, sizeof(scroll_speed));
}

static void save_scroll_preset(void) {
    eeconfig_update_user_datablock(&scroll_speed_preset, SCROLL_PRESET_OFFSET, sizeof(scroll_speed_preset));
}

static void save_scroll_config(void) {
    save_wheel_modes();
    save_scroll_speed();
    save_scroll_preset();
}

static void save_lighting_effect(void) {
    eeconfig_update_user_datablock(&lighting_effect, LIGHTING_EFFECT_OFFSET, sizeof(lighting_effect));
}

/* Copy the stored layer colours into the LED segments and request a repaint. */
static void apply_layer_colours(void) {
    righty_nav_layer_colour[0].hue = layer_colours[0].hue;
    righty_nav_layer_colour[0].sat = layer_colours[0].sat;
    lefty_nav_layer_colour[0].hue  = layer_colours[1].hue;
    lefty_nav_layer_colour[0].sat  = layer_colours[1].sat;
    control_layer_colour[0].hue    = layer_colours[2].hue;
    control_layer_colour[0].sat    = layer_colours[2].sat;
    gesture_layer_colour[0].hue    = layer_colours[3].hue;
    gesture_layer_colour[0].sat    = layer_colours[3].sat;

    /* Nudge rgblight to rewrite the layer buffer on its next task. */
    rgblight_set_layer_state(RIGHTY_NAV_LAYER_COLOUR, rgblight_get_layer_state(RIGHTY_NAV_LAYER_COLOUR));
}

/* Add custom keycodes for control layer. */
enum my_keycodes {
  PKC_TGL_MIRROR = QK_KB_2,
  PKC_TGL_VERT_SCRL,
  PKC_TGL_HORIZ_SCRL,
  PKC_TGL_DRAG_SCRL,
  PKC_GESTURE,
  PKC_DRAG_SCROLL,
  PKC_ADJUST_LED_BRIGHTNESS,
  PKC_BLINKY_DPI_CONFIG,
  PKC_TGL_CONTROL,
  PKC_BLINKY_SCROLL_SPEED
};

/* Gesture action ids, as stored per direction and shown in the VIA menu. */
enum gesture_action {
    GESTURE_ACTION_NONE = 0,
    GESTURE_ACTION_NEXT_DESKTOP,
    GESTURE_ACTION_PASTE,
    GESTURE_ACTION_COPY,
    GESTURE_ACTION_CUT,
    GESTURE_ACTION_PREV_DESKTOP,
    GESTURE_ACTION_UNDO,
    GESTURE_ACTION_PLAY_PAUSE,
    GESTURE_ACTION_REDO,
    GESTURE_ACTION_VOLUME_UP,
    GESTURE_ACTION_VOLUME_DOWN,
    GESTURE_ACTION_MUTE,
    GESTURE_ACTION_MISSION_CONTROL,
    GESTURE_ACTION_COUNT /* sentinel, not a valid action */
};

/* Default gesture actions, ordered to match the gesture direction indices. */
static const uint8_t default_gesture_actions[NUM_GESTURE_DIRECTIONS] = {
    GESTURE_ACTION_NEXT_DESKTOP,
    GESTURE_ACTION_PASTE,
    GESTURE_ACTION_COPY,
    GESTURE_ACTION_CUT,
    GESTURE_ACTION_PREV_DESKTOP,
    GESTURE_ACTION_UNDO,
    GESTURE_ACTION_PLAY_PAUSE,
    GESTURE_ACTION_REDO
};

/* Layer names. */
enum {
    LAYER_NAV_RIGHT_HANDED = 0,
    LAYER_NAV_LEFT_HANDED,
    LAYER_CONTROL
};

/* Send the platform-appropriate clipboard-style chord: Cmd on macOS,
   Ctrl elsewhere. Used for Cut/Copy/Paste/Undo. */
static void tap_ctrl_or_gui(uint16_t keycode) {
    if ( detected_host_os() == OS_MACOS ) {
        tap_code16( G(keycode) );
    }
    else {
        tap_code16( C(keycode) );
    }
}

/* Execute a gesture action. The built-in actions adapt to the host OS. */
static void run_gesture_action(uint8_t action) {
    switch (action) {
        case GESTURE_ACTION_NEXT_DESKTOP: /* East, Next Virtual Desktop. */
            /* On Windows, send CTRL + LGUI + RIGHT. */
            if ( detected_host_os() == OS_WINDOWS ) {
                tap_code16( LCG( KC_RIGHT ) );
            }
            /* On Linux, send CTRL + ALT + RIGHT. */
            else if( detected_host_os() == OS_LINUX ) {
                tap_code16( LCA( KC_RIGHT ) );
            }
            /* On MacOs, send Control + RIGHT. */
            else {
                tap_code16( LCTL( KC_RIGHT ) );
            }
            break;
        case GESTURE_ACTION_PASTE: /* South-East, Paste. */
            tap_ctrl_or_gui( KC_V );
            break;
        case GESTURE_ACTION_COPY: /* South, Copy. */
            tap_ctrl_or_gui( KC_C );
            break;
        case GESTURE_ACTION_CUT: /* South-West, Cut. */
            tap_ctrl_or_gui( KC_X );
            break;
        case GESTURE_ACTION_PREV_DESKTOP: /* West, Previous Virtual Desktop. */
            /* On Windows, send CTRL + LGUI + LEFT. */
            if ( detected_host_os() == OS_WINDOWS ) {
                tap_code16( LCG( KC_LEFT ) );
            }
            /* On Linux, send CTRL + ALT + LEFT. */
            else if( detected_host_os() == OS_LINUX ) {
                tap_code16( LCA( KC_LEFT ) );
            }
            /* On MacOs, send Control + LEFT. */
            else {
                tap_code16( LCTL( KC_LEFT ) );
            }
            break;
        case GESTURE_ACTION_UNDO: /* North-West, Undo. */
            tap_ctrl_or_gui( KC_Z );
            break;
        case GESTURE_ACTION_PLAY_PAUSE: /* North, Play/Pause Audio. */
            tap_code16( KC_MEDIA_PLAY_PAUSE );
            break;
        case GESTURE_ACTION_REDO: /* North-East, Redo. */
            /* On Windows/Linux, send CTRL + Y. */
            if ( detected_host_os() == OS_WINDOWS || detected_host_os() == OS_LINUX ) {
                tap_code16( C(KC_Y) );
            }
            /* On MacOs, send CMD + SHIFT + Z. */
            else {
                register_code(KC_LCMD);
                register_code(KC_LSFT);
                tap_code(KC_Z);
                unregister_code(KC_LCMD);
                unregister_code(KC_LSFT);
            }
            break;
        case GESTURE_ACTION_VOLUME_UP: /* Volume Up. */
            tap_code16( KC_AUDIO_VOL_UP );
            break;
        case GESTURE_ACTION_VOLUME_DOWN: /* Volume Down. */
            tap_code16( KC_AUDIO_VOL_DOWN );
            break;
        case GESTURE_ACTION_MUTE: /* Mute. */
            tap_code16( KC_AUDIO_MUTE );
            break;
        case GESTURE_ACTION_MISSION_CONTROL: /* Mission Control (macOS: Control + Up). */
            tap_code16( LCTL( KC_UP ) );
            break;
        default:
            break;
    }
}

/* Use the action configured in VIA for this gesture direction, and blink when
   a gesture is processed. */
void pointing_device_gestures_trigger(uint8_t direction) {
    if (direction < NUM_GESTURE_DIRECTIONS) {
        uint8_t action = gesture_actions[direction];
        if (action != GESTURE_ACTION_NONE) {
            run_gesture_action(action);
        }
    }

    /* Flash light to indicate successful gesture processing. */
    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
}

/* Mouse gestures keymap. Since we cannot use custom keycodes in this array and
   we've overridden the function that uses it, we define this here with
   KC_NO (no action) to prevent a compiler error. See pointing_device_gestures_trigger()
   for what the gestures actually do. */
const uint16_t PROGMEM pointing_device_gestures[NUM_GESTURE_DIRECTIONS] =
    GESTURES_CARDINAL_AND_ORDINAL_DIRECTIONS( KC_NO, KC_NO, KC_NO, KC_NO, KC_NO, KC_NO, KC_NO, KC_NO );

/* Keymap. */
const uint16_t PROGMEM keymaps[][MATRIX_ROWS][MATRIX_COLS] = {
    // Base layer with all of the mouse-related stuff for everyday use.
    [LAYER_NAV_RIGHT_HANDED] = LAYOUT(  MS_BTN4, MS_BTN5, PKC_DRAG_SCROLL, MS_BTN2, 
                                        MS_BTN1, MS_BTN3, 
                                        PKC_GESTURE, PKC_TGL_CONTROL ),
    // Mirror-image of right-handed layout for lefties.
    [LAYER_NAV_LEFT_HANDED] = LAYOUT(   MS_BTN2, PKC_DRAG_SCROLL, MS_BTN4, MS_BTN5, 
                                        MS_BTN3, MS_BTN1, 
                                        PKC_TGL_CONTROL, PKC_GESTURE ),
    // Layer for all of the customization options.
    [LAYER_CONTROL] = LAYOUT(           PKC_BLINKY_DPI_CONFIG, PKC_ADJUST_LED_BRIGHTNESS, PKC_TGL_VERT_SCRL, PKC_TGL_HORIZ_SCRL,
                                        PKC_TGL_MIRROR, PKC_TGL_DRAG_SCRL, 
                                        PKC_TGL_CONTROL, PKC_TGL_CONTROL )
};

/* Map a stored lighting effect to its rgblight mode. */
static uint8_t lighting_mode_for(uint8_t effect) {
    switch (effect) {
        case LIGHTING_BREATHING:     return RGBLIGHT_MODE_BREATHING;
        case LIGHTING_RAINBOW_MOOD:  return RGBLIGHT_MODE_RAINBOW_MOOD;
        case LIGHTING_RAINBOW_SWIRL: return RGBLIGHT_MODE_RAINBOW_SWIRL;
        case LIGHTING_SNAKE:         return RGBLIGHT_MODE_SNAKE;
        case LIGHTING_KNIGHT:        return RGBLIGHT_MODE_KNIGHT;
        case LIGHTING_TWINKLE:       return RGBLIGHT_MODE_TWINKLE;
        default:                     return RGBLIGHT_MODE_STATIC_LIGHT;
    }
}

/* Apply the lighting for the active layer. The nav layers either show their
   solid colour (LIGHTING_SOLID) or run the selected effect tinted with that
   colour; the control layer always shows its solid indicator. Layer segments
   always win over an effect (rgblight_layers_write runs after the effect paints
   in rgblight_set), so the nav segment is disabled whenever an effect is
   active. */
static void apply_layer_lighting(uint8_t layer) {
    bool solid  = (lighting_effect == LIGHTING_SOLID);
    bool righty = (layer == LAYER_NAV_RIGHT_HANDED);
    bool lefty  = (layer == LAYER_NAV_LEFT_HANDED);
    bool nav    = righty || lefty;

    rgblight_set_layer_state(RIGHTY_NAV_LAYER_COLOUR, righty && solid);
    rgblight_set_layer_state(LEFTY_NAV_LAYER_COLOUR, lefty && solid);
    rgblight_set_layer_state(CONTROL_LAYER_COLOUR, layer == LAYER_CONTROL);

    if (nav && !solid) {
        const layer_colour_t *colour = lefty ? &layer_colours[1] : &layer_colours[0];
        /* Set the tint while in static mode, then switch to the effect, so the
           hue is not ignored by the rainbow modes. */
        rgblight_mode_noeeprom(RGBLIGHT_MODE_STATIC_LIGHT);
        rgblight_sethsv_noeeprom(colour->hue, colour->sat, rgblight_get_val());
        rgblight_mode_noeeprom(lighting_mode_for(lighting_effect));
    } else {
        rgblight_mode_noeeprom(RGBLIGHT_MODE_STATIC_LIGHT);
    }
}

/* Called whenever layers are modified. */
layer_state_t layer_state_set_user(layer_state_t state) {
    apply_layer_lighting(get_highest_layer(state));
    return state;
}

/* Set sane defaults when EEPROM is reset. */
void eeconfig_init_user(void) {

    user_config.raw = 0;

    user_config.left_handed = false;                // Right-handed.
    user_config.horizontal_scroll_arrows = false;   // False = Scroll events, True = left/right arrows.
    user_config.vertical_scroll_arrows = false;     // False = Scroll events, True = up/down arrows.
    user_config.drag_scroll_mode = false;           // Hold to activate.
    user_config.led_brightness = 4;                 // Brightest mode by default.

    for (uint8_t i = 0; i < NUM_GESTURE_DIRECTIONS; i++) {
        gesture_actions[i] = default_gesture_actions[i];
    }

    for (uint8_t i = 0; i < LAYER_COLOUR_COUNT; i++) {
        layer_colours[i] = default_layer_colours[i];
    }

    for (uint8_t layer = 0; layer < WHEEL_LAYER_COUNT; layer++) {
        for (uint8_t wheel = 0; wheel < WHEEL_COUNT; wheel++) {
            wheel_modes[layer][wheel] = default_wheel_modes[layer][wheel];
        }
    }

    scroll_speed        = default_scroll_speed;
    scroll_speed_preset = SCROLL_PRESET_DEFAULT;

    lighting_effect = LIGHTING_SOLID;

    save_user_config();
    save_gesture_actions();
    save_layer_colours();
    save_scroll_config();
    save_lighting_effect();
}

void keyboard_pre_init_user(void) {

    /* Set up GPIO for both TMAG sensors. */
    gpio_set_pin_output_push_pull(TMAG5273_D0_PWR_PIN);
    gpio_set_pin_output_push_pull(TMAG5273_D1_PWR_PIN);
    gpio_write_pin_low(TMAG5273_D0_PWR_PIN);
    gpio_write_pin_low(TMAG5273_D1_PWR_PIN);

}

void keyboard_post_init_user(void) {
    /* ============================ Debug Setup ============================ */

    /* If you turn these on, also uncomment CONSOLE_ENABLE = yes in
       post_rules.mk! */
    //debug_enable = true;
    //debug_matrix=true;
    //debug_keyboard=true;
    //debug_mouse=true;

    /* ========================== Scroll Wheel Setup ======================= */

    /* Start up the two wheels. */
    tmag5273_init();

    /* Init TMAG5273 D0 (left wheel) */
    gpio_write_pin_high(TMAG5273_D0_PWR_PIN);
    wait_us(370);  // TMAG tstart_power_up, plus 100us margin
    tmag5273_init_device(TMAG5273_D0_I2C_ADDRESS);
    wait_ms(20);
    leftwheel_current_position = tmag5273_get_angle(TMAG5273_D0_I2C_ADDRESS);
    leftwheel_deadzone_center = leftwheel_current_position;


    /* Init TMAG5273 D1 (right wheel) */
    gpio_write_pin_high(TMAG5273_D1_PWR_PIN);
    wait_us(370);  // TMAG tstart_power_up, plus 100us margin
    tmag5273_init_device(TMAG5273_D1_I2C_ADDRESS);
    wait_ms(20);
    rightwheel_current_position = tmag5273_get_angle(TMAG5273_D1_I2C_ADDRESS);
    rightwheel_deadzone_center = rightwheel_current_position;


    /* =================== Persistent Configuration Setup ================== */

    /* Load up configuration details from the EEPROM. */
    if (!eeconfig_is_user_datablock_valid()) {
        eeconfig_init_user();
    }
    load_user_datablock();

    /* Push the stored layer colours into the LED segments. */
    apply_layer_colours();

    /* Set the startup layer based on handed-ness. */
    if( user_config.left_handed ) {
        layer_on(LAYER_NAV_LEFT_HANDED);
    }


    /* ============================ Lighting Setup ========================= */

    /* Enable the LED layers. */
    rgblight_layers = my_rgb_layers;

    /* Enable RGB lighting for layer indicators. */
    rgblight_enable_noeeprom();
    rgblight_mode_noeeprom(RGBLIGHT_MODE_STATIC_LIGHT);

    /* Set an initial colour to establish a baseline brightness for the RGB layers. */
    rgblight_sethsv(0, 0, RGBLIGHT_VAL_STEP * user_config.led_brightness);

    /* Apply the stored normal-layer effect (or solid colour) for the start layer. */
    apply_layer_lighting(get_highest_layer(layer_state));
}  

bool process_record_user(uint16_t keycode, keyrecord_t* record) {
    switch (keycode) {
        case PKC_TGL_MIRROR:
            if (record->event.pressed) {
                /* Toggle handed-ness, record new state to EEPROM. */
                user_config.left_handed ^= 1;
                save_user_config();

                /* Activate the correct navigation layer and blink the LEDs. */
                if( user_config.left_handed ) {
                    dprintf( "Lefty nav mode.\n");
                    layer_on(LAYER_NAV_LEFT_HANDED);
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                }
                else {
                    dprintf( "Righty nav mode.\n");
                    layer_off(LAYER_NAV_LEFT_HANDED);
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                }
            }
            return true;
        case PKC_TGL_VERT_SCRL:
            if (record->event.pressed) {
                user_config.vertical_scroll_arrows ^= 1;
                save_user_config();

                if( user_config.vertical_scroll_arrows ) {
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                    dprintf("Vert. scroll = arrows.\n");
                }
                else {
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                    dprintf("Vert. scroll = scroll events.\n");
                }
            }
            return true;
        case PKC_TGL_HORIZ_SCRL:
            if (record->event.pressed) {
                user_config.horizontal_scroll_arrows ^= 1;
                save_user_config();

                if( user_config.horizontal_scroll_arrows ) {
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                    dprintf("Horiz. scroll = arrows.\n");
                }
                else {
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                    dprintf("Horiz. scroll = scroll events.\n");
                }
            }
            return true;
        case PKC_TGL_DRAG_SCRL:
            if (record->event.pressed) {
                user_config.drag_scroll_mode ^= 1;
                save_user_config();

                if( user_config.drag_scroll_mode ) {
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                    dprintf("Drag scroll: toggle to activate.\n");
                }
                else {
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                    dprintf("Drag scroll: hold to activate.\n");
                }
            }
            return true;
        case PKC_GESTURE:
            if (record->event.pressed) {
                /* Send correct gesture mode activation based on preference. */
                pointing_device_gestures_start();
                rgblight_set_layer_state(GESTURE_LAYER_COLOUR, true);
            }
            /* Switch is released. */
            else {
                pointing_device_gestures_end();
                rgblight_set_layer_state(GESTURE_LAYER_COLOUR, false);
            }
            return true; 
        case PKC_DRAG_SCROLL:
            if( user_config.drag_scroll_mode ) {
                if (record->event.pressed) {
                    toggle_drag_scroll();
                }
            }
            /* Press and hold mode. */
            else {
                is_drag_scroll = record->event.pressed;
            }
            return true;
        case PKC_ADJUST_LED_BRIGHTNESS:
            /* Increase brightness in RGBLIGHT_VAL_STEP steps. 
               Go to minimum brightness if the max brightness is hit. */
            if (record->event.pressed) {
                if( rgblight_get_val() >= RGBLIGHT_VAL_STEP * 4 ) {
                    rgblight_decrease_val_noeeprom();
                    rgblight_decrease_val_noeeprom();
                    rgblight_decrease_val_noeeprom();
                    user_config.led_brightness = 1;
                    save_user_config();
                }
                else {
                    rgblight_increase_val_noeeprom();
                    user_config.led_brightness += 1;
                    save_user_config();
                }

                dprintf("Adjusted LED brightness. Current brightness = %d/255\n", rgblight_get_val());
            }
            return true;
        case PKC_BLINKY_DPI_CONFIG:
            if (record->event.pressed) {
                cycle_dpi();

                dprintf("DPI changed. Current DPI = %d\n", dpi_array[keyboard_config.dpi_config]);
                rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, keyboard_config.dpi_config + 1);
            }
            return true;
        case PKC_TGL_CONTROL:
            if (!record->event.pressed) {
                layer_invert(LAYER_CONTROL);
            }
            return true;
        case PKC_BLINKY_SCROLL_SPEED:
            if (record->event.pressed) {
                scroll_speed_preset = (scroll_speed_preset + 1) % SCROLL_PRESET_COUNT;
                save_scroll_preset();

                dprintf("Scroll speed preset changed. Current preset = %d\n", scroll_speed_preset);
                rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, scroll_speed_preset + 1);
            }
            return true;
        default:
            return true;
    }
}

/* State variables for the scroll wheels. One accumulator per wheel; a wheel has
   exactly one active mode at a time, so a single accumulator is enough. */
int16_t wheel_scroll_tick[WHEEL_COUNT] = {0, 0};

uint32_t leftwheel_timeout = 0;
uint32_t rightwheel_timeout = 0;

/* Zoom (Ctrl/Cmd + scroll) holds a modifier while the wheel turns and releases
   it once the wheel has been idle for a moment. */
static bool     zoom_active        = false;
static uint32_t zoom_last_activity = 0;

static uint16_t zoom_modifier_keycode(void) {
    return (detected_host_os() == OS_MACOS) ? KC_LCMD : KC_LCTL;
}

static void zoom_release(void) {
    if (zoom_active) {
        unregister_code(zoom_modifier_keycode());
        zoom_active = false;
    }
}

/* Effective speed = configured base scaled by the active preset. The preset is
   a multiplier num/den and a larger divisor or tick means slower scrolling, so
   the effective value is base * den / num, clamped to 1 to avoid a divide by
   zero (or a zero tick) at the fastest preset. */
static uint16_t scroll_preset_scale(uint16_t base) {
    const scroll_preset_t *preset = &scroll_presets[scroll_speed_preset % SCROLL_PRESET_COUNT];
    uint32_t               scaled = ((uint32_t)base * preset->den) / preset->num;
    return (scaled < 1) ? 1 : (uint16_t)scaled;
}

static void tap_on_tick(int16_t *tick, int16_t threshold, uint16_t positive_keycode, uint16_t negative_keycode) {
    if (*tick > threshold) {
        tap_code16(positive_keycode);
        *tick = 0;
    } else if (*tick < -threshold) {
        tap_code16(negative_keycode);
        *tick = 0;
    }
}

/* Emit native scroll for one wheel. axis is 0 for vertical and 1 for
   horizontal. When the matching arrow toggle is on, arrow keys are sent
   instead; otherwise hi-res (Windows/Linux) or ticked low-res (macOS/other)
   scroll is emitted. suppress drops the report contribution while the wheel's
   knob button is held. */
static void process_wheel_scroll(report_mouse_t *mouse_report, uint8_t axis, int16_t delta, int16_t deadzone_distance, int16_t *tick, bool suppress) {
    if (axis == 0 && user_config.vertical_scroll_arrows) {
        *tick += delta;
        tap_on_tick(tick, TMAG5273_VERT_SCROLL_TICK_SIZE, KC_DOWN, KC_UP);
        return;
    }
    if (axis == 1 && user_config.horizontal_scroll_arrows) {
        *tick += delta;
        tap_on_tick(tick, TMAG5273_HORIZ_SCROLL_TICK_SIZE, KC_RIGHT, KC_LEFT);
        return;
    }

    if (detected_host_os() == OS_WINDOWS || detected_host_os() == OS_LINUX) {
        if (deadzone_distance > (TMAG5273_WHEEL_DEADZONE - 10) ||
            deadzone_distance < (-TMAG5273_WHEEL_DEADZONE + 10)) {
            int16_t divisor = scroll_preset_scale(axis == 0 ? scroll_speed.hires_div_v : scroll_speed.hires_div_h);
            if (!suppress) {
                if (axis == 0) {
                    mouse_report->v = -delta / divisor;
                } else {
                    mouse_report->h = delta / divisor;
                }
            }
        }
    } else {
        /* macOS and other OSes: accumulate ticks. macOS turns each tick into a
           whole line, so use its smaller tick size there. */
        int16_t tick_size = axis == 0 ? scroll_speed.lowres_tick_v : scroll_speed.lowres_tick_h;
        if (detected_host_os() == OS_MACOS) {
            tick_size = axis == 0 ? scroll_speed.lowres_tick_v_macos : scroll_speed.lowres_tick_h_macos;
        }
        tick_size = scroll_preset_scale(tick_size);

        *tick += delta;
        if (*tick > tick_size) {
            if (!suppress) {
                if (axis == 0) mouse_report->v = -1; else mouse_report->h = 1;
            }
            *tick = 0;
        } else if (*tick < -tick_size) {
            if (!suppress) {
                if (axis == 0) mouse_report->v = 1; else mouse_report->h = -1;
            }
            *tick = 0;
        }
    }
}

/* Volume / brightness: tap a key once per accumulated tick. */
static void process_wheel_tap(int16_t *tick, int16_t delta, uint16_t threshold, uint16_t positive_keycode, uint16_t negative_keycode) {
    *tick += delta;
    if (*tick > threshold) {
        tap_code16(positive_keycode);
        *tick = 0;
    } else if (*tick < -threshold) {
        tap_code16(negative_keycode);
        *tick = 0;
    }
}

/* Zoom: hold Ctrl (Cmd on macOS) while emitting vertical scroll ticks, then
   release the modifier once the wheel has been idle. */
static void process_wheel_zoom(report_mouse_t *mouse_report, int16_t delta, int16_t *tick, bool suppress) {
    *tick += delta;
    if (*tick > TMAG5273_ZOOM_SCROLL_TICK_SIZE) {
        *tick = 0;
        if (!zoom_active) {
            register_code(zoom_modifier_keycode());
            zoom_active = true;
        }
        zoom_last_activity = timer_read32();
        if (!suppress) mouse_report->v = -1;
    } else if (*tick < -TMAG5273_ZOOM_SCROLL_TICK_SIZE) {
        *tick = 0;
        if (!zoom_active) {
            register_code(zoom_modifier_keycode());
            zoom_active = true;
        }
        zoom_last_activity = timer_read32();
        if (!suppress) mouse_report->v = 1;
    }
}

/* Drag-scroll speed getters override the weak defaults in ploopyco.c so that
   the runtime speed (including the active preset) applies to drag-scroll too. */
static float effective_drag_divisor(uint16_t base_x100) {
    return (float)scroll_preset_scale(base_x100) / 100.0f;
}

float ploopy_dragscroll_divisor_h(void) {
    return effective_drag_divisor(scroll_speed.drag_div_h);
}

float ploopy_dragscroll_divisor_v(void) {
    return effective_drag_divisor(scroll_speed.drag_div_v);
}

float ploopy_dragscroll_divisor_macos(void) {
    return effective_drag_divisor(scroll_speed.drag_div_macos);
}

#ifdef VIA_ENABLE
/* VIA custom value ids, addressed by array index. These must stay in sync with
   the `content` arrays in keyboards/ploopyco/aplus/rev2_001/via.json. */
enum via_gesture_value {
    id_gesture_action = 1,
    id_layer_colour   = 2,
    id_wheel_mode     = 3,
    id_wheel_speed    = 4,
    id_lighting_effect = 5,
};

/* Indices into the scroll-speed block used by the id_wheel_speed control. */
enum scroll_speed_index {
    SPEED_HIRES_DIV_V = 0,
    SPEED_HIRES_DIV_H,
    SPEED_LOWRES_TICK_V,
    SPEED_LOWRES_TICK_H,
    SPEED_LOWRES_TICK_V_MACOS,
    SPEED_LOWRES_TICK_H_MACOS,
    SPEED_VOLUME_TICK,
    SPEED_DRAG_DIV_H,
    SPEED_DRAG_DIV_V,
    SPEED_DRAG_DIV_MACOS,
    SPEED_PRESET,
    SPEED_INDEX_COUNT
};

/* Selectable speed values. A VIA dropdown sends the option index (always a
   single byte), so the firmware maps that index to the real value. Every
   stored default must appear in the matching table. */
static const uint16_t hires_div_options[] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 24, 32, 64};
static const uint16_t tick_options[]      = {80, 120, 160, 200, 240, 320, 400, 480, 640, 800, 960, 1280, 1600, 1920};
static const uint16_t drag_options[]      = {5, 10, 15, 20, 30, 50, 75, 100, 150, 200, 300, 400, 600, 800, 1200, 1600, 2400, 3200};

#define HIRES_DIV_OPTION_COUNT ARRAY_SIZE(hires_div_options)
#define TICK_OPTION_COUNT ARRAY_SIZE(tick_options)
#define DRAG_OPTION_COUNT ARRAY_SIZE(drag_options)

static uint8_t option_index_of(const uint16_t *options, uint8_t count, uint16_t value) {
    for (uint8_t i = 0; i < count; i++) {
        if (options[i] == value) {
            return i;
        }
    }
    return 0;
}

/* Map a dropdown option index to the value stored for the given speed control. */
static void scroll_speed_set_option(uint8_t index, uint8_t sel) {
    switch (index) {
        case SPEED_HIRES_DIV_V:         if (sel < HIRES_DIV_OPTION_COUNT) scroll_speed.hires_div_v = hires_div_options[sel]; break;
        case SPEED_HIRES_DIV_H:         if (sel < HIRES_DIV_OPTION_COUNT) scroll_speed.hires_div_h = hires_div_options[sel]; break;
        case SPEED_LOWRES_TICK_V:       if (sel < TICK_OPTION_COUNT) scroll_speed.lowres_tick_v = tick_options[sel]; break;
        case SPEED_LOWRES_TICK_H:       if (sel < TICK_OPTION_COUNT) scroll_speed.lowres_tick_h = tick_options[sel]; break;
        case SPEED_LOWRES_TICK_V_MACOS: if (sel < TICK_OPTION_COUNT) scroll_speed.lowres_tick_v_macos = tick_options[sel]; break;
        case SPEED_LOWRES_TICK_H_MACOS: if (sel < TICK_OPTION_COUNT) scroll_speed.lowres_tick_h_macos = tick_options[sel]; break;
        case SPEED_VOLUME_TICK:         if (sel < TICK_OPTION_COUNT) scroll_speed.volume_tick = tick_options[sel]; break;
        case SPEED_DRAG_DIV_H:          if (sel < DRAG_OPTION_COUNT) scroll_speed.drag_div_h = drag_options[sel]; break;
        case SPEED_DRAG_DIV_V:          if (sel < DRAG_OPTION_COUNT) scroll_speed.drag_div_v = drag_options[sel]; break;
        case SPEED_DRAG_DIV_MACOS:      if (sel < DRAG_OPTION_COUNT) scroll_speed.drag_div_macos = drag_options[sel]; break;
        case SPEED_PRESET:              if (sel < SCROLL_PRESET_COUNT) scroll_speed_preset = sel; break;
        default: break;
    }
    sanitize_scroll_config();
}

/* Map the stored value for the given speed control back to its dropdown index. */
static uint8_t scroll_speed_get_option(uint8_t index) {
    switch (index) {
        case SPEED_HIRES_DIV_V:         return option_index_of(hires_div_options, HIRES_DIV_OPTION_COUNT, scroll_speed.hires_div_v);
        case SPEED_HIRES_DIV_H:         return option_index_of(hires_div_options, HIRES_DIV_OPTION_COUNT, scroll_speed.hires_div_h);
        case SPEED_LOWRES_TICK_V:       return option_index_of(tick_options, TICK_OPTION_COUNT, scroll_speed.lowres_tick_v);
        case SPEED_LOWRES_TICK_H:       return option_index_of(tick_options, TICK_OPTION_COUNT, scroll_speed.lowres_tick_h);
        case SPEED_LOWRES_TICK_V_MACOS: return option_index_of(tick_options, TICK_OPTION_COUNT, scroll_speed.lowres_tick_v_macos);
        case SPEED_LOWRES_TICK_H_MACOS: return option_index_of(tick_options, TICK_OPTION_COUNT, scroll_speed.lowres_tick_h_macos);
        case SPEED_VOLUME_TICK:         return option_index_of(tick_options, TICK_OPTION_COUNT, scroll_speed.volume_tick);
        case SPEED_DRAG_DIV_H:          return option_index_of(drag_options, DRAG_OPTION_COUNT, scroll_speed.drag_div_h);
        case SPEED_DRAG_DIV_V:          return option_index_of(drag_options, DRAG_OPTION_COUNT, scroll_speed.drag_div_v);
        case SPEED_DRAG_DIV_MACOS:      return option_index_of(drag_options, DRAG_OPTION_COUNT, scroll_speed.drag_div_macos);
        case SPEED_PRESET:              return scroll_speed_preset;
        default:                        return 0;
    }
}

void via_custom_value_command_kb(uint8_t *data, uint8_t length) {
    uint8_t *command_id        = &(data[0]);
    uint8_t *channel_id        = &(data[1]);
    uint8_t *value_id_and_data = &(data[2]);

    (void)length;

    if (*channel_id != id_custom_channel) {
        *command_id = id_unhandled;
        return;
    }

    switch (*command_id) {
        case id_custom_set_value: {
            uint8_t *value_id   = &(value_id_and_data[0]);
            uint8_t *value_data = &(value_id_and_data[1]);
            if (*value_id == id_gesture_action) {
                uint8_t index = value_data[0];
                if (index < NUM_GESTURE_DIRECTIONS && value_data[1] < GESTURE_ACTION_COUNT) {
                    gesture_actions[index] = value_data[1];
                }
            } else if (*value_id == id_layer_colour) {
                uint8_t index = value_data[0];
                if (index < LAYER_COLOUR_COUNT) {
                    layer_colours[index].hue = value_data[1];
                    layer_colours[index].sat = value_data[2];
                    apply_layer_colours();
                    /* Re-tint an active nav-layer effect with the new colour. */
                    apply_layer_lighting(get_highest_layer(layer_state));
                }
            } else if (*value_id == id_wheel_mode) {
                uint8_t index = value_data[0];
                if (index < WHEEL_LAYER_COUNT * WHEEL_COUNT && value_data[1] < WHEEL_MODE_COUNT) {
                    uint8_t layer = index / WHEEL_COUNT;
                    uint8_t wheel = index % WHEEL_COUNT;
                    if (wheel_modes[layer][wheel] != value_data[1]) {
                        wheel_modes[layer][wheel] = value_data[1];
                        /* Drop any stale partial tick so it does not fire in the new mode. */
                        wheel_scroll_tick[wheel] = 0;
                        if (value_data[1] != WHEEL_MODE_ZOOM) {
                            zoom_release();
                        }
                    }
                }
            } else if (*value_id == id_wheel_speed) {
                uint8_t index = value_data[0];
                if (index < SPEED_INDEX_COUNT) {
                    scroll_speed_set_option(index, value_data[1]);
                }
            } else if (*value_id == id_lighting_effect) {
                if (value_data[1] < LIGHTING_COUNT && lighting_effect != value_data[1]) {
                    lighting_effect = value_data[1];
                    apply_layer_lighting(get_highest_layer(layer_state));
                }
            }
            break;
        }
        case id_custom_get_value: {
            uint8_t *value_id   = &(value_id_and_data[0]);
            uint8_t *value_data = &(value_id_and_data[1]);
            if (*value_id == id_gesture_action) {
                uint8_t index = value_data[0];
                value_data[1] = index < NUM_GESTURE_DIRECTIONS ? gesture_actions[index] : GESTURE_ACTION_NONE;
            } else if (*value_id == id_layer_colour) {
                uint8_t index = value_data[0];
                if (index < LAYER_COLOUR_COUNT) {
                    value_data[1] = layer_colours[index].hue;
                    value_data[2] = layer_colours[index].sat;
                }
            } else if (*value_id == id_wheel_mode) {
                uint8_t index = value_data[0];
                value_data[1] = (index < WHEEL_LAYER_COUNT * WHEEL_COUNT)
                                    ? wheel_modes[index / WHEEL_COUNT][index % WHEEL_COUNT]
                                    : WHEEL_MODE_NONE;
            } else if (*value_id == id_wheel_speed) {
                uint8_t index = value_data[0];
                value_data[1] = (index < SPEED_INDEX_COUNT) ? scroll_speed_get_option(index) : 0;
                value_data[2] = 0;
            } else if (*value_id == id_lighting_effect) {
                value_data[1] = lighting_effect;
            }
            break;
        }
        case id_custom_save: {
            save_gesture_actions();
            save_layer_colours();
            save_scroll_config();
            save_lighting_effect();
            break;
        }
        default:
            *command_id = id_unhandled;
            break;
    }
}
#endif

report_mouse_t pointing_device_task_user(report_mouse_t mouse_report) {
    /* Release the zoom modifier once the wheel has been idle long enough. */
    if (zoom_active && timer_elapsed32(zoom_last_activity) > TMAG5273_ZOOM_TIMEOUT) {
        zoom_release();
    }

    // throttle reads
    if (timer_elapsed32(last_scroll_time) > 10) {
        uint16_t leftwheel_rawangle = tmag5273_get_angle(TMAG5273_D0_I2C_ADDRESS);
        uint16_t rightwheel_rawangle = tmag5273_get_angle(TMAG5273_D1_I2C_ADDRESS);

        int16_t leftwheel_deadzone_distance = calculate_deadzone_distance( leftwheel_rawangle, &leftwheel_deadzone_center );
        int16_t rightwheel_deadzone_distance = calculate_deadzone_distance( rightwheel_rawangle, &rightwheel_deadzone_center );

        int16_t leftwheel_delta = calculate_wheel_delta( leftwheel_rawangle, leftwheel_current_position );
        leftwheel_current_position = leftwheel_rawangle;

        int16_t rightwheel_delta = calculate_wheel_delta( rightwheel_rawangle, rightwheel_current_position );
        rightwheel_current_position = rightwheel_rawangle;

        /* If either wheel moved, we reset the timeout counter. Else, we start 
           counting inactivity. */
        if( abs(leftwheel_delta) > 2 ) { 
            leftwheel_timeout = 0;
        }
        else {
            /* Don't increment forever, you'll get rollover. */
            if( leftwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT ) {
                leftwheel_timeout += timer_elapsed32(last_scroll_time);
            }
        }
        if( abs(rightwheel_delta) > 2 ) { 
            rightwheel_timeout = 0; 
        }
        else {
            /* Don't increment forever, you'll get rollover. */
            if( rightwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT ) {
                rightwheel_timeout += timer_elapsed32(last_scroll_time);
            }
        }

        /* Reset the counter so we know when to next perform all this scroll processing. */
        last_scroll_time = timer_read32();

        /* If either of the wheels times out, we move the deadzone window to
           where the position is. This prevents spurious scroll events. */
        if( leftwheel_timeout >= TMAG5273_DEADZONE_PROTECTOR_TIMEOUT && 
            leftwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 2 ) {

            leftwheel_deadzone_center = leftwheel_current_position;
            dprintf("Left wheel timeout, deadzone moved to: %d\n", leftwheel_deadzone_center);
            
            /* Set the timeout to a large number so that we only shift the window once. */
            leftwheel_timeout = TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 4;
        }
        if( rightwheel_timeout >= TMAG5273_DEADZONE_PROTECTOR_TIMEOUT && 
            rightwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 2 ) {

            rightwheel_deadzone_center = rightwheel_current_position;
            dprintf("Right wheel timeout, deadzone moved to: %d\n", rightwheel_deadzone_center);
            
            /* Set the timeout to a large number so that we only shift the window once. */
            rightwheel_timeout = TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 4;
        }

        /* Resolve the mode for each wheel from the active layer and act on the
           accumulated wheel motion. */
        uint8_t layer = get_highest_layer(layer_state);
        if (layer >= WHEEL_LAYER_COUNT) {
            layer = 0;
        }

        for (uint8_t wheel = 0; wheel < WHEEL_COUNT; wheel++) {
            int16_t  delta             = (wheel == 0) ? leftwheel_delta : rightwheel_delta;
            int16_t  deadzone_distance = (wheel == 0) ? leftwheel_deadzone_distance : rightwheel_deadzone_distance;
            int16_t *tick              = &wheel_scroll_tick[wheel];
            /* The knob button next to this wheel suppresses its scroll output. */
            bool     suppress          = matrix_is_on(0, (wheel == 0) ? 6 : 7);
            uint8_t  mode              = wheel_modes[layer][wheel];

            switch (mode) {
                case WHEEL_MODE_V_SCROLL:
                    process_wheel_scroll(&mouse_report, 0, delta, deadzone_distance, tick, suppress);
                    break;
                case WHEEL_MODE_H_SCROLL:
                    process_wheel_scroll(&mouse_report, 1, delta, deadzone_distance, tick, suppress);
                    break;
                case WHEEL_MODE_VOLUME:
                    process_wheel_tap(tick, delta, scroll_speed.volume_tick, KC_VOLU, KC_VOLD);
                    break;
                case WHEEL_MODE_BRIGHTNESS:
                    process_wheel_tap(tick, delta, TMAG5273_BRIGHTNESS_SCROLL_TICK_SIZE, KC_BRIGHTNESS_UP, KC_BRIGHTNESS_DOWN);
                    break;
                case WHEEL_MODE_ZOOM:
                    process_wheel_zoom(&mouse_report, delta, tick, suppress);
                    break;
                default:
                    *tick = 0;
                    break;
            }
        }

    }

    return mouse_report;
}

/*
 * svc_config.h
 *
 * ChronoLink V4 OS -- configuration service (public API)
 *
 * Owns the NVS namespace "config" and provides typed accessors for
 * installation settings, location, calculation parameters, and UI/audio
 * preferences. Does NOT calculate prayer times or drive hardware.
 *
 * Consumer status of the fields in this schema:
 *
 *   Live today (read by an existing consumer):
 *     location_name, latitude, longitude, location_valid,
 *     method, madhab, custom_fajr_angle, custom_isha_angle,
 *     iqamah_offset_min[], jamat[], season
 *       -> svc_prayer_engine_service (adhan_calculator.c, jamat_calculator.c)
 *          and svc_timetable
 *     high_lat_rule, adhan_offset_min[], zawal_buffer_min
 *       -> svc_prayer_engine_service (high-latitude rule, per-prayer adhan
 *          margins, zawal window)
 *     adhan_mode, adhan_volume
 *       -> svc_audio, read LIVE from svc_config at every playback (never
 *          cached at service start) so a flip OFF -> FULL mid-day is heard on
 *          the next adhan; volume is sampled once per playback and handed to
 *          the audio HAL, which applies it as software PCM scaling below a
 *          per-board ceiling (docs/hal.md, "Audio software volume").
 *          See docs/audio-adhan-design.md I1 / H3.
 *     hijri_offset_days, hijri_calc_method
 *       -> svc_config_is_ramadan / svc_config_get_hijri_date, svc_timetable,
 *          svc_http
 *     led_mode, led_color, led_brightness, led_manual_on_min,
 *     led_manual_off_min, led_cycle_enable, led_palette[], led_cycle_period_s
 *       -> svc_led (night-lamp automation, layer 5): OFF/MANUAL/AUTO, the one
 *          user colour, the 0..100 % brightness scale, the MANUAL window, the
 *          palette-cycle switch, the four cycle colours and the loop period.
 *          See docs/night-lamp-design.md.
 *     touch_rotation, touch_mirror_x, touch_mirror_y
 *       -> svc_touch (layer 5): the orientation of the touch panel relative to
 *          the display frame. svc_touch applies them to every coordinate it
 *          publishes on EVENT_TOUCH_INPUT, so a consumer hit-tests in display
 *          space and never sees the panel's own axes. Re-read at runtime (1 Hz),
 *          so a web write takes effect without a reboot. See docs/hil.md.
 *     backlight_percent
 *       -> svc_backlight (layer 5): the LCD backlight level, 0..100 %. Read
 *          once at boot by svc_backlight_start() (the panel would otherwise sit
 *          at the HAL's duty 0, i.e. dark) and written by
 *          svc_backlight_set_percent(), which applies the PWM level and
 *          persists it in one call. This is the ONLY key that changes the
 *          panel brightness today.
 *     face_id, face_paper, face_highlight, face_dial, face_brightness,
 *     face_weather, plus the tools/face1.html contract added 2026-12-06:
 *     face_clock_px, face_card_px, face_time_format, face_micro_labels,
 *     face_iqamah_enable, face_pills_enable, face_jumuah_enable,
 *     face_weather_enable, face_temp_c, face_humidity_pct, face_masjid_label,
 *     face_dial_mode, face_hl_rgb565, face_dial_rgb565, face_lattice_enable,
 *     face_watermark_enable
 *       -> ui_producer (layer 6) feeding components/display_faces: which face
 *          to render (0 = parchment, 1 = classic) and every input its
 *          bake and tick consume -- the palette, the typography caps, the
 *          clock/dial forms, the printed captions and pills, the accent pair
 *          and the chip text. All of them are re-read on ui_producer's 1 Hz
 *          tick, so a web write re-bakes the face without a reboot.
 *          face_brightness scales the PAPER surfaces only -- the panel-level
 *          brightness is backlight_percent above, and the two are unrelated.
 *          The JSON names paper_tone and brightness_pct are aliases over
 *          face_paper and face_brightness (one storage each), and temperature /
 *          humidity are configuration, not a sensor reading: no weather source
 *          exists in this build.
 *          The counts below (SVC_CONFIG_FACE_*) are duplicated from
 *          display_faces.h on purpose: a service must not depend on the
 *          application layer. ui_producer includes both headers and carries a
 *          compile-time check that they still agree.
 *
 *   Stored only (no consumer yet -- persisted so the web UI can save
 *   them and a future component can honor them without a schema change):
 *     brightness_mode        -> a NAMED preset (0 daylight / 1 evening / 2 calm)
 *                               with no consumer: the applied level is the
 *                               numeric backlight_percent above. Do not wire the
 *                               two together until the three names have a
 *                               meaning in percent.
 *     night_lamp_enable      -> full-screen warm fill + low backlight (separate
 *                               PR). This is the LCD night mode and has nothing
 *                               to do with the WS2812B strip: that is led_mode.
 *
 *   Consumed, but not a level of its own:
 *     auto_brightness        -> svc_backlight AUTO mode (2026-12-01). True means
 *                               the panel is driven by the VEML7700 lux curve
 *                               (5 s sample, <= 5 %/s ramp, 3 % deadband,
 *                               10..100 %), and `backlight_percent` becomes the
 *                               level the panel returns to when AUTO is switched
 *                               off. Written through svc_backlight_set_auto().
 *
 * The honest-stub rule (Constitution section 12) forbids returning success
 * from a function that does nothing. It does not forbid storing a value that
 * nothing reads yet. These fields genuinely persist, are genuinely read
 * back, and will genuinely be honored when their consumer lands.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Capacity of location_name including the terminating NUL. */
#define SVC_CONFIG_NAME_MAX 64

/* Calculation method IDs. Values 0..7 match svc_prayer_method_t
   exactly. Moonsighting Committee (6) applies seasonal twilight bounds.
   Custom (7) uses user-provided Fajr/Isha angles. */
typedef enum {
    SVC_CONFIG_METHOD_MWL         = 0,
    SVC_CONFIG_METHOD_ISNA        = 1,
    SVC_CONFIG_METHOD_EGYPTIAN    = 2,
    SVC_CONFIG_METHOD_KARACHI     = 3,
    SVC_CONFIG_METHOD_UMM_AL_QURA = 4,
    SVC_CONFIG_METHOD_JAFARIA      = 5,  /* Shia Ithna-Ashari */
    SVC_CONFIG_METHOD_MOONSIGHTING = 6,
    SVC_CONFIG_METHOD_CUSTOM       = 7,  /* user-editable Fajr/Isha angles */
    SVC_CONFIG_METHOD_COUNT        = 8,
} svc_config_method_t;

typedef enum {
    SVC_CONFIG_MADHAB_STANDARD = 0,
    SVC_CONFIG_MADHAB_HANAFI   = 1,
    SVC_CONFIG_MADHAB_COUNT    = 2,
} svc_config_madhab_t;

typedef enum {
    SVC_CONFIG_PRAYER_FAJR    = 0,
    SVC_CONFIG_PRAYER_DHUHR   = 1,
    SVC_CONFIG_PRAYER_ASR     = 2,
    SVC_CONFIG_PRAYER_MAGHRIB = 3,
    SVC_CONFIG_PRAYER_ISHA    = 4,
    SVC_CONFIG_PRAYER_COUNT   = 5,
} svc_config_prayer_t;

typedef enum {
    SVC_CONFIG_ADHAN_OFF        = 0,   /* disabled */
    SVC_CONFIG_ADHAN_FULL       = 1,   /* full adhan */
    SVC_CONFIG_ADHAN_SHORT      = 2,   /* ~5-10 s sample only */
    SVC_CONFIG_ADHAN_MODE_COUNT = 3,
} svc_config_adhan_mode_t;

/* Night lamp (WS2812B strip) mode, honoured by svc_led. This is NOT
   night_lamp_enable below: that flag is the LCD night mode. */
typedef enum {
    SVC_CONFIG_LED_MODE_OFF    = 0,   /* factory default: strip dark          */
    SVC_CONFIG_LED_MODE_MANUAL = 1,   /* on inside the manual window, lux ignored */
    SVC_CONFIG_LED_MODE_AUTO   = 2,   /* Maghrib -> sunrise AND lux hysteresis */
    SVC_CONFIG_LED_MODE_COUNT  = 3,
} svc_config_led_mode_t;

/* Night lamp defaults (docs/night-lamp-design.md sections 3, 7 and 8). The
   colour is a dim warm amber on purpose: a WS2812B at full white is far too
   bright for a bedroom at 02:00. Brightness is a separate linear 0..100 %
   RGB scale that svc_led applies on top of the colour (and of every palette
   entry), so these colour values stay the reference look and 100 is a no-op. */
#define SVC_CONFIG_LED_COLOR_DEFAULT           0x280F00u   /* 40,15,0 warm amber */
#define SVC_CONFIG_LED_BRIGHTNESS_DEFAULT      100u        /* percent, 100 = as-is */
#define SVC_CONFIG_LED_MANUAL_ON_MIN_DEFAULT   (20u * 60u) /* 20:00 local        */
#define SVC_CONFIG_LED_MANUAL_OFF_MIN_DEFAULT  (7u * 60u)  /* 07:00 local        */

/* Palette cycle (Phase 3): the colours and the loop period are the user's, but
   the palette COUNT is fixed geometry -- svc_led interpolates
   SVC_CONFIG_LED_PALETTE_COUNT segments of 256 steps and the RMT cadence is
   derived from that product, so growing the palette would change the shape of
   the loop, not just its look (docs/night-lamp-design.md section 7.2). */
#define SVC_CONFIG_LED_PALETTE_COUNT           4

/* Factory palette = the Phase 2 built-in colours (design section 7.2). Dim on
   purpose: the strip has no global brightness register, so these are the
   reference look and led_brightness scales on top of them. The last entry lerps
   back to the first, so the loop has no visible seam. */
#define SVC_CONFIG_LED_PAL0_DEFAULT            0x2A1200u  /* 42, 18,  0 warm amber */
#define SVC_CONFIG_LED_PAL1_DEFAULT            0x2A0800u  /* 42,  8,  0 deep ember */
#define SVC_CONFIG_LED_PAL2_DEFAULT            0x22050Au  /* 34,  5, 10 muted rose */
#define SVC_CONFIG_LED_PAL3_DEFAULT            0x0E0A22u  /* 14, 10, 34 dim indigo */

/* One full palette loop, in seconds. 300 s is the floor that still reads as a
   slow ambient fade (300 000 / 1024 = 293 ms per step); above 86400 s (a day)
   the cycle is indistinguishable from a static colour. Default 3600 s = 1 h,
   i.e. the Phase 2 shape, with a 3516 ms step. */
#define SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT    3600u
#define SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S      300u
#define SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S      86400u

/* LCD backlight level (svc_backlight), 0..100 %. 100 is both the factory value
   and what "no dimming" means; it matches the plain-GPIO high the pin used to be
   driven at, so a board upgrading from that build looks unchanged. 0 is a dark
   panel -- legal and useful (a bedroom clock at 02:00), so it is NOT rejected,
   unlike the night lamp's black colour. */
#define SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT   100u
#define SVC_CONFIG_BACKLIGHT_PERCENT_MIN       0u
#define SVC_CONFIG_BACKLIGHT_PERCENT_MAX       100u

/* Hijri date offset (hijri_offset_days, -3..+3 days). ONE statement of the
   range: the setter (svc_config_set_hijri_offset), the NVS loader, svc_http's
   POST /api/config validation and the panel's Hijri row (ui_menu.c) all read
   these two numbers, so a range change cannot leave one of them behind. */
#define SVC_CONFIG_HIJRI_OFFSET_MIN            (-3)
#define SVC_CONFIG_HIJRI_OFFSET_MAX            3

/* Display face selection and style (components/display_faces, layer 6).
   These are the persisted form of display_face_id_t / display_face_paper_t /
   display_face_highlight_t / display_face_dial_t and are duplicated here
   because a layer-5 service must not include a layer-6 header. ui_producer
   (layer 6, the face's only consumer today) includes both headers and asserts
   at compile time that the numbers still agree; see its static_assert block.

   The defaults are the face the board shipped with (parchment on
   cream paper, emerald highlight, vermilion hand, full paper brightness). An
   upgrading board looks unchanged, which is the same rule backlight_percent
   follows. face_weather is empty by default: no weather sensor exists in this
   build, and a face must never invent a reading. */
#define SVC_CONFIG_FACE_COUNT                  2    /* DISPLAY_FACE_COUNT    */
#define SVC_CONFIG_FACE_DEFAULT                0    /* parchment             */
#define SVC_CONFIG_FACE_PAPER_COUNT            5    /* DF_PAPER_COUNT        */
#define SVC_CONFIG_FACE_PAPER_DEFAULT          0    /* DF_PAPER_CREAM        */
#define SVC_CONFIG_FACE_PAPER_IVORY            4    /* DF_PAPER_IVORY        */
#define SVC_CONFIG_FACE_HIGHLIGHT_COUNT        3    /* DF_HIGHLIGHT_COUNT    */
#define SVC_CONFIG_FACE_HIGHLIGHT_DEFAULT      0    /* DF_HIGHLIGHT_EMERALD  */
#define SVC_CONFIG_FACE_DIAL_COUNT             3    /* DF_DIAL_COUNT         */
#define SVC_CONFIG_FACE_DIAL_DEFAULT           0    /* DF_DIAL_VERMILION     */
#define SVC_CONFIG_FACE_BRIGHTNESS_DEFAULT     100u /* percent of the paper  */
#define SVC_CONFIG_FACE_BRIGHTNESS_MAX         100u

/* The tools/face1.html contract (2026-12-06). Every number here is duplicated
   from the preview so the device and the design cannot drift; the ones that
   mirror a display_faces constant are checked at compile time by ui_producer,
   which includes both headers. */
#define SVC_CONFIG_FACE_CLOCK_PX_DEFAULT       62u
#define SVC_CONFIG_FACE_CLOCK_PX_MIN           28u
#define SVC_CONFIG_FACE_CLOCK_PX_MAX           64u
#define SVC_CONFIG_FACE_CARD_PX_DEFAULT        15u
#define SVC_CONFIG_FACE_CARD_PX_MIN            10u
#define SVC_CONFIG_FACE_CARD_PX_MAX            22u
/* The default accent pair is the preview's own: #2ec4b6 and #d92b1c in RGB565.
   These are NOT the EMERALD / VERMILION palette entries; the named presets stay
   available (index 0..2) and are what a legacy face_highlight / face_dial write
   still selects. */
#define SVC_CONFIG_FACE_HL_RGB565_DEFAULT      0x2E36u
#define SVC_CONFIG_FACE_DIAL_RGB565_DEFAULT    0xD943u
/* brightness_pct is the contract's name for face_brightness. It is a RANGE, not
   a second field: 0..100 stays legal for a legacy write (a dark paper at 02:00
   is a real setting), while the contract's write path refuses below 50. */
#define SVC_CONFIG_FACE_BRIGHTNESS_PCT_MIN     50u
#define SVC_CONFIG_FACE_TEMP_DEFAULT           17
#define SVC_CONFIG_FACE_TEMP_MIN               (-10)
#define SVC_CONFIG_FACE_TEMP_MAX               45
#define SVC_CONFIG_FACE_HUMIDITY_DEFAULT       93u
/* 26 printable characters plus the NUL -- the chip font has no glyphs outside
   0x20..0x7E, and the face prints "PRAYER TIMINGS FOR <label>". The label is
   also the masjid's name elsewhere on the portal, which is why it is a string
   and not a fixed 8-character code. */
#define SVC_CONFIG_FACE_MASJID_MAX             27
/* Buffer size in bytes including the NUL. DF_CHIP_MAX (display_faces.h) is 18,
   the chip's own buffer; the face reserves two columns for the pill padding,
   so 18 is the longest useful value and the two agree. */
#define SVC_CONFIG_FACE_WEATHER_MAX            18

/* Display dial readout (the contract's dial_mode): whole minutes or mm:ss. */
typedef enum {
    SVC_CONFIG_FACE_DIAL_MODE_MIN  = 0,   /* "min":  DHUHR   IN 75     */
    SVC_CONFIG_FACE_DIAL_MODE_MMSS = 1,   /* "mmss": DHUHR   IN 01:15  */
    SVC_CONFIG_FACE_DIAL_MODE_COUNT = 2,
} svc_config_face_dial_mode_t;

/* Jamat anchor: how the congregational time is derived from a base time. */
typedef enum {
    SVC_CONFIG_JAMAT_DISABLED       = 0,
    SVC_CONFIG_JAMAT_ADHAN_PLUS     = 1,  /* jamat = adhan + offset        */
    SVC_CONFIG_JAMAT_SUNRISE_MINUS  = 2,  /* Fajr only: jamat = sunrise - offset */
    SVC_CONFIG_JAMAT_MIDNIGHT_MINUS = 3,  /* Isha only: jamat = midnight - offset */
    SVC_CONFIG_JAMAT_ANCHOR_COUNT   = 4,
} svc_config_jamat_anchor_t;

/* One season's jamat rule for one prayer. */
typedef struct {
    uint8_t  anchor;       /* svc_config_jamat_anchor_t */
    uint16_t offset_min;
} jamat_season_cfg_t;

/* Both seasons + rounding for one prayer. Rounding is shared between
   seasons (it reflects how the mosque publishes its sign, not season). */
typedef struct {
    jamat_season_cfg_t winter;
    jamat_season_cfg_t summer;
    uint8_t round_min;     /* 0, 2, 5, 10, 15, 20, 30; 0 = no rounding */
} jamat_per_prayer_cfg_t;

/* Two fixed dates split the year: summer = [summer_start, winter_start),
   winter = the complement. Both dates are (month, day); year wraps. */
typedef struct {
    uint8_t summer_start_month;
    uint8_t summer_start_day;
    uint8_t winter_start_month;
    uint8_t winter_start_day;
} season_cfg_t;

/* Quick Setup city presets. A preset seeds the fields that are a property
   of the *region*: location, calculation method, high-latitude rule, Asr
   madhab and the Hijri options. It deliberately does NOT set adhan margins
   or jamat times -- those belong to the mosque, not the city, and a preset
   must never overwrite a published timetable
   (docs/prayer-times-model.md section 5).

   The numeric order is both the JSON `preset` field of
   POST /api/config/preset and the option order of the Quick Setup
   dropdown in www/index.html. HORSHAM_UK is the factory default; see
   set_defaults() in svc_config.c. */
typedef enum {
    SVC_CONFIG_PRESET_HORSHAM_UK    = 0,
    SVC_CONFIG_PRESET_CRAWLEY_UK    = 1,
    SVC_CONFIG_PRESET_LONDON_UK     = 2,
    SVC_CONFIG_PRESET_LAHORE_PK     = 3,
    SVC_CONFIG_PRESET_BAHAWALPUR_PK = 4,
    SVC_CONFIG_PRESET_PENANG_MY     = 5,
    SVC_CONFIG_PRESET_JEDDAH_SA     = 6,
    SVC_CONFIG_PRESET_TORONTO_CA    = 7,
    SVC_CONFIG_PRESET_NEW_JERSEY_US = 8,
    SVC_CONFIG_PRESET_COUNT         = 9,
} svc_config_preset_t;

/* Valid values for jamat_per_prayer_cfg_t.round_min. The setter rejects
   anything not on this list so the web UI dropdown and the API agree. */
bool svc_config_round_min_is_valid(uint8_t round_min);

/* Snapshot of all configuration fields. */
typedef struct {
    char     location_name[SVC_CONFIG_NAME_MAX]; /* "Masjid", "Home", etc. "" if unset */
    bool     location_valid;                     /* true iff lat/lon set */
    double   latitude;
    double   longitude;
    svc_config_method_t method;
    svc_config_madhab_t madhab;
    double   custom_fajr_angle; /* Used only if method == CUSTOM */
    double   custom_isha_angle; /* Used only if method == CUSTOM */
    /* DEPRECATED legacy mirror of jamat[i].winter.offset_min. Populated
       automatically. Kept for backward compatibility with the pre-5.1a
       API (`svc_config_set_iqamah_offset`) and web UI field
       "iqamah_offsets". Removed in 5.1b when the UI is updated. */
    uint16_t iqamah_offset_min[SVC_CONFIG_PRAYER_COUNT];

    jamat_per_prayer_cfg_t jamat[SVC_CONFIG_PRAYER_COUNT];
    season_cfg_t           season;

    svc_config_adhan_mode_t adhan_mode;
    /* 0..100; 0 = muted, 100 = the board's safe ceiling, NOT digital full
       scale. The MAX98357A has no digital volume control (its gain is fixed by
       the SD_MODE strap), so the HAL attenuates below a ceiling derived from
       that strap and the rail limit (AUDIO_VOLUME_MAX_Q15 in
       hal_audio_max98357a.c; docs/audio-adhan-design.md section 3.1):
       HAL_Audio_SetVolume() stores the multiplier and HAL_Audio_Play()
       applies it to each buffer it writes (HAL_Audio_ApplyVolume() is that
       arithmetic; it is not a vtable verb and the HIL has no apply call).
       svc_audio samples this once per playback (design H3). */
    uint8_t  adhan_volume;
    uint8_t  brightness_mode;       /* 0=daylight, 1=evening, 2=calm */
    /* 0=auto (default), 1=none, 2=middle, 3=seventh, 4=angle.
       AUTO uses seventh-of-night > 48° latitude (UK/Europe) to avoid
       twilight collision, and middle-of-night <= 48° (Middle East/Asia).
       User can override at runtime. */
    uint8_t  high_lat_rule;
    uint16_t adhan_offset_min[SVC_CONFIG_PRAYER_COUNT];
    uint16_t zawal_buffer_min;
    bool     auto_brightness;
    bool     night_lamp_enable;

    // User offset for the Hijri calendar, in days (-3 to +3).
    // Applied to the conversion to match local mosque announcements.
    int8_t   hijri_offset_days;

    // Calculation method for the Hijri date.
    // 0 = Tabular (Kuwaiti algorithm)
    // 1 = Umm al-Qura (KSA bitmask table) [DEFAULT]
    // Placed at the end of the struct to preserve existing field offsets.
    uint8_t  hijri_calc_method;

    /* Night lamp (svc_led). Colour is one 0xRRGGBB value; the strip has no
       global brightness register, so led_brightness scales all three channels
       linearly before the frame is built (100 = the colour as configured, and
       the reference for every palette entry). led_cycle_enable drives the
       slow palette cycle added in Phase 2. */
    uint8_t  led_mode;             /* svc_config_led_mode_t, 0 = OFF */
    uint32_t led_color;            /* 0x000001..0xFFFFFF (black means OFF) */
    uint8_t  led_cycle_enable;     /* 0/1: slow palette cycle */
    uint16_t led_manual_on_min;    /* minutes since local midnight, < 1440 */
    uint16_t led_manual_off_min;   /* minutes since local midnight, < 1440, != on */
    /* Appended after the window on purpose: every field above keeps the offset
       it had before brightness existed, exactly like the Hijri fields above. */
    uint8_t  led_brightness;       /* 0..100 %, linear RGB scale */

    /* Palette cycle (Phase 3), appended for the same reason: the count is fixed
       geometry (see SVC_CONFIG_LED_PALETTE_COUNT above), the colours and the
       loop period are the user's. Each entry is 0x000001..0xFFFFFF -- 0 (black)
       is rejected for the same reason as led_color, because one segment of the
       loop would then be invisible. */
    uint32_t led_palette[SVC_CONFIG_LED_PALETTE_COUNT];
    uint32_t led_cycle_period_s;   /* one full loop, 300..86400 s, default 3600 */

    /* Touch orientation (svc_touch), appended last for the same reason as every
       field above: no existing offset moves. `touch_rotation` is the number of
       90 deg CLOCKWISE quarter turns applied to the panel's own coordinates
       before they are published (0..3 = 0/90/180/270 deg); the two mirror flags
       are applied AFTER the rotation, in the rotated (display) frame. The
       defaults are the identity mapping, so a fresh board publishes exactly what
       the panel reports. The rotation also decides the published dimensions:
       0/180 keep the panel-native frame, 90/270 swap it. */
    uint8_t  touch_rotation;   /* 0..3 quarter turns clockwise, 0 = as reported */
    bool     touch_mirror_x;   /* mirror the rotated frame along X */
    bool     touch_mirror_y;   /* mirror the rotated frame along Y */

    /* LCD backlight level (svc_backlight), appended last for the same reason as
       every field above: no existing offset moves. 0..100 %, where 0 is a dark
       panel (the clock keeps running) and 100 is full scale. The default is 100
       because that is what the panel used to do when pdl_board_init() drove the
       pin as a plain GPIO high, so an upgrading board looks unchanged.
       Persisted under NVS key "backlight_pc"; svc_backlight applies it at boot
       and on every write. Not to be confused with brightness_mode (a named
       preset nothing reads). When auto_brightness is true this is the level the
       panel returns to when AUTO is switched off, not the level currently
       applied -- svc_backlight seeds it from the duty on the pad at that moment. */
    uint8_t  backlight_percent;

    /* Display face and its style (components/display_faces), appended last for
       the same reason as every field above: no existing offset moves.

       face_id selects the renderer (0 = parchment, 1 = classic); the
       three colour fields are indexes into the face's own palettes and
       face_brightness scales the paper surfaces (0..100 %, 100 = as designed).
       ui_producer builds display_face_style_t from these four on every tick and
       falls back to the classic face when face_id names a face this component
       does not implement -- see display_faces_is_implemented().

       face_weather is the chip text ("" hides the chip by drawing it blank).
       Stored as a string, NUL-terminated, printable ASCII, at most
       SVC_CONFIG_FACE_WEATHER_MAX-1 characters. It is configuration, not a
       sensor reading: no weather source exists in this build. */
    uint8_t  face_id;          /* DISPLAY_FACE_* / SVC_CONFIG_FACE_COUNT   */
    uint8_t  face_paper;       /* DF_PAPER_*, < SVC_CONFIG_FACE_PAPER_COUNT */
    uint8_t  face_highlight;   /* DF_HIGHLIGHT_*, < ..._HIGHLIGHT_COUNT     */
    uint8_t  face_dial;        /* DF_DIAL_*, < ..._DIAL_COUNT               */
    uint8_t  face_brightness;  /* 0..100 %, paper surfaces only             */
    char     face_weather[SVC_CONFIG_FACE_WEATHER_MAX];

    /* ----------------------------------------------------------------------
     * The rest of the tools/face1.html contract, appended 2026-12-06 for the
     * same reason as every group above: no existing offset moves.
     *
     * face_paper IS paper_tone and face_brightness IS brightness_pct -- the
     * contract's names are aliases over one storage each, so the two names can
     * never disagree and an existing NVS value survives untouched.
     *
     * face_hl_rgb565 / face_dial_rgb565 are the colours the face actually
     * draws with. The legacy face_highlight / face_dial indexes remain a named
     * preset (0..2) and are still validated and stored; a legacy write also
     * writes the matching RGB565 value, and on load the RGB565 key falls back
     * to the preset when it is absent. That is the whole migration.
     * -------------------------------------------------------------------- */
    uint8_t  face_clock_px;      /* 28..64 px glyph cap for the clock        */
    uint8_t  face_card_px;       /* 10..22 px glyph cap, < face_clock_px     */
    uint8_t  face_time_format;   /* 12 or 24                                 */
    bool     face_micro_labels;  /* ATHAN / IQAMAH captions in the cards     */
    bool     face_iqamah_enable; /* print the jamat column                  */
    bool     face_pills_enable;  /* sunrise / sunset pills                   */
    bool     face_jumuah_enable; /* Jumu'ah pill                            */
    bool     face_weather_enable;/* weather chip on/off                     */
    int8_t   face_temp_c;        /* -10..45, the chip's temperature          */
    uint8_t  face_humidity_pct;  /* 0..100, the chip's humidity              */
    char     face_masjid_label[SVC_CONFIG_FACE_MASJID_MAX]; /* <= 26 chars  */
    uint8_t  face_dial_mode;     /* svc_config_face_dial_mode_t              */
    uint16_t face_hl_rgb565;     /* highlighted-prayer accent                */
    uint16_t face_dial_rgb565;   /* countdown dial ring / hand               */
    bool     face_lattice_enable;   /* gold lattice bands                   */
    bool     face_watermark_enable; /* faint watermark rule                 */
} svc_config_t;

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

/*
 * Open the NVS namespace "config", load the cached snapshot, and create the
 * internal mutex. Idempotent.
 *
 * Non-fatal if NVS is unavailable: the service still initialises with
 * built-in defaults and returns ESP_OK. Setters will return
 * ESP_ERR_NVS_NOT_INITIALIZED in that case, but RAM updates still apply.
 *
 * Returns ESP_FAIL only if the mutex could not be created.
 */
esp_err_t svc_config_start(void);

/* Copy the current snapshot. Returns ESP_ERR_INVALID_ARG if out is NULL,
   ESP_ERR_INVALID_STATE if svc_config_start() has not run, or
   ESP_ERR_TIMEOUT if the service lock could not be taken within 1 s. */
esp_err_t svc_config_get(svc_config_t *out);

// True iff (year, month, day) is inside Ramadan for cfg, using the
// algorithmic Gregorian-to-Hijri conversion selected by
// cfg->hijri_calc_method (0 = Kuwaiti tabular, 1 = Umm al-Qura KSA).
//
// The conversion applies cfg->hijri_offset_days (-3 to +3) to align
// with local mosque announcements.
//
// NULL cfg returns false. No allocation, no lock, no NVS access -- the
// caller passes a snapshot from svc_config_get(). Safe to call from the
// prayer service worker, from svc_timetable regen, or anywhere else that
// already has a cfg snapshot.
bool svc_config_is_ramadan(const svc_config_t *cfg, int year, int month, int day);

// Hijri date for (year, month, day), using cfg's hijri_offset_days and
// hijri_calc_method. Returns true on success; false on any error (NULL
// cfg or output pointer, year outside [1900, 2100], month outside [1,12],
// day outside [1,31]). Fills all output pointers only on success. Both
// month-name buffers must be at least 16 bytes; they receive the full
// form ("Jumada al-Ula") and the short form ("Jumada I") respectively,
// NUL-terminated.
bool svc_config_get_hijri_date(const svc_config_t *cfg, int year, int month, int day,
                               int *out_year, int *out_month, int *out_day,
                               char *out_month_name_full,
                               char *out_month_name_short);

esp_err_t svc_config_set_location_name(const char *name);
esp_err_t svc_config_set_location(double lat, double lon);
esp_err_t svc_config_clear_location(void);
esp_err_t svc_config_set_method(svc_config_method_t m);

/* Set custom Fajr and Isha angles (0.0 to 30.0). Validates range. */
esp_err_t svc_config_set_custom_angles(double fajr, double isha);
esp_err_t svc_config_set_madhab(svc_config_madhab_t m);
/* DEPRECATED. Writes to jamat[p].winter.offset_min AND
   jamat[p].summer.offset_min (both seasons), preserving pre-5.1a
   behaviour. Use svc_config_set_jamat_season() for per-season control. */
esp_err_t svc_config_set_iqamah_offset(svc_config_prayer_t p, uint16_t minutes);

/* Set one prayer's jamat rule for one season (0 = winter, 1 = summer).
   Validates anchor for the prayer: SUNRISE_MINUS only for FAJR,
   MIDNIGHT_MINUS only for ISHA. offset_min <= 1440. */
esp_err_t svc_config_set_jamat_season(svc_config_prayer_t p, uint8_t season,
                                      svc_config_jamat_anchor_t anchor,
                                      uint16_t offset_min);

/* Set one prayer's rounding. Rejects values not in the valid list. */
esp_err_t svc_config_set_jamat_round(svc_config_prayer_t p, uint8_t round_min);

/* Set the two season transition dates. Both must be valid (month 1-12,
   day 1-31). The two dates must differ. */
esp_err_t svc_config_set_season(uint8_t summer_m, uint8_t summer_d,
                                uint8_t winter_m, uint8_t winter_d);

/* Apply a city preset. Overwrites latitude, longitude, location_valid,
   method, madhab, high_lat_rule, hijri_calc_method and
   hijri_offset_days. location_name is seeded from the city name ONLY when
   it is currently empty, so an existing mosque name survives a preset
   change.

   Does NOT touch jamat[], season, adhan_mode, adhan_volume,
   brightness_mode, auto_brightness, night_lamp_enable, zawal_buffer_min,
   custom_fajr_angle, custom_isha_angle, or per-prayer adhan_offset_min[]:
   congregational times are mosque-specific and are configured separately.
   Persists the affected fields to NVS. */
esp_err_t svc_config_apply_preset(svc_config_preset_t preset);

/* The POSIX TZ string a preset implies. #132 (R4): svc_time owns the
   timezone (NVS namespace "time" key "tz"); this helper only maps a
   preset to the string svc_http should hand to
   svc_time_set_timezone_posix() after svc_config_apply_preset() runs.
   Returns NULL for any unrecognized preset, so a caller can skip the
   TZ application.

   Horsham / Crawley / London -> "GMT0BST,M3.5.0/1,M10.5.0" (GMT + BST).
   Lahore / Bahawalpur -> "PKT-5" (Pakistan Standard Time, UTC+5, no DST).
   Penang -> "MYT-8" (UTC+8, no DST).
   Jeddah -> "AST-3" (UTC+3, no DST).
   Toronto / New Jersey -> "EST5EDT,M3.2.0,M11.1.0" (US DST rules).
   POSIX TZ strings use inverted sign: -5 means 5 hours east of UTC.

   Note: set_defaults() cannot set the timezone (svc_time owns it), but
   svc_time's own factory default is already the UK string, so a fresh
   device boots on Horsham time correctly. */
const char *svc_config_preset_timezone(svc_config_preset_t preset);

esp_err_t svc_config_set_adhan_mode(svc_config_adhan_mode_t mode);
esp_err_t svc_config_set_adhan_volume(uint8_t volume_0_100);
esp_err_t svc_config_set_brightness_mode(uint8_t mode);
esp_err_t svc_config_set_high_lat_rule(uint8_t rule);
esp_err_t svc_config_set_adhan_offset(svc_config_prayer_t p, uint16_t minutes);
esp_err_t svc_config_set_zawal_buffer(uint16_t minutes);

// Set the user offset for the Hijri calendar.
// Valid range is -3 to +3 days. Persisted to NVS.
esp_err_t svc_config_set_hijri_offset(int8_t offset_days);

// Set the Hijri calendar calculation method.
// 0 = Tabular (Kuwaiti), 1 = Umm al-Qura (KSA). Persisted to NVS.
esp_err_t svc_config_set_hijri_method(uint8_t method);

/* svc_backlight AUTO mode (room-light auto-dim). See svc_backlight.h for the
   curve and the ramp. Prefer svc_backlight_set_auto(): it persists this key AND
   wakes the backlight task, whereas this setter only persists and the service
   picks the change up on its next 1 Hz poll. */
esp_err_t svc_config_set_auto_brightness(bool enabled);
esp_err_t svc_config_set_night_lamp(bool enabled);

/* Night lamp (components/svc_led). Numeric values are validated before any
   cast, and an out-of-range value is rejected rather than clamped into a
   different setting.

   svc_config_set_led_mode():  mode must be < SVC_CONFIG_LED_MODE_COUNT.
   svc_config_set_led_color(): rgb is 0x000001..0xFFFFFF; 0 (black) is rejected
                               because black is what led_mode OFF means.
   svc_config_set_led_brightness(): percent is 0..100. 0 is a legitimately dark
                               lamp (svc_led scales the colour to black); mode
                               OFF, not brightness 0, is how "no lamp" is said.
   svc_config_set_led_cycle(): the slow palette-cycle switch (Phase 2).
   svc_config_set_led_manual_window(): on_min/off_min are minutes since local
                               midnight, both < 1440, and must differ (equal
                               values would be an empty or a 24 h window).
   svc_config_set_led_palette_entry(): idx is a palette index below
                               SVC_CONFIG_LED_PALETTE_COUNT (the count is fixed,
                               so an index past the end is a caller bug), and rgb
                               is 0x000001..0xFFFFFF. rgb above 0xFFFFFF means a
                               channel above 255, which the strip cannot express,
                               so it is rejected rather than truncated; rgb 0 is
                               rejected exactly like led_color's black.
   svc_config_set_led_cycle_period_s(): one full palette loop in seconds,
                               300..86400. svc_led derives the per-step interval
                               from it as period / (palette x 256). */
esp_err_t svc_config_set_led_mode(svc_config_led_mode_t mode);
esp_err_t svc_config_set_led_color(uint32_t rgb);
esp_err_t svc_config_set_led_brightness(uint8_t percent);
esp_err_t svc_config_set_led_cycle(bool enabled);
esp_err_t svc_config_set_led_manual_window(uint16_t on_min, uint16_t off_min);
esp_err_t svc_config_set_led_palette_entry(uint8_t idx, uint32_t rgb);
esp_err_t svc_config_set_led_cycle_period_s(uint32_t seconds);

/* Touch orientation (components/svc_touch). svc_touch applies these to every
   coordinate it publishes on `EVENT_TOUCH_INPUT`, so a consumer hit-tests the
   display frame and never has to know the panel's own axes
   (docs/hil.md, "Capacitive touch").

   svc_config_set_touch_rotation(): quarter turns CLOCKWISE, 0..3
                               (0/90/180/270 deg). Anything above 3 is rejected,
                               not wrapped into a different orientation.
   svc_config_set_touch_mirror_x(): mirror the rotated frame along X.
   svc_config_set_touch_mirror_y(): mirror the rotated frame along Y.
                               Both default to false. A mirror is applied AFTER
                               the rotation, so it flips the frame the display
                               actually shows rather than the panel's own axes.

   All three are validated on write AND on load, are persisted to NVS, and are
   re-read by svc_touch at runtime (1 Hz), so a change takes effect without a
   reboot. Because the rotation decides the published dimensions too, a change
   of rotation while a finger is down can shift the coordinates of that press's
   UP by one frame -- harmless for a tap, worth knowing for a drag. */
esp_err_t svc_config_set_touch_rotation(uint8_t quarter_turns);
esp_err_t svc_config_set_touch_mirror_x(bool enabled);
esp_err_t svc_config_set_touch_mirror_y(bool enabled);

/* LCD backlight level (components/svc_backlight), 0..100 %. Validated on write
   AND on load -- a hand-edited NVS image cannot install a value the API would
   reject -- and persisted under NVS key "backlight_pc".

   percent above 100 is rejected (ESP_ERR_INVALID_ARG) rather than clamped, like
   every other config setter; 0 is accepted, because a dark panel is a legitimate
   setting (the clock keeps running).

   NOTE: this only stores the value. A caller that wants the panel to change
   *now* must go through svc_backlight_set_percent(), which persists through this
   setter and writes the LEDC duty in the same call. Reaching for this function
   directly is correct only where the hardware is not the point (a factory
   reset, a bulk import). */
esp_err_t svc_config_set_backlight_percent(uint8_t percent);

/* Display face and its style (components/display_faces, layer 6). Storage plus
   validation only, exactly like the touch and backlight groups above: the face
   is rendered by ui_producer, which re-reads the snapshot once a second, so a
   write here re-bakes the panel without a reboot.

   svc_config_set_face_id():        id must be < SVC_CONFIG_FACE_COUNT. An id
                               above the last face is rejected, not clamped:
                               the table has no entry to clamp to, and silently
                               showing some other face would be a lie.
   svc_config_set_face_paper():     index < SVC_CONFIG_FACE_PAPER_COUNT.
   svc_config_set_face_highlight(): index < SVC_CONFIG_FACE_HIGHLIGHT_COUNT.
   svc_config_set_face_dial():      index < SVC_CONFIG_FACE_DIAL_COUNT.
   svc_config_set_face_brightness(): 0..100. 0 is a legitimate "dark paper"
                               setting (a bedroom at 02:00) and is NOT
                               rejected; it is unrelated to backlight_percent,
                               which dims the panel itself.
   svc_config_set_face_weather():   NULL is rejected; "" is legal and hides the
                               chip. At most SVC_CONFIG_FACE_WEATHER_MAX-1
                               characters, printable ASCII (0x20..0x7E) --
                               the chip font has no other glyphs, so a degree
                               sign or an emoji is refused rather than rendered
                               as a blank box.

   Every setter persists to NVS, updates the cache under the lock, and returns
   ESP_ERR_NVS_NOT_INITIALIZED (with RAM updated) when the NVS partition is
   unavailable, like the rest of this API. */
esp_err_t svc_config_set_face_id(uint8_t id);
esp_err_t svc_config_set_face_paper(uint8_t index);
esp_err_t svc_config_set_face_highlight(uint8_t index);
esp_err_t svc_config_set_face_dial(uint8_t index);
esp_err_t svc_config_set_face_brightness(uint8_t percent);
esp_err_t svc_config_set_face_weather(const char *text);

/* The tools/face1.html contract (2026-12-06). Same rules as the six setters
   above: validate, persist, update the cache under the lock, and return
   ESP_ERR_NVS_NOT_INITIALIZED (with RAM updated) when NVS is unavailable.

   svc_config_set_face_clock_px(): 28..64. Also refused when it is not greater
                               than the stored card size -- the ranges already
                               make that impossible through the API (28 > 22),
                               so hitting it means a hand-written NVS image.
   svc_config_set_face_card_px():  10..22 and strictly below the clock size.
   svc_config_set_face_time_format(): 12 or 24, nothing else. 12 is the
                               contract default and prints AM/PM.
   svc_config_set_face_micro_labels() / _iqamah_enable() / _pills_enable() /
   _jumuah_enable() / _weather_enable() / _lattice() / _watermark(): plain
                               on/off switches for the face's gates.
   svc_config_set_face_temp_c():   -10..45 degrees Celsius, the chip's number.
   svc_config_set_face_humidity(): 0..100 %.
   svc_config_set_face_masjid_label(): NULL is rejected, "" is legal and hides
                               the footer. At most 26 printable ASCII
                               characters (the face's command holds the prefix
                               plus the label); anything else is refused rather
                               than stored truncated.
   svc_config_set_face_dial_mode(): svc_config_face_dial_mode_t (0 min,
                               1 mmss), or the strings "min"/"mmss" through
                               svc_config_set_face_dial_mode_name().
   svc_config_set_face_hl_rgb565() / _dial_rgb565(): any RGB565 value except
                               0x0000: 0 is the face's sentinel for "use the
                               named preset", so black would silently fall back
                               to a colour the caller did not choose.
   svc_config_set_face_brightness_pct(): 50..100, the contract's floor. The
                               legacy 0..100 setter above stays, so a board
                               already dimmed to 20 % keeps rendering at 20 %.
   svc_config_set_face_paper_tone(): "cream", "ivory", "sand" (the contract's
                               three) plus "sage"/"slate", which the palette
                               still carries and an existing face_paper index
                               may point at. An unknown name is rejected, not
                               defaulted. */
esp_err_t svc_config_set_face_clock_px(uint8_t px);
esp_err_t svc_config_set_face_card_px(uint8_t px);
esp_err_t svc_config_set_face_time_format(uint8_t format_12_or_24);
esp_err_t svc_config_set_face_micro_labels(bool enabled);
esp_err_t svc_config_set_face_iqamah_enable(bool enabled);
esp_err_t svc_config_set_face_pills_enable(bool enabled);
esp_err_t svc_config_set_face_jumuah_enable(bool enabled);
esp_err_t svc_config_set_face_weather_enable(bool enabled);
esp_err_t svc_config_set_face_temp_c(int8_t celsius);
esp_err_t svc_config_set_face_humidity(uint8_t percent);
esp_err_t svc_config_set_face_masjid_label(const char *text);
esp_err_t svc_config_set_face_dial_mode(uint8_t mode);
esp_err_t svc_config_set_face_dial_mode_name(const char *name);
esp_err_t svc_config_set_face_hl_rgb565(uint16_t rgb565);
esp_err_t svc_config_set_face_dial_rgb565(uint16_t rgb565);
esp_err_t svc_config_set_face_lattice(bool enabled);
esp_err_t svc_config_set_face_watermark(bool enabled);
esp_err_t svc_config_set_face_brightness_pct(uint8_t percent);
esp_err_t svc_config_set_face_paper_tone(const char *tone);

/* Name <-> index for the two enum-ish face settings, for the JSON API (which
   speaks the contract's names, not its indexes). Both directions are total:
   an out-of-range index yields the default's name, an unknown name yields a
   negative index, so a caller can tell "invalid" from "index 0". */
const char *svc_config_face_paper_name(uint8_t index);
int         svc_config_face_paper_index(const char *name);
const char *svc_config_face_dial_mode_name(uint8_t mode);
int         svc_config_face_dial_mode_index(const char *name);

#ifdef __cplusplus
}
#endif

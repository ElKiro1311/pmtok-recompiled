// User settings (pmtok-recomp.ini next to the executable's working directory), edited from the in-game menu.
#pragma once
#include <stdbool.h>
#include <stdlib.h>

enum { ASPECT_UNLOCKED = 0, ASPECT_ORIGINAL = 1 };
enum { RES_MATCH = 0, /* 1..8 = 1x..8x */ RES_DYNAMIC = 9, RES_Q75 = 10, RES_Q25 = 11, RES_Q50 = 12 };
// (11 was 67% of the display: pmtok-recomp.ini "67%" now loads as RES_Q75)
enum { UPSCALE_BILINEAR = 0, UPSCALE_METALFX = 1 /* macOS */, UPSCALE_FSR1 = 2 /* Windows: AMD FSR 1 */ };
#ifdef EOW_METAL
#define UPSCALE_SHARP UPSCALE_METALFX  // each OS's non-bilinear upscaler (the default)
#else
#define UPSCALE_SHARP UPSCALE_FSR1
#endif
enum { AA_OFF = 0, AA_SMAA = 1 };
enum { PROMPTS_AUTO = 0, PROMPTS_NINTENDO = 1, PROMPTS_XBOX = 2, PROMPTS_PLAYSTATION = 3 };
// System language served to the game (runtime/services/am.c GetDesiredLanguage, services/hid_set.c GetLanguageCode):
// the game picks its text language from it, as it would from the Switch's own system setting. LANG_AUTO follows the
// system's preferred languages (Linux: $LC_ALL / $LC_MESSAGES / $LANG), runtime/host_language.c; the rest are the
// codes of the languages the game has text for.
enum { LANG_AUTO = 0, N_LANGUAGES = 16 };
extern const char *const g_language_codes[N_LANGUAGES];  // what the game is told: "ja", "en-US", "es", ...
extern const char *const g_language_names[N_LANGUAGES];  // for the menu ("Auto", "Japanese", ...)

#define GYRO_PAD   0  // real controller sensors via SDL
#define GYRO_STICK 1  // right stick (or its keys): tilt up to 50 degrees, returns to center; pressed, a shake
#define GYRO_OFF   2  // flat sensor (only the sampling number advances)
#define GYRO_AUTO  3  // the pad's sensors when the pad has them, else the right stick

typedef struct {
    int aspect;          // ASPECT_*: unlocked = fill the window (wider/taller views), original = 16:9 with bars
    bool fullscreen;
    int res_mode;        // RES_MATCH, 1..4 (N x the Switch's 1080p), RES_DYNAMIC, RES_Q75/50/25 (share of the display)
    int upscaler;        // UPSCALE_*: how a lower internal resolution reaches the window (MetalFX: macOS, FSR 1: others)
    int antialias;       // AA_*: anti-aliasing of the game image before it is scaled to the window
    float volume;        // master volume, 1 = 100%
    bool reverb;         // room reverb effect
    bool movie_audio;
    bool show_fps;
    bool dpad_move;      // the d-pad (and arrow keys) also act as the left stick
    int gyro;            // GYRO_*: source of the six-axis sensor (the foldable-arms tutorial)
    int language;        // LANG_AUTO or an index into g_language_codes: the game's text language
    int prompts;         // PROMPTS_*: button glyphs (auto = follow the controller SDL reports): runtime/nvn/texpatch.c
    bool aspect_asked;   // the start screen's one-time "authentic 16:9 or unlocked?" question was answered
    bool menu_tip_seen;  // the start screen's one-time "how to open the menu" note was shown (first PLAY ever)
    int ui_lang;         // UI_LANG_*: the interface's language (runtime/i18n.h), not the game's text language
    int fps;             // frames per second: 30 (the game's own) or one of FPS_CHOICES (the menu row "Frames per second")
    int scene_lines;     // lines the scene is drawn at: 900 (the console's) or another of SCENE_CHOICES (the row "Scene resolution")
} Settings;

extern Settings g_settings;
#define FPS_CHOICES {30, 60, 90, 120, 144, 240}
#define N_FPS_CHOICES 6
#define SCENE_CHOICES {900, 1440, 2160}
#define N_SCENE_CHOICES 3

// The SINGLE target FPS for the whole runtime (present, vsync, sys::Time, gates). Resolved ONCE at
// start-up by fps60_cfg_init() (after settings_load): EOWRECOMP_FPS wins if it is set
// (0 = no limit); otherwise the fps60 menu setting (60 or 30). Read it with fps_cfg(); never getenv.
extern int fps60_target;
void fps60_cfg_init(void);
void res_cfg_init(void);  // (the same for the scene's resolution: rt_res_scale, runtime/cpu.h)
static inline int fps_cfg(void) { return fps60_target; }

// Periodic logs / histograms of fps60_*.c: only with EOWRECOMP_FPS60_LOG=1 (read once).
static inline int fps60_log_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("EOWRECOMP_FPS60_LOG"); v = (e && atoi(e)) ? 1 : 0; }
    return v;
}

void settings_load(void);
void settings_save(void);
// The language code to serve the game ("es", "en-US", ...): the setting, or the system's language for LANG_AUTO
const char *settings_language(void);
// That code's name for the menu ("Spanish")
const char *settings_language_name(void);

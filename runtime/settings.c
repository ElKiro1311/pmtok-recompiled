#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>  // GetUserPreferredUILanguages
#elif !defined(__linux__)
#include <SDL3/SDL.h>
#endif

#include "hle.h"
#include "host_language.h"
#include "input_bind.h"
#include "i18n.h"  // UI_LANG_*

#define SETTINGS_FILE settings_file()

// EOWRECOMP_SETTINGS=<path>: another settings file (test runs never touch the player's pmtok-recomp.ini)
static const char *settings_file(void) {
    const char *e = getenv("EOWRECOMP_SETTINGS");
    return e && *e ? e : "pmtok-recomp.ini";
}

int fps60_target = 30;  // the runtime's single FPS value; fps60_cfg_init sets it after settings_load

void fps60_cfg_init(void) {
    const char *e = getenv("EOWRECOMP_FPS");  // the variable wins if it is set (0 = no limit)
    if (e) {
        fps60_target = atoi(e);
        LOG("[fps60] target from the environment variable: %d\n", fps60_target);
        return;
    }
    fps60_target = g_settings.fps;  // the menu setting; applied the next time it starts
    LOG("[fps60] target from the menu setting: %d\n", fps60_target);
}

// The scene's resolution, fixed when the game starts: the game makes its render targets with it (tools/patches.py, res_scale).
static float res_factor = 1.0f;
RT_API float rt_res_scale(void) { return res_factor; }

void res_cfg_init(void) {
    const char *e = getenv("EOWRECOMP_RES_SCALE");  // the variable wins if it is set (1 = the console's 900 lines)
    res_factor = e && *e ? (float)atof(e) : (float)g_settings.scene_lines / 900.0f;
    if (!(res_factor >= 0.25f && res_factor <= 2.4f)) res_factor = 1.0f;
    LOG("[settings] scene drawn at %.0f lines\n", 900.0f * res_factor);
}

Settings g_settings = {
    .aspect = ASPECT_ORIGINAL,  // this game's cameras are 16:9: bars in other window shapes (runtime/hle/widescreen.c)
    .aspect_asked = true,
    .fullscreen = true,  // borderless fullscreen desktop: the player starts and plays, no window to arrange
    .res_mode = 1,  // fix 11: scale 1 (1080 lines) by default; compute dispatches and
                    // writes storage images in original coordinates: scale != 1 breaks it
    .volume = 1.0f,
    .reverb = true,
    .movie_audio = true,
    .show_fps = false,
    .upscaler = UPSCALE_SHARP,  // (MetalFX on macOS, AMD FSR 1 on Windows)
    .gyro = GYRO_AUTO,          // the controller's sensors when it has them, else the right stick
    .ui_lang = UI_LANG_AUTO,    // the system's language (runtime/i18n.c)
    .fps = 30,                  // the game's own (the menu's "Frames per second" row)
    .scene_lines = 900,         // the console's
};

// The game's own text languages: its RomFS carries these per region (regionUS/USen|USes|USfr|USpt,
// regionEU/EUen|EUde|EUes|EUfr|EUit|EUnl|EUru, regionJP/JPja, regionKR/KRko, regionTW/TWzh, regionCN/CNzh), and the
// game picks one from the system language it reads back (runtime/services/am.c), as on the console. Codes as the
// Switch reports them (nn::settings::LanguageCode).
const char *const g_language_codes[N_LANGUAGES] = {"auto", "ja", "en-US", "en-GB", "fr", "fr-CA", "de", "it", "es",
                                                   "es-419", "nl", "ru", "ko", "zh-CN", "zh-TW", "pt-BR"};
const char *const g_language_names[N_LANGUAGES] = {"Auto", "Japanese", "English (US)", "English (UK)", "French",
                                                   "French (Canada)", "German", "Italian", "Spanish",
                                                   "Spanish (Latin America)", "Dutch", "Russian", "Korean",
                                                   "Chinese (Simplified)", "Chinese (Traditional)",
                                                   "Portuguese (Brazil)"};

#ifdef _WIN32
// Windows' display languages as it names them ("es-MX", "zh-Hant-US"), most preferred first. (SDL's list is this one
// with only the last part of each name kept: the script, "Hant", is lost when a region follows it.)
static int system_languages(char names[][32], int max) {
    wchar_t all[1024];
    ULONG count = 0, len = 1024;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, all, &len)) return 0;
    int n = 0;
    for (const wchar_t *w = all; *w && n < max; w += wcslen(w) + 1, n++) {
        int i = 0;
        for (; w[i] && i < 31; i++) names[n][i] = (char)w[i];  // (language tags are plain ASCII)
        names[n][i] = 0;
    }
    return n;
}
#elif !defined(__linux__)
static int system_languages(char names[][32], int max) {
    int n = 0;
    SDL_Locale **locs = SDL_GetPreferredLocales(NULL);
    for (; locs && locs[n] && n < max; n++)
        snprintf(names[n], sizeof names[n], "%s_%s", locs[n]->language, locs[n]->country ? locs[n]->country : "");
    SDL_free(locs);
    return n;
}
#endif

// LANG_AUTO: the first language of the system's preferred list that the game has text for, else en-US
// (runtime/host_language.c). On Linux the locale variables decide (LANG=es_ES.UTF-8 -> es); elsewhere apps get none
// from the system, and its list is asked for.
static const char *host_language(void) {
#ifdef __linux__
    const char *e = getenv("LC_ALL");
    if (!e || !*e) e = getenv("LC_MESSAGES");
    if (!e || !*e) e = getenv("LANG");
    return host_language_pick(&e, 1);
#else
    static const char *found;  // looked up once: the menu's "Auto (...)" row asks on every frame
    if (found) return found;
    char names[32][32];
    const char *list[32];
    int n = system_languages(names, 32);
    for (int i = 0; i < n; i++) list[i] = names[i];
    found = host_language_pick(list, n);
    LOG("[settings] automatic game language: %s (system's first: %s)\n", found, n ? list[0] : "none");
    return found;
#endif
}

const char *settings_language(void) {
    int i = g_settings.language;
    return i > LANG_AUTO && i < N_LANGUAGES ? g_language_codes[i] : host_language();
}

const char *settings_language_name(void) {
    const char *c = settings_language();
    for (int i = 0; i < N_LANGUAGES; i++)
        if (!strcmp(c, g_language_codes[i])) return g_language_names[i];
    return "English";
}

void settings_load(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (!f) return;
    char line[256];
    bool tip_key = false, aspect_key = false;
    while (fgets(line, sizeof line, f)) {
        char key[64];
        char val[128] = "";  // ("key =" with no value: sscanf returns 1 and never writes val)
        if (sscanf(line, " %63[^= ] = %127[^\n]", key, val) < 1) continue;
        // Trailing whitespace off the value: Windows reads this file in binary mode (_fmode, plat_init), so a CRLF
        // ini (Notepad) leaves the '\r' in val, and a trailing space/tab does the same on every OS; the string
        // comparisons below would then miss ("es\r" != "es") and fall back to the defaults.
        for (size_t n = strlen(val); n && (val[n - 1] == ' ' || val[n - 1] == '\t' || val[n - 1] == '\r' ||
                                          val[n - 1] == '\n'); n--)
            val[n - 1] = 0;
        if (!strcmp(key, "aspect")) g_settings.aspect = ASPECT_ORIGINAL;
        // (no value ("key ="): fall back to the default, not atoi("") == 0, which
        //  would mute the game (volume) and switch reverb/movie audio/fullscreen off)
        else if (!strcmp(key, "fullscreen")) g_settings.fullscreen = *val ? atoi(val) != 0 : true;
        else if (!strcmp(key, "volume")) g_settings.volume = *val ? (float)atof(val) : 1.0f;
        else if (!strcmp(key, "reverb")) g_settings.reverb = *val ? atoi(val) != 0 : true;
        else if (!strcmp(key, "movie_audio")) g_settings.movie_audio = *val ? atoi(val) != 0 : true;
        else if (!strcmp(key, "show_fps")) g_settings.show_fps = atoi(val) != 0;
        else if (!strcmp(key, "resolution")) g_settings.res_mode = 1;  // (always the console's own 1080 lines: see above)
        else if (!strcmp(key, "upscaler")) g_settings.upscaler = !strcmp(val, "bilinear") ? UPSCALE_BILINEAR : UPSCALE_SHARP;  // (metalfx / fsr1: this OS's)
        else if (!strcmp(key, "antialias")) g_settings.antialias = !strcmp(val, "off") ? AA_OFF : AA_SMAA;  // ("fxaa": SMAA now)
        else if (!strcmp(key, "dpad_move")) g_settings.dpad_move = atoi(val) != 0;
        else if (!strcmp(key, "gyro")) g_settings.gyro = !strcmp(val, "pad") ? GYRO_PAD : !strcmp(val, "stick") ? GYRO_STICK :
                                              !strcmp(val, "off") ? GYRO_OFF : !strcmp(val, "auto") ? GYRO_AUTO : GYRO_AUTO;
        else if (!strcmp(key, "prompts")) g_settings.prompts = !strcmp(val, "nintendo") ? PROMPTS_NINTENDO : !strcmp(val, "xbox") ?
                                                              PROMPTS_XBOX : !strcmp(val, "playstation") ? PROMPTS_PLAYSTATION : PROMPTS_AUTO;
        else if (!strcmp(key, "language")) {  // ("auto" or one of the game's codes; anything else: auto)
            g_settings.language = LANG_AUTO;
            for (int i = 1; i < N_LANGUAGES; i++)
                if (!strcmp(val, g_language_codes[i])) g_settings.language = i;
        }
        else if (!strcmp(key, "menu_tip_seen")) g_settings.menu_tip_seen = atoi(val) != 0, tip_key = true;
        else if (!strcmp(key, "aspect_asked")) aspect_key = true;
        else if (!strcmp(key, "ui_lang")) g_settings.ui_lang = !strcmp(val, "en") ? UI_LANG_EN :
                                                            !strcmp(val, "es") ? UI_LANG_ES : UI_LANG_AUTO;
        else if (!strcmp(key, "fps60")) { if (atoi(val) && g_settings.fps == 30) g_settings.fps = 60; }  // (0.10.x: a switch)
        else if (!strcmp(key, "fps")) {
            static const int f[] = FPS_CHOICES;
            g_settings.fps = 30;
            for (int i = 0; i < N_FPS_CHOICES; i++)
                if (atoi(val) == f[i]) g_settings.fps = f[i];
        }
        else if (!strcmp(key, "scene_lines")) {
            static const int l[] = SCENE_CHOICES;
            g_settings.scene_lines = 900;
            for (int i = 0; i < N_SCENE_CHOICES; i++)
                if (atoi(val) == l[i]) g_settings.scene_lines = l[i];
        }
        else bind_settings_load(key, val);  // bind_pad_* / bind_key_*: runtime/hle/bindings.c
    }
    fclose(f);
    if (!tip_key) g_settings.menu_tip_seen = true;  // (a settings file from before the note: not a first launch)
    if (!aspect_key) g_settings.aspect_asked = true;  // (likewise: the aspect ratio was chosen already)
    if (g_settings.volume < 0) g_settings.volume = 0;
    if (g_settings.volume > 2) g_settings.volume = 2;
    LOG("[settings] loaded %s\n", SETTINGS_FILE);
}

void settings_save(void) {
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) { LOG("[settings] cannot write %s\n", SETTINGS_FILE); return; }
    fprintf(f, "# PMTOK Recomp settings (edited from the in-game menu: F1, Esc, or Minus+Plus on a controller)\n");
    fprintf(f, "aspect = %s\n", g_settings.aspect == ASPECT_ORIGINAL ? "original" : "unlocked");
    fprintf(f, "fullscreen = %d\n", g_settings.fullscreen);
    fprintf(f, "volume = %.2f\n", g_settings.volume);
    fprintf(f, "reverb = %d\n", g_settings.reverb);
    fprintf(f, "movie_audio = %d\n", g_settings.movie_audio);
    fprintf(f, "show_fps = %d\n", g_settings.show_fps);
    fprintf(f, "upscaler = %s\n", g_settings.upscaler == UPSCALE_METALFX ? "metalfx" : g_settings.upscaler == UPSCALE_FSR1 ? "fsr1" : "bilinear");
    fprintf(f, "antialias = %s\n", g_settings.antialias == AA_SMAA ? "smaa" : "off");
    if (g_settings.res_mode == RES_DYNAMIC) fprintf(f, "resolution = dynamic\n");
    else if (g_settings.res_mode == RES_Q75) fprintf(f, "resolution = 75%%\n");
    else if (g_settings.res_mode == RES_Q25) fprintf(f, "resolution = 25%%\n");
    else if (g_settings.res_mode == RES_Q50) fprintf(f, "resolution = 50%%\n");
    else if (g_settings.res_mode >= 1 && g_settings.res_mode <= 8) fprintf(f, "resolution = %dx\n", g_settings.res_mode);
    else fprintf(f, "resolution = match\n");
    fprintf(f, "dpad_move = %d\n", g_settings.dpad_move);
    static const char *const gyros[] = {"pad", "stick", "off", "auto"};
    fprintf(f, "gyro = %s\n", gyros[g_settings.gyro & 3]);
    static const char *const prompts[] = {"auto", "nintendo", "xbox", "playstation"};
    fprintf(f, "prompts = %s\n", prompts[g_settings.prompts & 3]);
    fprintf(f, "language = %s\n", g_language_codes[g_settings.language > LANG_AUTO && g_settings.language < N_LANGUAGES
                                                     ? g_settings.language : LANG_AUTO]);
    fprintf(f, "aspect_asked = %d\n", g_settings.aspect_asked);
    fprintf(f, "menu_tip_seen = %d\n", g_settings.menu_tip_seen);
    static const char *const uilangs[] = {"auto", "en", "es"};
    fprintf(f, "ui_lang = %s\n", uilangs[g_settings.ui_lang >= UI_LANG_AUTO && g_settings.ui_lang < N_UI_LANGS
                                           ? g_settings.ui_lang : UI_LANG_AUTO]);
    fprintf(f, "fps = %d\n", g_settings.fps);
    fprintf(f, "scene_lines = %d\n", g_settings.scene_lines);
    bind_settings_save(f);
    fclose(f);
}

// No SDL and no environment here: the list comes in, the code goes out (tests/test_host_language.sh).
#include "host_language.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

// The subtag at s, lowercased into out (left empty when it does not fit); returns its length in s.
static size_t subtag(const char *s, char *out, size_t cap) {
    size_t n = strcspn(s, "-_.@"), k = n < cap ? n : 0;
    for (size_t i = 0; i < k; i++) out[i] = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] - 'A' + 'a') : s[i];
    out[k] = 0;
    return n;
}

// One locale as the game's code, or NULL when the game has no text for that language.
static const char *game_code(const char *s) {
    char lang[4], tag[8], region[8] = "";
    bool hant = false, hans = false;
    s += subtag(s, lang, sizeof lang);
    while (*s == '-' || *s == '_') {  // script and region, in the order they come
        size_t n = subtag(++s, tag, sizeof tag);
        if (n == 1) break;  // an extension ("de-DE-u-co-phonebk"): what follows is no region
        if (!strcmp(tag, "hant")) hant = true;
        else if (!strcmp(tag, "hans")) hans = true;
        else if ((n == 2 || n == 3) && !*region) strcpy(region, tag);
        s += n;
    }
    if (!strcmp(lang, "es")) return !*region || !strcmp(region, "es") ? "es" : "es-419";  // (Spain / the rest)
    if (!strcmp(lang, "en")) return !strcmp(region, "gb") ? "en-GB" : "en-US";
    if (!strcmp(lang, "fr")) return !strcmp(region, "ca") ? "fr-CA" : "fr";
    if (!strcmp(lang, "pt")) return "pt-BR";  // (the game's only Portuguese)
    if (!strcmp(lang, "zh"))  // the script when the system names it; else traditional where it is the one written
        return hant || (!hans && (!strcmp(region, "tw") || !strcmp(region, "hk") || !strcmp(region, "mo"))) ? "zh-TW"
                                                                                                           : "zh-CN";
    static const char *const one[] = {"ja", "de", "it", "nl", "ru", "ko"};  // (one kind of each in the game)
    for (size_t i = 0; i < sizeof one / sizeof *one; i++)
        if (!strcmp(lang, one[i])) return one[i];
    return NULL;
}

const char *host_language_pick(const char *const *locales, int n) {
    for (int i = 0; i < n; i++) {
        const char *code = locales[i] ? game_code(locales[i]) : NULL;
        if (code) return code;
    }
    return "en-US";
}

// "Auto" for the game's text language (runtime/host_language.c): lists as the system gives them, and the code each
// must pick. argv: every code of g_language_codes (runtime/settings.c), each of which some row must expect.
// Run with tests/test_host_language.sh.
#include <stdio.h>
#include <string.h>

#include "host_language.h"

static const struct { const char *list[4]; const char *want; } T[] = {
    // every language of the game
    {{"ja_JP"}, "ja"}, {{"en_US"}, "en-US"}, {{"en_GB"}, "en-GB"}, {{"fr_FR"}, "fr"}, {{"fr_CA"}, "fr-CA"},
    {{"de_DE"}, "de"}, {{"it_IT"}, "it"}, {{"es_ES"}, "es"}, {{"es_MX"}, "es-419"}, {{"nl_NL"}, "nl"},
    {{"ru_RU"}, "ru"}, {{"ko_KR"}, "ko"}, {{"zh_CN"}, "zh-CN"}, {{"zh_TW"}, "zh-TW"}, {{"pt_BR"}, "pt-BR"},
    // Spanish: Spain (or no country) and everywhere else
    {{"es"}, "es"}, {{"es_"}, "es"}, {{"es-ES"}, "es"}, {{"es_AR"}, "es-419"}, {{"es_CO"}, "es-419"},
    {{"es_US"}, "es-419"}, {{"es_419"}, "es-419"}, {{"ES_mx"}, "es-419"},
    // English and French: the United Kingdom and Canada apart
    {{"en"}, "en-US"}, {{"en_AU"}, "en-US"}, {{"en_CA"}, "en-US"}, {{"en_IN"}, "en-US"},
    {{"fr"}, "fr"}, {{"fr_BE"}, "fr"}, {{"fr_CH"}, "fr"},
    // Portuguese: any
    {{"pt"}, "pt-BR"}, {{"pt_PT"}, "pt-BR"}, {{"pt_AO"}, "pt-BR"},
    // Chinese: traditional in Taiwan, Hong Kong, Macao or with the Hant script
    {{"zh_HK"}, "zh-TW"}, {{"zh_MO"}, "zh-TW"}, {{"zh_Hant"}, "zh-TW"}, {{"zh_Hant_TW"}, "zh-TW"},
    {{"zh-Hant-HK"}, "zh-TW"}, {{"zh_Hant_US"}, "zh-TW"}, {{"zh"}, "zh-CN"}, {{"zh_SG"}, "zh-CN"},
    {{"zh_Hans"}, "zh-CN"}, {{"zh_Hans_CN"}, "zh-CN"}, {{"zh-Hans-SG"}, "zh-CN"}, {{"zh-Hans-HK"}, "zh-CN"},
    // as Windows names them
    {{"es-MX"}, "es-419"}, {{"en-GB"}, "en-GB"}, {{"fr-CA"}, "fr-CA"}, {{"zh-Hant-TW"}, "zh-TW"},
    {{"zh-Hant-US"}, "zh-TW"}, {{"zh-Hans-CN"}, "zh-CN"}, {{"ca-ES-valencia", "es-ES"}, "es"},
    // the same language elsewhere
    {{"de_AT"}, "de"}, {{"de_CH"}, "de"}, {{"it_CH"}, "it"}, {{"nl_BE"}, "nl"}, {{"ru_KZ"}, "ru"},
    // a first language the game lacks: the next one it has
    {{"ca_ES", "es_ES"}, "es"}, {{"sv_SE", "de_DE", "en_US"}, "de"}, {{"ca", "sv", "nb_NO", "fr_CA"}, "fr-CA"},
    {{"ca_ES_valencia", "es_MX"}, "es-419"},
    // none of them
    {{"ca_ES"}, "en-US"}, {{"sv_SE"}, "en-US"}, {{"ca", "sv"}, "en-US"}, {{"eu_ES", "gl_ES"}, "en-US"},
    {{"jv_ID"}, "en-US"}, {{""}, "en-US"},
    // Linux's locale variables
    {{"es_ES.UTF-8"}, "es"}, {{"de_DE.UTF-8@euro"}, "de"}, {{"zh_TW.UTF-8"}, "zh-TW"}, {{"en_GB.utf8"}, "en-GB"},
    {{"C"}, "en-US"}, {{"POSIX"}, "en-US"}, {{"C.UTF-8"}, "en-US"},
    // a locale extension is not a region
    {{"de-DE-u-co-phonebk"}, "de"}, {{"es-u-co-trad"}, "es"},
};

static int fails;

static void check(const char *const *list, int n, const char *want) {
    const char *got = host_language_pick(list, n);
    if (!strcmp(got, want)) return;
    fails++;
    printf("FAIL: {");
    for (int i = 0; i < n; i++) printf("%s\"%s\"", i ? ", " : "", list[i] ? list[i] : "(none)");
    printf("} -> %s, expected %s\n", got, want);
}

int main(int argc, char **argv) {
    int rows = (int)(sizeof T / sizeof *T);
    for (int i = 0; i < rows; i++) {
        int n = 0;
        while (n < 4 && T[i].list[n]) n++;
        check(T[i].list, n, T[i].want);
    }
    check(NULL, 0, "en-US");  // the empty list
    const char *none[2] = {NULL, "it_IT"};
    check(none, 1, "en-US");  // no locale variable set
    check(none, 2, "it");

    for (int a = 1; a < argc; a++) {  // no code of the game left out of the table
        int seen = 0;
        for (int i = 0; i < rows; i++) seen |= !strcmp(T[i].want, argv[a]);
        if (!seen) fails++, printf("FAIL: the game's code %s is not in the table\n", argv[a]);
    }
    if (argc != 16) fails++, printf("FAIL: expected the game's 15 codes, got %d\n", argc - 1);
    printf("host_language: %d rows, %d game codes, %d failures\n", rows + 3, argc - 1, fails);
    return fails ? 1 : 0;
}

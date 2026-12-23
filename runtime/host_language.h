// The game's text language for "Auto" (runtime/settings.c), chosen from the system's preferred languages.
#pragma once

// locales: the system's list, most preferred first, each "language[-_Script][-_REGION]" ("es_MX", "pt-BR",
// "zh_Hant_TW"; a locale variable's "es_ES.UTF-8" too; NULL entries are skipped). Returns the code (g_language_codes,
// runtime/settings.c) for the first one the game has text for, "en-US" when it has none of them.
const char *host_language_pick(const char *const *locales, int n);

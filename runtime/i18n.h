// UI text language (the interface's, not the game's own text: runtime/settings.h language is that one).
// English is the source; tr() overlays Spanish when the interface language is Spanish. A missing
// entry stays English, so new strings work before they are translated.
#pragma once

enum { UI_LANG_AUTO = 0, UI_LANG_EN = 1, UI_LANG_ES = 2, N_UI_LANGS = 3 };

// The interface language: the setting, or the system's for Auto (cached: SDL's locales at first use)
int ui_lang_now(void);
// tr(): the string in the UI language ("PLAY" -> "JUGAR"). The English text is the key.
const char *tr(const char *en);
// "Auto (English)" / "Automático (inglés)"...: the language row's first value (what the system's language is)
const char *ui_auto_label(void);

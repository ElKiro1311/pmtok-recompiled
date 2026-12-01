// Applets the game opens on the title screen (user selector, controller support, offline web page).
// On the Switch these spawn a library applet process and the CALLING THREAD BLOCKS until the applet
// closes; our am service answers ILibraryAppletCreator::CreateLibraryApplet with generic_ok, the game
// then waits on an applet that never launches, and the presentation stops forever (measured: after
// IAudioController cmd 1/2/0 + ISelfController 13/16 the [vk] fps line never printed again).
// These entry points are replaced directly, like runtime/hle/swkbd.c: return success immediately with
// the "nothing selected / already connected / page closed" answers.
#include <stdio.h>
#include <string.h>

#include "../hle.h"

extern const uint8_t g_user_id[16];  // runtime/services/acc.c: the single fake account

// nn::account::ShowUserSelector(nn::account::Uid *out, const nn::account::UserSelectionSettings &settings)
// -> nn::Result (x0). The game only uses the resulting Uid to pick the save owner, so answer with the
// SAME user the acc service reports (ListAllUsers / GetLastOpenedUser) - a different Uid makes the game
// look for a nonexistent user and hang again.
HLE_FUNC("_ZN2nn7account16ShowUserSelectorEPNS0_3UidERKNS0_21UserSelectionSettingsE", account_show_user_selector) {
    uint64_t out = c->x[0];
    if (out) memcpy((void *)(uintptr_t)out, g_user_id, 16);
    c->x[0] = 0;
    LOG("[applet] account::ShowUserSelector -> user id ok (x0=0)\n");
}

// nn::hid::ShowControllerSupport(const nn::hid::ControllerSupportArg &arg) -> nn::Result (x0).
// A pro controller already reports as full ProPad via GetNpadStyleSet, so the support dialog is a no-op.
HLE_FUNC("_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE", hid_show_controller_support) {
    c->x[0] = 0;
    LOG("[applet] hid::ShowControllerSupport -> already supported (x0=0)\n");
}

// nn::web::ShowOfflineHtmlPage(nn::web::OfflineHtmlPageReturnValue *ret, const nn::web::ShowOfflineHtmlPageArg &arg)
// -> nn::Result (x0). No page content is needed (credits/license text); leave *ret untouched and succeed.
HLE_FUNC("_ZN2nn3web19ShowOfflineHtmlPageEPNS0_26OfflineHtmlPageReturnValueERKNS0_22ShowOfflineHtmlPageArgE", web_show_offline_html_page) {
    c->x[0] = 0;
    LOG("[applet] web::ShowOfflineHtmlPage -> skipped (x0=0)\n");
}

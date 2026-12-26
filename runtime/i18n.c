// UI text: English with a Spanish overlay (runtime/i18n.h). The English string is the key, so a
// string not in the table simply shows in English. Auto follows the system's language
// (SDL_GetPreferredLocales reads it on every OS we build for).
#include "i18n.h"

#include <SDL3/SDL.h>
#include <string.h>

#include "settings.h"

static int g_detect = -1;  // the system language for Auto, found once (-1: not yet)

int ui_lang_now(void) {
    if (g_settings.ui_lang == UI_LANG_AUTO) {
        if (g_detect < 0) {
            g_detect = UI_LANG_EN;
            SDL_Locale **locs = SDL_GetPreferredLocales(NULL);
            if (locs) {
                for (int i = 0; locs[i]; i++)
                    if (locs[i]->language && !strncmp(locs[i]->language, "es", 2)) { g_detect = UI_LANG_ES; break; }
                SDL_free(locs);
            }
        }
        return g_detect;
    }
    return g_settings.ui_lang;
}

// The first value of the interface-language row: the system's language, named in the language the menu is in now
const char *ui_auto_label(void) {
    int now = ui_lang_now(), set = g_settings.ui_lang;
    g_settings.ui_lang = UI_LANG_AUTO;
    int sys = ui_lang_now();
    g_settings.ui_lang = set;
    if (now == UI_LANG_ES) return sys == UI_LANG_ES ? "Automático (español)" : "Automático (inglés)";
    return sys == UI_LANG_ES ? "Auto (Spanish)" : "Auto (English)";
}

static const struct { const char *en, *es; } DICT[] = {
    // start screen (runtime/ui/launcher.mm)
    {"PLAY", "JUGAR"},
    {"SETTINGS", "AJUSTES"},
    {"QUIT", "SALIR"},
    {"SET UP GAME FILES", "PREPARAR ARCHIVOS DEL JUEGO"},
    {"Game files ready.", "Archivos del juego listos."},
    {"Set up the game files to play.", "Prepara los archivos del juego para poder jugar."},
    {"Setting up the game files...", "Preparando los archivos del juego..."},
    {"Settings", "Ajustes"},
    {"Game Files", "Archivos del juego"},
    {"How would you like to play?", "¿Cómo quieres jugar?"},
    {"You can change this any time in Settings.", "Puedes cambiarlo cuando quieras en Ajustes."},
    {"Authentic 16:9", "Original 16:9"},
    {"Unlocked (fill the screen)", "Completa (llenar la pantalla)"},
    {"OK", "Vale"},
    {"PMTOK Recomp has its own menu for settings and more.",
     "PMTOK Recomp tiene su propio menú de ajustes y más cosas."},
    {"Open it in game with F1 or Esc, or on a controller with the %s (or %s together).",
     "Ábrelo en el juego con F1 o Esc, o en el mando con el botón %s (o %s a la vez)."},
    {"Home button", "botón Home"},
    {"Xbox button", "botón Xbox"},
    {"PlayStation button", "botón PlayStation"},
    {"Minus + Plus", "«−» y «+»"},
    {"View + Menu", "«Cambio» y «Menú»"},
    {"Create + Options", "«Compartir» y «Opciones»"},
    // game files (start screen, the Prelaunch / Game Files pages and their setup thread)
    {"Game files", "Archivos del juego"},
    {"Show in Explorer", "Abrir en el Explorador"},
    {"Open folder", "Abrir la carpeta"},
    {"Show in Finder", "Mostrar en Finder"},
    {"Delete game files", "Borrar los archivos del juego"},
    {"Are you sure?", "¿Seguro que quieres borrarlos?"},
    {"This deletes the copy of the game files PMTOK Recomp made (%.1f GB).",
     "Esto borra la copia de los archivos del juego que hizo PMTOK Recomp (%.1f GB)."},
    {"Saves, seeds and settings are kept. Your own game files aren't touched.",
     "Las partidas y los ajustes se conservan. Tus propios archivos del juego no se tocan."},
    {"Delete", "Borrar"},
    {"Cancel", "Cancelar"},
    {"Game font", "Tipografía del juego"},
    {"Text: %s    Button icons: %s", "Texto: %s    Iconos de los botones: %s"},
    {"Nintendo font (imported)", "tipografía Nintendo (importada)"},
    {"substitute (Hiragino Sans)", "sustituta (Hiragino Sans)"},
    {"imported", "importados"},
    {"substitute", "sustitutos"},
    {"Fonts aren't included. For the original look, import your own copies of: "
     "nintendo_udsg-r_std_003.bfttf (text) and nintendo_ext_003.bfttf (button icons). "
     ".ttf versions with the same names work too.",
     "Las tipografías no van incluidas. Para el aspecto original, importa tus copias de: "
     "nintendo_udsg-r_std_003.bfttf (texto) y nintendo_ext_003.bfttf (iconos de los botones). "
     "Sirven versiones .ttf con el mismo nombre."},
    {"%d font file(s) imported, %d not recognized. Used from the next game start.",
     "%d tipografía(s) importada(s), %d no reconocidas. Se usa a partir del próximo arranque del juego."},
    {"%d font file(s) imported. Used from the next game start.",
     "%d tipografía(s) importada(s). Se usa a partir del próximo arranque del juego."},
    {"Imported fonts removed: the substitute font is used.",
     "Tipografías importadas quitadas: se usa la sustituta."},
    {"Import fonts", "Importar tipografías"},
    {"Use substitute font", "Usar la sustituta"},
    {"Your copy of the game", "Tu copia del juego"},
    {"Game files folder", "Carpeta de los archivos"},
    {"Choose...", "Elegir..."},
    {"Selected", "Elegida"},
    {"Chosen:", "Elegida:"},
    {"Set up", "Preparar"},
    {"Set up game files", "Preparar archivos del juego"},
    {"Working...", "Trabajando..."},
    {"Yes, delete them", "Sí, borrarlos"},
    {"Frees the space the copy of the game files takes. Saves and settings are kept, and your own game files aren't "
     "touched: you can set them up again from them.",
     "Libera el espacio que ocupa la copia de los archivos del juego. Las partidas y los ajustes se conservan, y tus "
     "propios archivos no se tocan: podrás volver a preparar los archivos a partir de ellos."},
    {"Deletes the extracted game files now.", "Borra ahora los archivos del juego extraídos."},
    {"Keeps the game files.", "Conserva los archivos del juego."},
    {"The folder with your own copy of Paper Mario: The Origami King for Nintendo Switch, version 1.0.0, already "
     "extracted: the exefs and romfs folders (or the folder that holds them). The game isn't included with PMTOK "
     "Recomp.",
     "La carpeta con tu copia de Paper Mario: The Origami King de Nintendo Switch, versión 1.0.0, ya extraída: las "
     "carpetas exefs y romfs (o la carpeta que las contiene). El juego no viene con PMTOK Recomp."},
    {"Copies the game files and recompiles the game from them. This only needs to be done once and may take a while. "
     "Your own files aren't changed.",
     "Copia los archivos del juego y recompila el juego a partir de ellos. Solo hay que hacerlo una vez y puede "
     "tardar. Tus archivos no se cambian."},
    {"Looking for the game files...", "Buscando los archivos del juego..."},
    {"Copying the game files...", "Copiando los archivos del juego..."},
    {"Building the game data image...", "Creando la imagen de datos del juego..."},
    {"Game files deleted.", "Archivos del juego borrados."},
    {"Could not delete the game files (not in PMTOK Recomp's data folder?).",
     "No se pudieron borrar los archivos del juego (¿no están en la carpeta de datos de PMTOK Recomp?)."},
    {"Couldn't delete the game files", "No se pudieron borrar los archivos del juego"},
    {"They aren't in PMTOK Recomp's data folder, so they were left alone.",
     "No estaban en la carpeta de datos de PMTOK Recomp, así que no se han tocado."},
    {"No game files", "No hay archivos del juego"},
    {"Wrong game version (needs v1.0.0)", "Versión del juego incorrecta (necesita la v1.0.0)"},
    {"Game data missing", "Faltan los datos del juego"},
    {"Game code not built yet", "El código del juego aún no está compilado"},
    {"the game code builder is missing from this copy of PMTOK Recomp",
     "falta el compilador del código del juego en esta copia de PMTOK Recomp"},
    {"No game files found in that folder", "No hay archivos del juego en esa carpeta"},
    {"Choose the folder that holds the game files.", "Elige la carpeta que contiene los archivos del juego."},
    {"Choose the folder that holds the exefs and romfs folders.",
     "Elige la carpeta que contiene las carpetas exefs y romfs."},
    {"Setup didn't finish", "La preparación no terminó"},
    {"Make sure there's about 8 GB free where the program is (about 15 GB if your game copy is on another drive) and try again.",
     "Comprueba que haya unos 8 GB libres donde está el programa (unos 15 GB si tu copia del juego está en otro disco) e inténtalo de nuevo."},
    {"Wrong version of the game", "Versión del juego incorrecta"},
    {"PMTOK Recomp needs version 1.0.0 of the game, without updates.",
     "PMTOK Recomp necesita la versión 1.0.0 del juego, sin actualizaciones."},
    {"Game files incomplete", "Faltan archivos del juego"},
    {"Some files are missing. Choose the folder again; if it happens again, copy your extracted game files again.",
     "Faltan algunos archivos. Elige la carpeta otra vez; si vuelve a pasar, vuelve a copiar tus archivos del juego extraídos."},
    {"The game code didn't build", "El código del juego no se pudo compilar"},
    {"Make sure there's about 2 GB free and try again. If it keeps happening, report it on GitHub.",
     "Comprueba que haya unos 2 GB libres e inténtalo de nuevo. Si sigue pasando, repórtalo en GitHub."},
    {"Recompiling the game", "Recompilando el juego"},
    {"Setting up the game files", "Preparando los archivos del juego"},
    {"This only needs to be done once and may take a while.", "Solo hay que hacerlo una vez y puede tardar un rato."},
    {"Update available!  ", "¡Nueva versión disponible!  "},
    {"DOWNLOAD ", "DESCARGAR "},
    {"RecompLauncher keeps this up to date", "RecompLauncher mantiene esto actualizado"},
    // in-game menu (runtime/ui/menu.mm)
    {"Video", "Vídeo"},
    {"Audio", "Sonido"},
    {"Controls", "Controles"},
    {"Quit", "Salir"},
    {"Prelaunch", "Antes de jugar"},
    {"Display", "Pantalla"},
    {"Aspect ratio", "Proporción de imagen"},
    {"Unlocked", "Completa"},
    {"Original 16:9", "Original 16:9"},
    {"Unlocked: the view fills the window, so wider (or taller) windows show more of the world. Original 16:9: the "
     "game's own framing, with bars.",
     "Completa: la imagen llena la ventana, así que ventanas más anchas (o más altas) muestran más mundo. Original "
     "16:9: el encuadre propio del juego, con bandas."},
    {"Fullscreen", "Pantalla completa"},
    {"Fills the screen. Also: F11, Alt+Enter or Cmd+Ctrl+F.", "Ocupa toda la pantalla. También con F11 o Alt+Intro."},
    {"Frames per second", "Fotogramas por segundo"},
    {"30: as on the Switch. More: smoother; the game's own speed is the same. Above 60, the larger towns need a "
     "fast PC. Applies the next time the game starts.",
     "30: como en la Switch. Más: más fluido; la velocidad del juego es la misma. Por encima de 60, las ciudades grandes piden "
     "un PC rápido. Se aplica la próxima vez que empiece el juego."},
    {"Show FPS", "Mostrar FPS"},
    {"Shows the frame rate in the top right corner.", "Muestra los fotogramas por segundo arriba a la derecha."},
    {"Rendering", "Gráficos"},
    {"Scene resolution", "Resolución de la escena"},
    {"900p: as on the Switch, which draws the scene at 1600 x 900 and enlarges it to 1080 lines. 1440p: sharper edges, "
     "in a picture of 1080 lines. 4K: everything at 3840 x 2160; needs a good graphics card. Applies the next time the "
     "game starts.",
     "900p: como la Switch, que dibuja la escena a 1600 x 900 y la amplía a 1080 líneas. 1440p: bordes más limpios, en una "
     "imagen de 1080 líneas. 4K: todo a 3840 x 2160; pide una buena tarjeta gráfica. Se aplica la próxima vez que empiece el "
     "juego."},
    {"Internal resolution", "Resolución interna"},
    {"25%", "25%"}, {"50%", "50%"}, {"75%", "75%"},
    {"Match display", "Como la pantalla"},
    {"Dynamic", "Dinámica"},
    {"1x", "1x"}, {"2x", "2x"}, {"3x", "3x"},
    {"How sharp the 3D image is. Match display: your screen's own resolution. Dynamic: "
     "as sharp as your GPU keeps at full speed. 1x-3x: the Switch's 1080p times that. "
     "75%% / 50%% / 25%%: a share of the display, for slower machines.\n\nRendering at",
     "La nitidez de la imagen 3D. Como la pantalla: la resolución de tu monitor. Dinámica: la mejor que tu GPU "
     "sostenga a tope. 1x-3x: la 1080p de Switch por ese número. 75%% / 50%% / 25%%: una parte de la pantalla, para "
     "máquinas lentas.\n\nRenderizando a"},
    {" Dynamic: %.0f%% of the display right now.", " Dinámica: %.0f%% de la pantalla ahora mismo."},
    {"Upscaler", "Reescalado"},
    {"Bilinear", "Bilineal"},
    {"How the image is scaled up to the window when it renders at a lower resolution. AMD FSR 1: "
     "edge-aware upscaling and sharpening, sharper. Bilinear: plain and soft.",
     "Cómo se agranda la imagen hasta la ventana cuando se renderiza a menos resolución. AMD FSR 1: reescalado con "
     "detección de bordes y nitidez extra, más nítido. Bilineal: sencillo y suave."},
    {"How the image is scaled up to the window when it renders at a lower resolution. MetalFX: Apple's "
     "upscaler, sharper. Bilinear: plain and soft.",
     "Cómo se agranda la imagen hasta la ventana cuando se renderiza a menos resolución. MetalFX: el reescalado de "
     "Apple, más nítido. Bilineal: sencillo y suave."},
    {"\n\nNot used at Match display: the game already renders at your display's resolution.",
     "\n\nNo se usa en «Como la pantalla»: el juego ya renderiza a la resolución de tu monitor."},
    {"Anti-aliasing", "Suavizado de bordes"},
    {"Off", "Desactivado"},
    {"On", "Activado"},
    {"SMAA", "SMAA"},
    {"Smooths jagged edges of the game image before it is scaled to the window. SMAA: finds the edges and "
     "blends only along them, so textures stay sharp. Most useful at a lower internal resolution.",
     "Suaviza los bordes dentados de la imagen antes de agrandarla a la ventana. SMAA: encuentra los bordes y "
     "mezcla solo a lo largo de ellos, así que las texturas siguen nítidas. Se nota más con resolución interna baja."},
    {"Sound", "Sonido"},
    {"Volume", "Volumen"},
    {"The game's volume. 100% is the game's own level; above it, louder.",
     "El volumen del juego. 100% es el nivel propio del juego; por encima, más fuerte."},
    {"Room reverb", "Reverberación"},
    {"The game's echo in caves, dungeons and big rooms.",
     "El eco del juego en cuevas, mazmorras y salas grandes."},
    {"Movie audio", "Audio de las películas"},
    {"Sound in the game's movies. Applies the next time a movie starts.",
     "El sonido de las películas del juego. Se aplica la próxima vez que empiece una."},
    {"Quit to Start Screen", "Volver a la pantalla de inicio"},
    {"Quit to Desktop", "Cerrar el juego"},
    {"Leaves the game and goes back to the start screen.%s",
     "Deja el juego y vuelve a la pantalla de inicio.%s"},
    {"Closes PMTOK Recomp.%s", "Cierra PMTOK Recomp.%s"},
    {"\n\nProgress since your last save is lost.", "\n\nEl progreso desde la última partida guardada se pierde."},
    {"Yes, quit to Start Screen", "Sí, volver a la pantalla de inicio"},
    {"Yes, quit to Desktop", "Sí, cerrar el juego"},
    {"You're on the start screen.", "Ya estás en la pantalla de inicio."},
    {"Stays where you are.", "No se cambia nada."},
    {"Movement", "Movimiento"},
    {"D-pad moves like the left stick", "La cruceta se mueve como el stick izquierdo"},
    {"Motion controls", "Control por movimiento"},
    {"Auto", "Automático"},
    {"Gamepad", "Mando"},
    {"Right stick", "Stick derecho"},
    {"Motion for the 1000-Fold Arms: the controller's own sensors when it has them, else the right stick tilts "
     "(up: the arms stretch; it returns to the center when released) and, pressed, shakes. The keyboard's right "
     "stick always tilts. The game's own menu can also turn motion controls off.",
     "Movimiento para los brazos de mil pliegues: los sensores del mando si los tiene; si no, el stick derecho inclina "
     "(hacia arriba los brazos se estiran; al soltarlo vuelve al centro) y, pulsado, agita. El stick derecho del teclado "
     "inclina siempre. El propio menú del juego también deja quitar los controles por movimiento."},
    {"Button prompts", "Iconos de botones"},
    {"Button icons", "Iconos de los botones"},
    {"Nintendo", "Nintendo"},
    {"Xbox", "Xbox"},
    {"PlayStation", "PlayStation"},
    {"Auto (%s)", "Automático (%s)"},
    {"Interface", "Interfaz"},
    {"Interface language", "Idioma de la interfaz"},
    {"English", "Inglés"},
    {"Spanish", "Español"},
    {"The language of this menu and the start screen. Auto follows the system's language.",
     "El idioma de este menú y de la pantalla de inicio. Automático sigue el idioma del sistema."},
    {"System language", "Idioma del juego"},
    {"Language", "Idioma"},
    {"The game's text language, as its own system setting. Applies when the game restarts: Quit -> Start screen, "
     "then Play.",
     "El idioma del texto del juego, como su ajuste de sistema. Se aplica al reiniciar: Salir -> pantalla de inicio "
     "y jugar."},
    {"Menu", "Menú"},
    {"Open / close this menu:  F1, Esc, the controller's Home / Xbox / PlayStation button, or Back + Start",
     "Abrir / cerrar este menú:  F1, Esc, el botón Home / Xbox / PlayStation del mando, o Cambio + Menú"},
    {"Switch tabs:  L / R  (Q / E)        Back:  B  (Esc)",
     "Cambiar de pestaña:  L / R  (Q / E)        Volver:  B  (Esc)"},
    {"Fullscreen:  F11 / Alt+Enter", "Pantalla completa:  F11 / Alt+Intro"},
    {"Enter your name", "Escribe tu nombre"},
    {"Enter  confirm      Esc  cancel      (%d / %d)", "Intro  confirmar      Esc  cancelar      (%d / %d)"},
    // controls editor (runtime/ui/controls_ui.mm)
    {"Press a button...  %d", "Pulsa un botón...  %d"},
    {"Press a key...  %d", "Pulsa una tecla...  %d"},
    {"Controller: %s  (%s button names)", "Mando: %s  (nombres de botones %s)"},
    {"No controller connected  (%s button names shown)", "Sin mando conectado  (nombres de botones %s)"},
    {"connected", "conectado"},
    {"Select a binding, then press the new button or key. Esc (or 5 seconds) cancels. A button "
     "that's already in use swaps with the old one.",
     "Elige una casilla y pulsa el botón o la tecla nueva. Esc (o 5 segundos) cancela. Un botón que ya esté en uso "
     "se intercambia por el antiguo."},
    {"Controller bindings reset to the defaults.", "Los botones del mando vuelven a su valores de fábrica."},
    {"Keyboard bindings reset to the defaults.", "Las teclas vuelven a sus valores de fábrica."},
    {"%s is now %s.", "%s es ahora %s."},
    {"%s is now %s; %s moved to %s (swapped).", "%s es ahora %s; %s pasa a %s (intercambiados)."},
    {"Cancelled: %s unchanged.", "Cancelado: %s no cambia."},
    {"Nothing pressed: %s unchanged.", "Sin pulsar nada: %s no cambia."},
    {"Switch", "Switch"},
    {"Version", "Versión"},
    {"Game files ready", "Archivos del juego listos"},
    {"The game's own copy stays until you remove it yourself with the system.",
     "La copia propia del juego se queda hasta que tú la quites con el sistema."},
    {"60 frames per second", "60 fotogramas por segundo"},
    {"Menu in game:  F1 / Esc, the controller's Home button, or Minus + Plus",
     "Menú en el juego:  F1 / Esc, el botón Home del mando, o Menos + Más"},
    {"Controller", "Mando"},
    {"Keyboard", "Teclado"},
    {"Left stick", "Stick izquierdo"},
    {"Reset controller to defaults", "Botones del mando por defecto"},
    {"Reset keyboard to defaults", "Teclas por defecto"},
    {"Bindings apply to the game only. Menus keep the fixed layout (right face button / Enter "
     "select, bottom face button / Esc back), and the in-game menu always opens with F1 or Esc, or "
     "the controller's Back + Start held together, or its Home / Guide button - so this page can't be "
     "locked out. The game's button icons follow the controller bindings.",
     "Los cambios valen solo para el juego. Los menús mantienen su disposición fija (botón de la derecha / Intro "
     "acepta, el de abajo / Esc vuelve), y el menú del juego siempre se abre con F1 o Esc, o con Cambio + Menú a la "
     "vez, o con el botón Home del mando: esta página no se puede dejar sin acceso. Los iconos de botones del juego "
     "siguen a los botones asignados."},
    // folder / data messages (runtime/paths.c and friends)
    {"PMTOK Recomp", "PMTOK Recomp"},
    {"PMTOK Recomp can't write to its folder:\n%s\n\nIt keeps game files, saves and settings next to the "
     "program. Move the \"PMTOK Recomp\" folder somewhere you can write to (e.g. Documents or Desktop, not "
     "Program Files) and start it again.",
     "PMTOK Recomp no puede escribir en su carpeta:\n%s\n\nAhí guarda los archivos del juego, las partidas y los "
     "ajustes, junto al programa. Mueve la carpeta «PMTOK Recomp» a un sitio donde puedas escribir (p. ej. Documentos "
     "o Escritorio, no Archivos de programa) y vuelve a abrirlo."},
    {"PMTOK Recomp can't write to its data folder:\n%s",
     "PMTOK Recomp no puede escribir en su carpeta de datos:\n%s"},
};

const char *tr(const char *en) {
    if (!en || !*en) return en ? "" : "";
    if (ui_lang_now() != UI_LANG_ES) return en;
    for (size_t i = 0; i < sizeof DICT / sizeof DICT[0]; i++)
        if (!strcmp(DICT[i].en, en)) return DICT[i].es;
    return en;
}

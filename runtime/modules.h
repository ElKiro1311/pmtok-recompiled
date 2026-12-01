// The game's ExeFS modules: one list for the generator (Makefile gen, runtime/gamebuild.c), the game code library's
// tables (tools/gamelib_entry.c), the loader and the dispatcher. Guest addresses are host addresses.
//
// Order is the order Horizon's rtld loads them in (main, subsdk*, sdk), which is also the symbol lookup order.
// Bases: Paper Mario: The Origami King 1.0.0 ships main, subsdk0 and sdk (no subsdk1). main gets 128 MB
// (its compressed NSO is 6.66 MB; the loader's span check catches an image that outgrows the slot); the others 32 MB each.
// rtld isn't loaded: the runtime does its job (relocation, module init) itself.
#pragma once

#define GAME_MODULES(X)            \
    X(main, 0x7000000000ull)       \
    X(subsdk0, 0x7008000000ull)    \
    X(sdk, 0x700A000000ull)
#define GAME_NMODULES 3
#define GAME_MODULE_SPAN 0x2000000ull  // room after every base but main's (checked by the loader)

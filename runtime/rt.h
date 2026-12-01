// Runtime-internal declarations.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#include "cpu.h"
#include "modules.h"
#include "platform.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define FATAL(...) (fprintf(stderr, "FATAL: " __VA_ARGS__), rt_fatal_trace())

// ---- address space layout (guest addresses == host addresses; GUEST_SHIFT lower on Android, cpu.h)
// macOS reserves 0x2_0000_0000-0x70_0000_0000, and guest addresses must fit in 39 bits, so the
// guest lives in a 12.5 GB window at 0x70_0000_0000 claimed at startup (see main.c).
// HARD CONSTRAINT: every guest address must stay < 0x8000000000 (2^39). The IPC buffer descriptors
// (runtime/ipc.c buf_addr) carry only 39 bits, so a buffer at e.g. 0x82FE031000 arrives at fsp-srv
// truncated to 0x2FE031000: the read lands elsewhere and the game hangs on garbage. That is what the
// previous alias placement (0x7340000000+0xFE0000000, ending at 0x8320000000) did to every shader read.
// The alias/VA-manager region therefore sits BELOW the window, still under 2^39: nn::os's
// VammManager::AllocateRegion aligns up ALIAS_BASE+0x3FE00000 to 1 GiB (= 0x6040000000) and demands a
// 0xF80000000 region there or StandardAllocator aborts (Result 0x1803): 0x6040000000+0xF80000000 =
// 0x6FC0000000 < 0x7000000000 = end of the alias region.
#define GUEST_LO     GUEST(0x7000000000ull)
#define GUEST_HI     GUEST(0x7320000000ull)   // as in the base; the alias region lives BELOW this
// game modules: runtime/modules.h (0x7000000000 - 0x7010000000)
#define HLE_BASE     GUEST(0x7080000000ull)   // fake addresses for host-implemented functions
#define HLE_SIZE     0x0000100000ull
#define TLS_BASE     GUEST(0x7090000000ull)
#define TLS_SIZE     0x0000100000ull
#define HLE_HEAP     GUEST(0x7092000000ull)   // guest-visible memory owned by host code
#define HLE_HEAP_SIZE 0x000E000000ull
#define ALIAS_BASE   GUEST(0x6000000000ull)   // alias / VA-manager region (GetInfo 2/3, svcMapMemory targets):
                                              // BELOW the window, 1 GiB aligned (VammManager::AllocateRegion
                                              // aligns base+0x3FE00000 up to 1 GiB and needs the full
                                              // 0xF80000000 region to fit), and below 2^39 so its addresses
                                              // survive IPC buffer descriptors untruncated (see above).
#define ALIAS_SIZE   0x1000000000ull          // 64 GiB: VammManager::AllocateRegion aligns its arena start
                                              // up to the next 1 GiB (0x6000000000 -> 0x6040000000) and needs
                                              // the full 0xF80000000 there: 0x6040000000+0xF80000000 =
                                              // 0x6FC0000000, which does not fit below 0x6F80000000 when the
                                              // region is only 0xF80000000 wide (measured 11-23: with
                                              // 0xF80000000 and 0xFC0000000 the boot aborts at
                                              // StandardAllocator::Initialize+0xd0 -> svcBreak in
                                              // nninitStartup+0xec; with 0x1000000000 it boots and the arena
                                              // lands at 0x6040000000..0x6FC0000000). With the old
                                              // 0x100000000 (4 GiB, missing zero) AllocateRegion fails with
                                              // no svc and StandardAllocator aborts (Result 0x1803).
#define HEAP_BASE    GUEST(0x7240000000ull)   // heap: as in the base / on hardware, just above the main
                                              // thread stack (kernel.h STACK_BASE 0x7200000000 + 0x40000000).
                                              // StandardAllocator takes its 0xF80000000 arena from the alias
                                              // region, NOT from a probe above the heap.
#define HEAP_MAX     0x00D0000000ull   // 3.25 GB: heap 0x7240000000..0x7310000000, as in the base

// ---- loader.c
typedef struct Module {
    const char *name;
    uint64_t base, size;
    uint64_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint64_t dynamic, init, fini, init_array, init_array_sz, fini_array, fini_array_sz;
    uint64_t symtab, strtab, nsyms;
} Module;

extern Module g_modules[GAME_NMODULES];
Module *loader_module(const char *name);  // NULL if not loaded
extern int g_nmodules;
void loader_load(const char *exefs_dir);  // (again after a reboot: modules are reloaded into wiped memory)
uint64_t loader_find_symbol(const char *name);
const char *loader_symbol_at(uint64_t addr, uint64_t *offset);

// ---- dispatch.c
typedef void (*HostFn)(Cpu *c);
void dispatch_init(void);
GuestFn dispatch_lookup(uint64_t addr);
uint64_t hle_register(const char *name, HostFn fn);  // returns fake guest address
HostFn hle_lookup_impl(const char *name);
void hle_override(uint64_t guest_addr, HostFn fn, const char *name);
void rt_fatal_trace(void) __attribute__((noreturn));
void crash_handler_install(void);  // per thread (alternate signal stack)
void rt_probe_vabort(Cpu *c);      // M2 diagnostic: dump nn::diag VAbortImpl arguments

// ---- kernel.c
typedef struct KThread KThread;
void kernel_init(void);
void kernel_stop_threads(void (*idle)(void));  // reboot: unwind every guest thread and join it (idle: called while waiting)
void kernel_reset(void);                       // reboot: empty handle table, memory map, thread list
KThread *kernel_create_main_thread(uint64_t entry, uint64_t stack_size, int prio);
void kernel_run_main(KThread *t, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4);
uint32_t kernel_current_thread_handle(void);
Cpu *kernel_current_cpu(void);

// ---- ipc.c
typedef struct Service Service;
int ipc_handle_request(Cpu *c, uint32_t handle);
uint32_t ipc_connect_named_port(const char *name);

// ---- in-place reboot (main.c): switch seeds or go back to the start screen without leaving the process
enum { RT_REBOOT_NONE, RT_REBOOT_GAME, RT_REBOOT_TITLE };  // GAME: boot again at once (new seed); TITLE: start screen
void rt_request_reboot(int kind);  // any thread; the window loop (ui_run) returns it and main() carries it out
int rt_reboot_requested(void);
extern volatile int g_rt_unwind;   // set while guest threads are being stopped (kernel.c)
void rt_unwind_point(void);        // guest threads: unwind to thread_main if a reboot is stopping them

// ---- ui (runtime/nvn/metal.m)
int ui_run(void);  // window loop; returns the reboot kind requested (the window stays open)

// ---- helpers
void guest_call(Cpu *c, uint64_t addr);   // call guest function at addr (saves/restores x30)
uint64_t guest_sym(const char *name);     // cached loader_find_symbol, fatal if missing
void *hle_alloc(uint64_t size);           // zeroed guest-visible memory (never freed)
extern const char *g_romfs_dir;

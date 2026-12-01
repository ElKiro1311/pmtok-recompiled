// host_import [mode] [imports] - does importing host memory for the GPU lose stores made to it at the same time? (Windows; it needs a
// Vulkan GPU with VK_EXT_external_memory_host. Not part of the game: it shows why backend_guest_map, runtime/nvn/vulkan/exec.c, imports
// guest memory before the game gets it.)
//
//   clang -O2 tests/host_import.c -o host_import.exe -lvulkan-1
//
// Six threads store to the first byte of every page of 64 MB and read it back at once, while the main thread imports and frees those
// 64 MB over and over. Pinning the pages makes the driver read that byte and write it back: a store in between is lost.
// mode (bits): 1 MEM_WRITE_WATCH, 2 pages touched before, 4 VirtualLock before, 8 new memory for every import, 16 ResetWriteWatch before.
// RX 9070 XT, Windows 11: 4 to 19 lost stores in 30 imports, whatever the mode.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include <process.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#define SIZE (64ull << 20)
#define PAGE 4096
#define NTHREADS 6

static uint8_t *volatile mem;
static volatile LONG go, stop, lost[NTHREADS], rounds[NTHREADS];

static unsigned __stdcall writer(void *arg) {
    int id = (int)(intptr_t)arg;
    uint8_t v = 0;
    while (!stop) {
        uint8_t *m = mem;
        if (!go || !m) { YieldProcessor(); continue; }
        v++;
        for (size_t p = (size_t)id; p < SIZE / PAGE && go; p += NTHREADS) {
            volatile uint8_t *q = m + p * PAGE;
            *q = v;
            for (volatile int k = 0; k < 20; k++) {}
            if (*q != v) InterlockedIncrement(&lost[id]);
        }
        InterlockedIncrement(&rounds[id]);
    }
    return 0;
}

int main(int argc, char **argv) {
    int mode = argc > 1 ? atoi(argv[1]) : 0, n = argc > 2 ? atoi(argv[2]) : 40;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    if (vkCreateInstance(&ici, NULL, &inst)) { printf("no Vulkan\n"); return 1; }
    uint32_t np = 4;
    VkPhysicalDevice pd[4];
    vkEnumeratePhysicalDevices(inst, &np, pd);
    VkPhysicalDeviceProperties pr;
    uint32_t sel = 0;
    for (uint32_t i = 0; i < np; i++) {
        vkGetPhysicalDeviceProperties(pd[i], &pr);
        if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { sel = i; break; }
    }
    vkGetPhysicalDeviceProperties(pd[sel], &pr);
    float prio = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio};
    const char *ext[] = {VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
                             .enabledExtensionCount = 1, .ppEnabledExtensionNames = ext};
    VkDevice dev;
    if (vkCreateDevice(pd[sel], &di, NULL, &dev)) { printf("%s: no VK_EXT_external_memory_host\n", pr.deviceName); return 1; }
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
    for (int i = 0; i < NTHREADS; i++) _beginthreadex(NULL, 0, writer, (void *)(intptr_t)i, 0, NULL);
    for (int k = 0; k < n; k++) {
        if (!mem || (mode & 8)) {
            uint8_t *m = VirtualAlloc(NULL, SIZE, MEM_RESERVE | MEM_COMMIT | ((mode & 1) ? MEM_WRITE_WATCH : 0), PAGE_READWRITE);
            if (!m) { printf("no memory\n"); return 1; }
            if (mode & 2) memset(m, 0, SIZE);
            if (mode & 4) {
                SetProcessWorkingSetSize(GetCurrentProcess(), 1ull << 30, 2ull << 30);
                if (!VirtualLock(m, SIZE)) printf("VirtualLock: %lu\n", GetLastError());
            }
            mem = m;
        }
        if (mode & 16) ResetWriteWatch(mem, SIZE);
        go = 1;
        Sleep(3);
        VkMemoryHostPointerPropertiesEXT mp = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
        VkResult r = props(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, mem, &mp);
        uint32_t type = 0;
        while (type < 32 && !(mp.memoryTypeBits >> type & 1)) type++;
        VkImportMemoryHostPointerInfoEXT imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                                .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = mem};
        VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = SIZE, .memoryTypeIndex = type};
        VkDeviceMemory dm = VK_NULL_HANDLE;
        if (!r) r = vkAllocateMemory(dev, &ai, NULL, &dm);
        if (r) printf("import: %d\n", r);
        Sleep(3);
        go = 0;
        Sleep(4);
        if (dm) vkFreeMemory(dev, dm, NULL);
        if (mode & 8) { uint8_t *m = mem; mem = NULL; Sleep(2); VirtualFree(m, 0, MEM_RELEASE); }
    }
    stop = 1;
    long l = 0, c = 0;
    for (int i = 0; i < NTHREADS; i++) l += lost[i], c += rounds[i];
    printf("%s, mode %d: %d imports, %ld lost stores (%ld rounds)\n", pr.deviceName, mode, n, l, c);
    return l != 0;
}

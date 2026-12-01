## Modules

| module | build id | .text | .rodata | .data+bss | image | syms | imports | exports | SDK strings |
|---|---|---|---|---|---|---|---|---|---|
| main | `bdd6dc7da7a69290` | 0x9888c0 | 0x2d822c | 0xc13000 | 0x1875000 | 786 | 739 | 46 | Nintendo+NintendoSDK_gfx-8_3_1-Release, Nintendo+NintendoWare_Atk-8_3_1-Release, Nintendo+NintendoWare_G3d-8_3_1-Release, Nintendo+NintendoWare_Vfx-8_3_1-Release |
| sdk | `86a2afd863c99062` | 0x540870 | 0x699050 | 0x122000 | 0xcfd000 | 25405 | 13 | 25391 | Nintendo+NintendoSDK_NVN-8_3_1-Release, Nintendo+NintendoSDK_libz-8_3_1-Release, Nintendo+NintendoSdk_nnSdk-8_3_1-Release |
| subsdk0 | `a4b620d9c140a4ac` | 0x36c890 | 0x259ba8 | 0x14d000 | 0x714000 | 11497 | 644 | 10852 | Nintendo+NintendoSDK_movie-8_3_1-Release |

## Imports by exporting module

- **main**: {'sdk': 700, 'unresolved': 12, 'subsdk0': 27}; bound to host HLE: 40; unresolved: __rel_dyn_end, __rel_dyn_start, __rel_plt_end, __rel_plt_start, glslcCompile, glslcCompilePreSpecialized, glslcCompileSpecialized, glslcFinalize, glslcGetDefaultOptions, glslcGetVersion, glslcInitialize, glslcSetAllocator
- **sdk**: {'main': 8, 'unresolved': 5}; bound to host HLE: 0; unresolved: __rel_dyn_end, __rel_dyn_start, __rel_plt_end, __rel_plt_start, nnosGetDefaultUserExceptionStackForApplication
- **subsdk0**: {'main': 7, 'sdk': 633, 'unresolved': 4}; bound to host HLE: 1; unresolved: __rel_dyn_end, __rel_dyn_start, __rel_plt_end, __rel_plt_start

## NVN entry points named in the modules

289 names, 266 implemented, 21 missing:

- `nvnBootstrapLoaderInternal`
- `nvnCUDAInteropFunction`
- `nvnCommandBufferCopyTextureToTextureWithCopyEngineNVX`
- `nvnDevtoolsBootstrap`
- `nvnMemoryPoolBuilderGetReservedAddressesNVX`
- `nvnMemoryPoolBuilderSetBlockLinearAddressNVX`
- `nvnMemoryPoolBuilderSetNativeHandleNVX`
- `nvnMemoryPoolBuilderSetPitchAddressNVX`
- `nvnMemoryPoolBuilderSetSpecialAddressNVX`
- `nvnMemoryPoolGetBlockLinearAddressNVX`
- `nvnMemoryPoolGetNativeHandleNVX`
- `nvnQueueSetTimeoutNVX`
- `nvnQueueSetTimesliceNVX`
- `nvnSetExternalDebuggerEnabledNVX`
- `nvnSetGLInteropNVX`
- `nvnSyncGetNvRmSyncNVX`
- `nvnSyncGetSyncpointsCountNVX`
- `nvnSyncGetSyncpointsNVX`
- `nvnSyncInitializeFromNvRmSyncNVX`
- `nvnSyncSetSyncpointsNVX`
- `nvnTextureGetNvRmSurfaceNVX`

## HOS service names present as strings

| service | in modules | runtime |
|---|---|---|
| `acc:aa` | sdk | **stub** |
| `acc:u0` | sdk | implemented |
| `acc:u1` | sdk | **stub** |
| `aoc:u` | sdk | implemented |
| `apm` | sdk | implemented |
| `appletAE` | sdk | **stub** |
| `appletOE` | sdk | implemented |
| `auddev` | sdk | **stub** |
| `audin:u` | sdk | **stub** |
| `audout:u` | sdk | implemented |
| `audrec:u` | sdk | **stub** |
| `audren:u` | sdk | implemented |
| `bcat:s` | sdk | **stub** |
| `bsd:s` | sdk | **stub** |
| `bsd:u` | sdk | **stub** |
| `btdrv` | sdk | **stub** |
| `btm:u` | sdk | **stub** |
| `caps:su` | sdk | **stub** |
| `caps:u` | sdk | **stub** |
| `friend:a` | sdk | **stub** |
| `fsp-ldr` | sdk | **stub** |
| `fsp-pr` | sdk | **stub** |
| `fsp-srv` | sdk | implemented |
| `hid` | main, sdk | implemented |
| `hid:dbg` | sdk | **stub** |
| `hid:sys` | sdk | implemented |
| `hidbus` | sdk | **stub** |
| `irs` | sdk | **stub** |
| `ldn:u` | sdk | **stub** |
| `lm` | sdk, subsdk0 | implemented |
| `lr` | sdk | **stub** |
| `mii:e` | sdk | **stub** |
| `mii:u` | sdk | **stub** |
| `mm:u` | subsdk0 | **stub** |
| `nfc:user` | sdk | **stub** |
| `nfp:user` | sdk | **stub** |
| `nifm:a` | sdk | **stub** |
| `nifm:u` | sdk | **stub** |
| `nsd:u` | sdk | **stub** |
| `nvdrv` | sdk | **stub** |
| `nvmemp` | sdk | **stub** |
| `pctl:a` | sdk | implemented |
| `pctl:r` | sdk | implemented |
| `pctl:s` | sdk | implemented |
| `pl:u` | sdk | **stub** |
| `prepo:u` | sdk | **stub** |
| `set` | main, sdk | implemented |
| `set:cal` | sdk | **stub** |
| `set:sys` | sdk | implemented |
| `sfdnsres` | sdk | **stub** |
| `sm:` | sdk | implemented |
| `ssl` | sdk | **stub** |
| `tc` | subsdk0 | **stub** |
| `time:a` | sdk | implemented |
| `time:s` | sdk | implemented |
| `time:u` | sdk | implemented |
| `vi:m` | sdk | **stub** |
| `vi:s` | sdk | **stub** |
| `vi:u` | sdk | **stub** |

## SVCs (svc #imm sites)

- **sdk**: 61 distinct, 41 implemented; not implemented: 0x23 0x28 0x2A 0x2F 0x32 0x33 0x36 0x40 0x41 0x43 0x44 0x48 0x49 0x4B 0x50 0x51 0x52 0x53 0x70 0x72

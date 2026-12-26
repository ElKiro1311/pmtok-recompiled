# PMTOK Recomp

[English](README.md) · **Español**

<a href="https://recomplauncher.com/game/pmtok-recompiled"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Port no oficial de **Paper Mario: The Origami King** (Nintendo Switch, 2020, versión 1.0.0) a **Windows** mediante
recompilación estática: el programa del juego se traduce a C, se compila para el procesador de tu PC y se ejecuta
sobre el entorno de [LAS Recomp](https://github.com/peiikai/LASRecomp) (servicios del sistema, núcleo y NVN → Vulkan).
No es un emulador.

> **Aviso legal.** Proyecto de aficionados sin ánimo de lucro, **sin relación con Nintendo ni con Intelligent Systems
> ni respaldado por ellos**. *Paper Mario* es marca de Nintendo; el juego es © Nintendo / Intelligent Systems. Ni este
> repositorio ni sus versiones contienen ningún archivo, código, gráfico, música ni texto del juego. Para jugar hacen
> falta los archivos de **tu propia copia** del juego, ya extraída (`exefs` y `romfs` de la versión 1.0.0); aquí no hay
> instrucciones para conseguirlos. No compartas tu instalación: los archivos del juego son del juego.

## Estado

Alfa, y primera versión pública. Se ha recorrido el juego entero mapa a mapa y combate a combate: 313 de 313 mapas y
78 combates (jefes incluidos) se ven como el original y van a los 30 fotogramas por segundo del juego, o a 60, 90, 120,
144 o 240 con el juego a la misma velocidad (pestaña Vídeo del menú del programa). Una partida de principio a fin está
en marcha: 114 de las 136 filas de la ruta de la historia están hechas.

Se han medido sesiones largas (20 minutos de saltos de mapa: la memoria sube a escalones hasta un suelo de unos
7,3 GB al final, con picos de hasta unos 10,8 GB según el mapa, y no está demostrado que se quede en una meseta) y
una prueba de regresión de imagen compara tres escenas —el título, la
escena inicial y Toad Town— con estadísticas de referencia en cada cambio que toca el renderizador. La resolución interna va de los 900p de la Switch a 1440p y 4K, con SMAA y reescalado
AMD FSR 1.

En [`CHANGELOG.es.txt`](CHANGELOG.es.txt) está lo que cambia en cada versión, en [`CHANGELOG.md`](CHANGELOG.md) lo
mismo en inglés, y en [`docs/RELEASES.md`](docs/RELEASES.md) de qué se hizo cada versión.

## Jugar

**El paquete de la versión.** Descarga `PMTOK-Recomp-<versión>-Windows-x64.zip` de la
[última versión](https://github.com/ElKiro1311/pmtok-recompiled/releases/latest) y descomprímelo donde puedas
escribir (no en Archivos de programa). Haz doble clic en **`play.cmd`**: abre la pantalla de inicio, donde eliges la
carpeta con tu juego ya extraído. La primera vez compila el código del juego para tu PC: de 10 a 30 minutos en un PC
reciente de 8 núcleos, más en uno antiguo, una sola vez. Sitio libre en el disco donde lo descomprimas: unos 8 GB la
primera vez, y después quedan ocupados unos 7,5 GB, con tu copia del juego en el mismo disco (sus archivos se enlazan,
no se copian); desde otro disco, unos 15 GB la primera vez y 14 GB después, porque sus archivos también se copian.
Necesita Windows 10 u 11 de 64 bits, un procesador con AVX2 (2013 o posterior) y una tarjeta gráfica con Vulkan 1.3.

`play-with-options.cmd` arranca el juego directamente una vez preparados los archivos. Solo hay que darle las
**carpetas `exefs` y `romfs` de la versión 1.0.0** (o la carpeta que las contiene); un `romfs.bin` suelto también
vale.

**Con RecompLauncher.** O instálalo con RecompLauncher: descarga la versión, pide esa misma carpeta ya extraída y
compila el código del juego por ti.

**Desde el código.** Ver [Compilar](#compilar).

## Controles y ajustes

Dentro del juego, **F1 o Esc** (el botón Home, o Menos + Más en el mando) abre el menú: controles, movimiento, idioma
de la interfaz (español / inglés), idioma del propio juego, pantalla completa, resolución interna, suavizado, volumen y
reverberación. Los fotogramas por segundo (30 / 60 / 90 / 120 / 144 / 240, siempre a la velocidad del juego) están en
su pestaña Vídeo.

| | Teclado | Mando |
|---|---|---|
| Moverse | W A S D | stick izquierdo |
| A / B / X / Y | K / J / L / I | por posición, como en la Switch |
| L / R, ZL / ZR | Q / E, 1 / 3 | botones superiores y gatillos |
| Agarrar (los dos brazos) | 1 + 3 a la vez | ZL + ZR |
| Más / Menos | Intro / Retroceso | Start / Back |
| Los 1000 brazos (movimiento) | teclado numérico 8 5 4 6 | el giroscopio del mando; sin él, el stick derecho: arriba estira los brazos, pulsarlo los agita |
| Pantalla completa | F11 o Alt + Intro | |

Todos los botones se pueden cambiar en el menú. La vibración del mando conectado sigue la del juego. Las partidas y los
ajustes se guardan al lado del programa.

## Problemas conocidos

- Alfa. Todos los mapas y combates se han recorrido y comprobado uno a uno; una partida completa de principio a fin
  está todavía en marcha.
- Algunos mapas esperan la preparación propia de la historia y pueden caer si se entra sin ella, por ejemplo
  `W6C2_MainHall` y `W6C2_GrowRoom` desde una partida que aún va por el principio.
- Los archivos del juego tienen que ser la **v1.0.0 (1.0.0)**: la versión se comprueba al prepararlos y cada parche
  comprueba la instrucción que sustituye, así que cualquier otra compilación se rechaza.
- Solo se ha jugado en Windows con Vulkan. Los caminos de macOS, Linux y Android del proyecto base existen también
  aquí, pero el juego todavía no se ha recorrido por ellos.
- Sin giroscopio (mandos de Xbox, teclado) el stick derecho hace de sensor de movimiento; el menú del propio juego
  también puede apagar el control por movimiento.

## Compilar

[MSYS2](https://www.msys2.org/) con las herramientas UCRT64 (clang, lld, make, SDL3, FFmpeg, shaderc, SPIRV-Tools,
cabeceras y cargador de Vulkan) y Python 3.12 o posterior; `tools/setup_windows.ps1` lo instala todo en un Windows
recién puesto. Pon tu juego extraído en `extracted/` (o apunta `EOWRECOMP_GAME_DIR` a él) y, desde la carpeta del
repositorio, en una consola MSYS2 UCRT64:

```bash
make gen      # traduce a C tu exefs extraído, en generated/
make -j8      # build/eowgame.dll (el código del juego) y build/pmtok-recomp.exe (el programa)
```

La pantalla de inicio también puede preparar los archivos sola, como en el paquete: ejecuta `build/pmtok-recomp.exe`.

`tools/regression.py` juega tres escenas y las compara con estadísticas de referencia; nada que toque `runtime/nvn` o
`runtime/hle` se acepta sin pasarla.

`make dist` (o `tools/package_windows.sh`) arma el paquete para jugar en `build/dist/`: el ejecutable de versión sin
ventana de consola, las DLL de MSYS2 que necesita, `data/`, las tipografías, el generador del código del juego, zig,
los dos `.cmd` y las licencias. En [`docs/CONTRIBUTING.md`](docs/CONTRIBUTING.md) están los detalles, las pruebas y
las reglas para contribuir.

## Cómo funciona

- **El recompilador** (`tools/gen.py`, `tools/lifter.py`) lee los módulos ARM64 del juego desde `exefs/`, encuentra
  todas las funciones (`.eh_frame`, símbolos, reubicaciones, destinos de llamada y direcciones calculadas) y traduce
  cada instrucción a C, trozo a trozo, resolviendo las tablas de salto con una emulación puntual. El resultado lo
  compila tu propio compilador de C en `eowgame.dll`: el código del juego como código nativo, no una CPU interpretada.
- **El entorno** (`runtime/`) sustituye al sistema operativo de la Switch: objetos del núcleo e hilos, servicios IPC
  (sistema de archivos, sonido, mandos, hora, gestor de aplicaciones) y NVN, la API de gráficos, que se graba desde
  los búferes de comandos del juego y se ejecuta como Vulkan. Todo eso está en
  [ARCHITECTURE.md](docs/ARCHITECTURE.md).
- **El traductor de sombreadores Maxwell** (`runtime/nvn/maxwell/translate.c`) convierte los binarios de
  sombreadores de la Switch en GLSL, que se compila a SPIR-V con shaderc y se guarda en caché. `data/pipe_keys3.bin`
  es la tabla de huellas de sombreadores y pipelines con la que el entorno los precalienta, para que la primera
  partida tenga menos tirones: solo huellas y direcciones, nada del juego, y el entorno la reescribe mientras juegas.
- **Las herramientas de prueba** (`tools/`) manejan el juego desde fuera: control en vivo (`live.py`), una visita a
  cada mapa y cada combate con su captura (`map_tour.py`, `battle_tour.py`), medida del ritmo (`pacing.py`), memoria
  (`memcmp.py`, `stress.py`) y la regresión de imagen (`regression.py`).

## Estructura

| | |
|---|---|
| `runtime/` | el entorno: NVN a Vulkan, servicios, sonido, entrada, menú |
| `tools/` | el recompilador y las herramientas de prueba (control en vivo, recorridos de mapas y combates, regresión) |
| `data/` | huellas de los pipelines gráficos que usa el juego, para compilarlos antes de que hagan falta |
| `docs/` | arquitectura, medidas, variables de entorno, registro de versiones |

## Créditos y licencias

- **[LAS Recomp](https://github.com/peiikai/LASRecomp)**, de Peiikai y sus colaboradores, y
  **[EoWRecomp](https://github.com/Nycolazs/EoWRecomp)**: la base de este proyecto (MIT). De ahí vienen el
  recompilador, el entorno de Horizon, la implementación de NVN, el traductor de sombreadores Maxwell y el
  renderizador Vulkan.
- [SDL 3](https://libsdl.org) (zlib), [FFmpeg](https://ffmpeg.org) (LGPL 2.1+, enlazado dinámicamente),
  [Opus](https://www.opus-codec.org) (BSD, mediante libopus: la música y el sonido de las escenas del juego),
  [Dear ImGui](https://github.com/ocornut/imgui) (MIT), el
  [cargador de Vulkan](https://github.com/KhronosGroup/Vulkan-Loader) (Apache 2.0),
  [volk](https://github.com/zeux/volk) (MIT),
  [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) (MIT),
  [shaderc](https://github.com/google/shaderc) (Apache 2.0), [SMAA](https://github.com/iryoku/smaa) (MIT),
  [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (MIT), las tipografías
  [Baloo 2](https://github.com/EkType/Baloo2) (SIL OFL 1.1) y [DejaVu Sans](https://dejavu-fonts.github.io) (las dos
  sustituyen a las del juego, que son de Nintendo) y [zig](https://ziglang.org) (MIT: el compilador con el que el
  paquete compila el código del juego).
- Herramientas de compilación: [Capstone](https://www.capstone-engine.org) (BSD) y
  [Unicorn](https://www.unicorn-engine.org) (GPL 2.0; los enlaces de Python, BSD),
  [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) (Apache 2.0: validación de sombreadores en las pruebas),
  [zstandard](https://github.com/facebook/zstd) (BSD: los `.zst` que guarda el juego) y [nasm](https://www.nasm.us)
  (para el ensamblador VP9 de FFmpeg). Documentación: [Switchbrew](https://switchbrew.org) y
  [envytools](https://github.com/envytools/envytools).

El paquete de la versión lleva cada una con su licencia en `licenses/`, como lista `LICENSES.txt`, y el código de las
partes (L)GPL (FFmpeg, Unicorn, libiconv y el runtime de GCC) va adjunto a cada versión publicada. Licencia MIT para
el código propio (ver [LICENSE](LICENSE)); los componentes de `third_party/` conservan sus propias licencias. No
cubre nada de Nintendo: *Paper Mario* y todo lo del juego son de Nintendo e Intelligent Systems; este es un proyecto
de aficionados sin relación con ellos.

## Fallos y sugerencias

Abre un [aviso aquí](https://github.com/ElKiro1311/pmtok-recompiled/issues) y adjunta `pmtok-recomp.log`, el registro
que el programa escribe a su lado. No los reportes a LAS Recomp ni a EoWRecomp: este port no es suyo.
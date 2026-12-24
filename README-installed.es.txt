PMTOK Recomp
============

Port no oficial de Paper Mario: The Origami King (Nintendo Switch, versión 1.0.0) a Windows, mediante recompilación
estática: el código del juego se traduce a C y se compila en una biblioteca nativa para tu propio PC la primera vez
que lo preparas. No es un emulador. Este paquete no contiene nada del juego.

Aviso legal: proyecto de aficionados sin ánimo de lucro, sin relación con Nintendo ni Intelligent Systems ni
respaldado por ellos. Paper Mario es marca de Nintendo; el juego es (c) Nintendo / Intelligent Systems. Hace falta tu
propia copia del juego, ya extraída (las carpetas exefs y romfs de la versión 1.0.0, o un romfs.bin suelto); aquí no hay
instrucciones para conseguirla. No compartas tu instalación: los archivos del juego son del juego.

Qué hace falta
--------------
* Windows 10 u 11 de 64 bits, un procesador con AVX2 (Intel Haswell / AMD Excavator, 2013 o posterior).
* Una tarjeta gráfica con Vulkan 1.3 y 4 GB o más de memoria de vídeo.
* Tu propia copia del juego ya extraída, versión 1.0.0: una carpeta con "exefs" y "romfs".
* Sitio libre en el disco donde lo descomprimas: unos 8 GB la primera vez, y después quedan ocupados unos 7,5 GB (una
  imagen de datos de 6,8 GB creada con los archivos del juego, el programa, el código del juego y la caché de
  sombreadores). Eso, con tu copia del juego en el mismo disco: sus archivos se enlazan, no se copian. Desde otro disco
  también se copian: unos 15 GB la primera vez y 14 GB después.

La primera vez
--------------
1. Descomprime este paquete donde puedas escribir (no en Archivos de programa): por ejemplo Documentos\PMTOK.
2. Haz doble clic en play.cmd. Se abre la pantalla de inicio.
3. Game files folder (carpeta de los archivos del juego): elige la carpeta con tus "exefs" y "romfs". Comprueba que
   sea la versión 1.0.0.
4. Set up game files (preparar los archivos): copia los archivos junto al programa, crea los datos del juego y luego
   compila el código del juego para tu procesador. Tarda de 10 a 30 minutos en un PC reciente de 8 núcleos, más en uno antiguo, una sola vez. Deja la ventana abierta
   hasta que diga que los archivos están listos.
5. PLAY (jugar).

A partir de ahí, play.cmd abre la pantalla de inicio y play-with-options.cmd entra directamente al juego. Cuando hay que
preparar los archivos otra vez (por ejemplo, tras una actualización con código del juego nuevo), play-with-options.cmd
abre la pantalla de inicio.

Controles
---------
  moverse: stick izquierdo; teclado W A S D (también la cruceta y las flechas, con "La cruceta se mueve como el stick
           izquierdo")
  A (hablar, confirmar, atacar): botón de la derecha (Xbox B) / K
  B (cancelar): botón de abajo (Xbox A) / J
  X (objetos): botón de arriba (Xbox Y) / L      Y (mapa): botón de la izquierda (Xbox X) / I
  + (menú): Start / Intro       -: Back / Retroceso      L / R: Q / E      ZL / ZR: 1 / 3
  1000 brazos (movimiento): el giroscopio del mando; sin él, el stick derecho (arriba estira)
  Esc o F1: el menú del programa (controles, vídeo, sonido, salir). Su pestaña Controles cambia todos los botones.
  F11 o Alt+Intro: pantalla completa

En el menú del programa (Esc), la pestaña Vídeo elige la tasa de fotogramas: 30 (como en la Switch), 60, 90, 120, 144 o
240. El juego va siempre a su velocidad; más tasa solo hace la imagen más fluida. La misma pestaña tiene la resolución
interna (de 900p a 4K), el suavizado (SMAA) y el reescalado (AMD FSR 1). La tasa y la resolución se aplican la próxima
vez que arranca el juego. El volumen está en la pestaña Sonido; el idioma de la interfaz (español / inglés) y el del
propio juego, en la pestaña Controles.

Qué puede fallar
----------------
* "No game files found in that folder": elige la carpeta que contiene "exefs" y "romfs", no el paquete del juego.
* "Wrong version of the game": este port necesita la 1.0.0, sin actualizaciones.
* La preparación necesita el sitio libre que se dice arriba; deja la ventana abierta mientras trabaja. Si se corta
  (o se llena el disco), libera sitio y vuelve a pulsar Set up game files: rehace solo lo que falta.
* Algunos mapas necesitan la preparación propia de la historia y pueden caer si se entra sin ella (W6C2_MainHall,
  W6C2_GrowRoom desde una partida que aún va por el principio).
* Solo está probado Windows con Vulkan.

Dónde está cada cosa
--------------------
  partidas y ajustes          save\ y pmtok-recomp.ini, junto al programa
  registro del programa       pmtok-recomp.log, junto al programa
  los archivos copiados       extracted\ (bórralo desde la página Game Files de la pantalla de inicio cuando no lo
                              necesites)
  licencias                   LICENSES.txt y licenses\

Fallos
------
Abre un aviso en https://github.com/ElKiro1311/pmtok-recompiled/issues y adjunta pmtok-recomp.log. No los reportes a
LAS Recomp ni a EoWRecomp: este port no es suyo.

Gracias
-------
Hecho sobre LAS Recomp (https://github.com/peiikai/LASRecomp) y EoWRecomp
(https://github.com/Nycolazs/EoWRecomp), MIT; SDL3, FFmpeg, Opus, Vulkan, Dear ImGui, SMAA, FSR 1, zig y las demás
bibliotecas que lista LICENSES.txt. Licencia MIT para el código propio (ver LICENSE).
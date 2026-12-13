# vimp

Mod multijugador no oficial para jugar entre amigos. Funciona como plugin de VISE, asi que sirve en cualquier emulador compatible con VISE (Vodka, LarpCity, Darner, Old Wolf / VIctory, Vesper...). Instalacion paso a paso para cada uno: ver [packaging/LEEME.txt](packaging/LEEME.txt), que tambien va dentro del zip.
Cada jugador usa su propia copia del juego; este repositorio solo tiene código nuestro
(nada del juego, ni ejecutables, ni assets, ni offsets copiados a mano).

Estado: MVP en construcción (hitos H0 a H5 del plan). Instrucciones para jugadores en
[`packaging/LEEME.txt`](packaging/LEEME.txt).

## Piezas

| Carpeta | Qué es |
| --- | --- |
| `proto/` | Protocolo v1 (mensajes, serialización) e interpolación. Solo cabeceras. |
| `net/` | Cliente ENet en su propio hilo y búsqueda de partidas en la LAN (UDP 7778). |
| `server/` | Núcleo del servidor (`vimp_server_core`) y `vimp-server.exe`. El mismo núcleo corre dentro del plugin cuando un jugador elige "Hostear". |
| `client/` | `Session` (lógica de sincronización, independiente del juego), `ViseGame` (natives de VISE), la UI (F8, chat, nombres) y el plugin `vimp-client.asi`. |
| `bot/` | `vimp-bot.exe`: jugador falso para probar con una sola PC. |
| `tests/` | Pruebas: protocolo, interpolación, búsqueda LAN, rechazos del servidor, y una sesión completa de dos clientes contra un servidor real con mundos simulados (`tests/fake_game.hpp`). |
| `third_party/vise/` | Cabeceras del SDK de VISE 0.5.0 (MIT), sin cambios. |

## Cómo funciona

- Red: ENet sobre UDP, puerto 7777. Canal 0 confiable (conexión, chat, autos, dueños), canal 1 no confiable (posiciones a 20 Hz).
- Sin abrir puertos: el host juega en LAN; los amigos lo encuentran con "Buscar partidas en la LAN" (broadcast por cada adaptador de red, así funciona también con Radmin VPN, Hamachi o ZeroTier) o escribiendo su IP.
- Autoridad del dueño: cada cliente manda su personaje y el auto que maneja. El servidor reenvía, limita velocidades y decide quién es dueño de cada auto (pasa al que se sienta al volante).
- Los demás se dibujan 100 ms atrasados, interpolando entre estados y extrapolando un poco si llegan tarde.
- Jugadores remotos: un ped genérico (placeholder) creado con `VISE::_CREATE_PED`, visible, de misión, invencible y sin reacciones; se mueve con `TASK_GO_STRAIGHT_TO_COORD` (caminar/correr/esprintar según la velocidad) y se teletransporta si se aleja más de 6 m.
- Autos remotos: el mismo modelo, creado con `VISE::_CREATE_VEHICLE`, movido con rotación y velocidad corregida cada frame.
- Mundo: el primer jugador (normalmente el host) manda hora y clima cada 5 s; los demás los aplican si difieren.
- Los natives solo se llaman desde el tick de VISE (hilo del script); la red vive en su propio hilo.

## Compilar

Requisitos: CMake 3.24+, un compilador C++20. ENet se descarga solo (FetchContent, v1.3.18).

```
cmake -S . -B build -A x64            # Windows (Visual Studio 2022)
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

En Linux se compila todo igual (el plugin sale como `.so`, útil para pruebas). GitHub Actions compila Windows y Linux en cada push y deja el zip `vimp-windows-x64` como artefacto; un tag `v*` crea una release.

## Pruebas sin el juego

```
build/tests/vimp-tests            # todo
build/tests/vimp-tests session    # dos clientes + servidor + mundos simulados
vimp-server --port 7777
vimp-bot --host 127.0.0.1          # te sigue por tu camino
vimp-bot --host 127.0.0.1 --mode run  # o da vueltas
```

## Hitos

- H0 repo y plugin que carga · H1 lectura del jugador (overlay de datos) · H2 servidor, bot y menú · H3 dos jugadores a pie · H4 vehículos · H5 hora/clima, chat, nombres, reconexión.
- Después: H6 personaje (apariencia sincronizada), H7 servidores públicos (lista, contraseñas, relay/NAT).

## Límites conocidos del MVP

- Mientras escribís en el chat, el juego también recibe las teclas.
- El tráfico y los peatones son distintos en cada PC.
- Armas y daño no se sincronizan todavía.

Licencia MIT.

## Modmee

El cuerpo hecho en Modmee se sincroniza con [Modmee para vimp](https://github.com/Galahad555/modmee-vimp), un fork de
[Modmee Character Editor](https://github.com/Modmee/modmee-character-editor) (GPL-3.0) que agrega una interfaz para
otros mods (`modmee_ext`). vimp solo la llama en tiempo de ejecucion: no incluye codigo de Modmee. Modmee incluye
trabajo de KLVS and Z-ROX.

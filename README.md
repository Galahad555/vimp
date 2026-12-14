# vimp

Unofficial multiplayer mod for playing with friends. It runs as a VISE plugin, so it works in any VISE-compatible emulator (Vodka, LarpCity, Darner, Old Wolf / VIctory, Vesper...). Step-by-step install for each one: see [packaging/README.txt](packaging/README.txt) (in Spanish: [packaging/LEEME.txt](packaging/LEEME.txt)); both go inside the zip.

The in-game menu and messages are in English or Spanish (F8 -> Language, or `language=en|es` in `plugins/vimp.ini`).

Every player uses their own copy of the game; this repository only has our own code
(nothing from the game: no executables, no assets, no hand-copied offsets).

Status: MVP under construction (milestones H0 to H5 done, plus outfit and body sync).

## Download

Releases: <https://github.com/Galahad555/vimp/releases>. The zip has `plugins/vimp-client.asi`, `vimp-server.exe`, `vimp-bot.exe`, the READMEs and two helper scripts.

## Parts

| Folder | What it is |
| --- | --- |
| `proto/` | Protocol (messages, serialization) and interpolation. Headers only. |
| `net/` | ENet client on its own thread and LAN game discovery (UDP 7778). |
| `server/` | Server core (`vimp_server_core`) and `vimp-server.exe`. The same core runs inside the plugin when a player picks "Host". |
| `client/` | `Session` (sync logic, independent of the game), `ViseGame` (VISE natives), the UI (F8, chat, names, languages) and the `vimp-client.asi` plugin. |
| `bot/` | `vimp-bot.exe`: a fake player for testing with a single PC. |
| `tests/` | Tests: protocol, interpolation, LAN discovery, server rejections, and a full session of two clients against a real server with simulated worlds (`tests/fake_game.hpp`). |
| `third_party/vise/` | VISE 0.5.0 SDK headers (MIT), unchanged. |

## How it works

- Network: ENet over UDP, port 7777. Channel 0 reliable (connection, chat, cars, owners), channel 1 unreliable (positions at 20 Hz).
- No port forwarding: the host plays on LAN; friends find the game with "Find LAN games" (broadcast on every network adapter, so it also works with Radmin VPN, Hamachi or ZeroTier) or by typing its IP. Joining puts you next to the host; `/tp [name]` in chat moves you next to a player.
- Owner authority: each client sends its character and the car it drives. The server relays, limits speeds and decides who owns each car (it passes to whoever takes the wheel).
- Others are drawn 100 ms behind, interpolating between states and extrapolating a little when packets are late. Copies are snapped to the local ground.
- Remote players: a ped created with `VISE::_CREATE_PED` (mission entity, invincible, no reactions), dressed in the player's outfit and, with Modmee for vimp, given their body; moved with `TASK_GO_STRAIGHT_TO_COORD` (walk/run/sprint by speed) and teleported if it drifts more than 6 m.
- Remote cars: the same model, created with `VISE::_CREATE_VEHICLE`, moved with rotation and corrected velocity every frame. A client never stacks a second copy of the same car: it takes back the one already there.
- World: the first player (usually the host) sends time and weather every 5 s; the others apply them when they differ. Near each other, the player who was there first (lowest id) is in charge of the area: they share their traffic, parked cars (with the driver's model) and people (pedestrians, shop staff: walking, knocked down, dead), and the others suppress their own population there and show those copies. Far apart, each PC has its own world.
- Cars: the owner sends the car's look (mod items: paint, livery, wheels, parts; and dirt) when it is shared and every 10 s while someone sits in it; copies apply it in a few rounds.
- Passengers: heading for the wheel of a car another player drives turns into getting in the first free passenger seat.
- Fights: player copies record hits (not invincible, 1000 health, a tenth of the damage). A hit by the local player is sent to the victim (`PlayerHit`), whose PC applies the damage with `APPLY_DAMAGE_TO_PED`; every third punch in a row or a heavy blow knocks them down, and a knocked-down player's copy ragdolls on the other screens.
- Natives are only called from the VISE tick (script thread); networking lives on its own thread.

## Build

Requirements: CMake 3.24+, a C++20 compiler. ENet is downloaded automatically (FetchContent, v1.3.18).

```
cmake -S . -B build -A x64            # Windows (Visual Studio 2022)
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux everything builds the same way (the plugin comes out as a `.so`, useful for tests). GitHub Actions builds Windows and Linux on every push and keeps the `vimp-windows-x64` zip as an artifact; publishing a release attaches the zip to it.

## Testing without the game

```
build/tests/vimp-tests            # everything
build/tests/vimp-tests session    # two clients + server + simulated worlds
vimp-server --port 7777
vimp-bot --host 127.0.0.1             # follows you along your own path
vimp-bot --host 127.0.0.1 --mode run  # or runs in circles
```

Bot chat commands: `!follow`, `!come`, `!walk`, `!run`, `!drive`, `!outfit` (Spanish spellings work too).

## Milestones

- H0 repo and loading plugin · H1 player read-out (data overlay) · H2 server, bot and menu · H3 two players on foot · H4 vehicles · H5 time/weather, chat, names, reconnection.
- Then: H6 character (synced look, done for outfits and Modmee bodies), H7 public servers (list, passwords, relay/NAT).

## Known limits

- The world is shared only near the player in charge of the area; hits on people and cars of another player's world are not carried over yet.
- Hits between players are synced; weapons in hand and attack animations are not yet.
- Aiming at another player shows the copy's model name instead of the player's name.

MIT license.

## Modmee

Bodies made in Modmee are synced with [Modmee for vimp](https://github.com/Galahad555/modmee-vimp), a fork of
[Modmee Character Editor](https://github.com/Modmee/modmee-character-editor) (GPL-3.0) that adds an interface for
other mods (`modmee_ext`). vimp only calls it at run time: it contains no Modmee code. Modmee includes
work by KLVS and Z-ROX.

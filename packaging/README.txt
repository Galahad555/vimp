vimp - unofficial multiplayer (test build)
==========================================
(En espanol: LEEME.txt)

What you need (every player)
  - Windows 10/11 and your own copy of the game (build 1.0.2.1) running in a
    VISE-compatible emulator: Vodka, LarpCity, Darner, Old Wolf (victory-rx580),
    VIctory/ReVIctory, Vesper, etc.
  - VISE 0.5.0 or newer installed in the emulator's folder (the one that comes with VISE Menu).
  - This same version of vimp (all players on the same one).

Install (any emulator)
  1. Find VISE's "plugins" folder. It sits next to the .exe that runs the game:
       Vodka ............ next to vodka.exe (or from Vodka's Mods tab)
       LarpCity ......... Larp\bin\ (next to larp.exe)
       Darner ........... next to darner.exe
       Old Wolf / VIctory next to victory.exe (NOTE: not next to OldWolf.exe
                          if they are different folders)
     If you don't have VISE yet, install it with its installer (Install-VISE.cmd) pointing
     at that same folder. You can tell because xinput1_4.dll and the plugins folder appear.
  2. Copy "plugins\vimp-client.asi" into that "plugins" folder
     (where vise-menu.asi already is).
  3. Start the game as usual. At the top left you'll see "vimp ... F8: play online".
     The first time, "plugins\vimp.ini" is created (you can change your name there) and
     "plugins\vimp.log" (the log that helps us when something fails).

Language
  - The menu and messages are in English. For Spanish: F8 -> "Language", or in
    VISE Menu the "Espanol / Spanish" toggle, or language=es in plugins\vimp.ini.

Open the vimp menu
  - F8, or VISE Menu -> "Extensions" -> "vimp - Multiplayer" (everything is there too).
  - While the menu or the chat is open, the game doesn't get the keyboard
    (your character doesn't walk or punch while you type).
  - Old Wolf uses F8 for its own menu: there, open VISE Menu with F4 -> vimp page ->
    "Open the vimp menu on screen", and change the key (see below).

Change the keys
  - In the vimp menu: "Menu key" or "Chat key", Enter, then press the new key.
    Ctrl, Alt or Shift work too (for example Ctrl+T). Esc cancels.
  - Also in plugins\vimp.ini: menu_key=F7, chat_key=Ctrl+T

What you see on screen
  - The status text at the top shows only for a while when the game starts and when
    you connect or disconnect. To keep it: menu -> "Status text always on top".
  - Other players show up as a blue dot on the minimap and the map.
    Turn it off in the menu -> "Players on the map".

Your character (clothes and look)
  - Whatever your character wears (clothes, hair, head, body, tattoos, accessories)
    is sent to the others, and your copy on their screens gets dressed the same. If you
    change clothes, it updates a few seconds later.
  - To change you can use Modmee Character Editor (F5) or the game's clothes.
  - Body (height, muscles, weight, curves, skin colour): needs "Modmee for vimp"
    (https://github.com/Galahad555/modmee-vimp). It's Modmee with a hook for vimp:
    install Modmee as usual and replace plugins\modmee.asi and
    plugins\modmee_core\modmee_core.dll with the ones from modmee-vimp. Every player
    who wants their body to show (and who wants to see the others') needs it.
    Face sliders, hair colour and voice are not sent yet.
  - Everyone needs the same vimp version (0.8.0).
  - To test it alone: the bot dresses like you and copies your body. If you change, type !outfit.

Play on LAN (no port forwarding)
  - If you are in the same house/network, or both use Radmin VPN or Hamachi on the same network:
    1. One presses F8 -> "Host a game (LAN)". Windows may ask whether the emulator's .exe
       can use the network: allow it (private networks).
    2. The other presses F8 -> "Find LAN games", picks the game and presses Enter.
    3. If it doesn't show up, "Join by IP" and type the IP the host sees in their menu.
       The host sees several IPs, one per network of the PC, labelled:
         "(your network, Wi-Fi)" or "(your network, Ethernet)": for friends in the same house.
         "(Radmin VPN)" (26.x.x.x) or "(Hamachi)" (25.x.x.x): for friends over that VPN.
         "(virtual: ..., won't work)": VirtualBox, Hyper-V, WSL, etc. Ignore it.
       You don't need to type the port: without one it's 7777. Add it only
       (e.g. 192.168.100.4:7800) if the host changed the port.
  - When you join you appear next to the host. Later, in the chat: /tp takes you next to
    the host and /tp NAME next to that player.
  - Shared world (cars): when you are near another player, the one who was there first is
    in charge of the area. Their traffic, parked cars and people (pedestrians, shop staff)
    show up on everyone's screen, and the others' games stop making their own there.
    If one of those people gets knocked down or dies, everyone sees it. Far from
    everyone, you have your own world as usual. Hitting people or cars that belong to
    the other player's world doesn't carry over yet (that comes next).
  - Cars keep their paint, parts and dirt on everyone's screen.
  - Passenger: walk to the car another player is driving and press the enter key;
    you go to a passenger seat instead of pulling them out.
  - Fights: punch, kick or shoot the other player and they take the damage on their
    PC. Three punches in a row (or a strong blow) knock them down, and you see them
    fall. Their punch animation doesn't show on your screen yet.
  - T opens the chat (or the key you pick), Enter sends it, Esc closes it.

Test alone, with a bot
  1. In the game: F8 -> "Host a game (LAN)".
  2. Open "Test-with-bot.cmd". The bot follows you along your own path, about 2 seconds
     behind: if you walk it walks, if you run it runs, if you get in a car (driving or as a
     passenger) it gets its own car where you got in, once you've left, and drives
     behind you. It never gets closer than 3 m on foot or 8 m by car: if you stand still,
     it waits. If you get out, it leaves its car parked and goes on foot.
  3. In the game chat: !follow puts it back to following you; !walk, !run or
     !drive make it go in circles (!come moves the circle to where you are).

If something doesn't work
  Send plugins\vimp.log and vise.log (next to the emulator's .exe).
  In vise.log check that it says "matched target image": if not, VISE didn't hook the game.

SLOPE SHOOTER - multiplayer playtest (Linux x86-64: CachyOS / Arch / most distros)
==================================================================================

1. Unpack:      tar xzf slope-shooter-linux-x64.tar.gz
2. Play:        cd SlopeShooter && ./play.sh
   Optional: ./install-desktop.sh adds Slope Shooter (with its icon) to your application menu.
3. Title screen: choose Multiplayer. The server address is already filled in. Type the password you were
   given into the Password box (Tab jumps to it), then press Enter.

Everything it needs (raylib, enet) is in the lib/ folder; it only uses what any desktop already has
(glibc, X11/Wayland-via-XWayland, OpenGL 3.3 graphics drivers). Keep the folder together.
If the server owner turns on the Christmas decorations you'll see them automatically.
Needs a reasonably current distro (glibc 2.39 or newer for the downloads from GitHub; CachyOS/Arch rolling is fine).
Your settings are saved in slope-shooter.cfg next to the game.

Controls
  Mouse         steer and aim
  W             tuck (go faster)         S   brake
  Ctrl          crouch (a bit faster)    Space   jump (time it on a ramp for extra air)
  A / D + mouse while in the air: air-strafe
  Left click    railgun (one shot, one kill)      Right click   zoom
  R restart     Esc menu (Exit to Menu leaves the server)     F11 fullscreen     F1 hide HUD     F5 third person

If it won't start, run it from a terminal and send me what it prints. If it won't connect: check the password
and tell me what the screen says.

HOSTING A LAN PARTY
 ./lan-server.sh --play   starts a server and joins it (without --play: server only). Ctrl+C stops it.
 Everyone else: Multiplayer -> the game finds the server by itself -> Join. Firewall: allow UDP 27960 and 27959.

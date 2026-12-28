# SLOPE SHOOTER

A 3D snowboarding instagib arena shooter written in C with [raylib](https://www.raylib.com/) and [ENet](http://enet.bespin.org/).
Ride down an endless icy slope, tuck for speed, jump the ramps and one-shot everyone with the railgun. Up to 8 players online.

## Build and run

Arch / CachyOS: `sudo pacman -S raylib enet base-devel`, then

    make          # builds ./slope-shooter
    ./slope-shooter
    make linux    # slope-shooter-linux-x64.tar.gz with the needed libraries bundled
    make windows  # cross-compiles slope-shooter-win64.zip (downloads Zig, raylib and ENet; see windows/build.sh)

Controls: mouse steer/aim, W tuck, S brake, Ctrl crouch, Space jump, A/D + mouse air-strafe, LMB railgun, RMB zoom, F5 third person.

## Windows

**Playing (no install, no compiler):**
1. Download `slope-shooter-win64.zip` from the [Releases](../../releases) page and unzip it somewhere (don't run it from inside the zip).
2. Double-click `slope-shooter.exe`. Windows may say "Windows protected your PC" because the game isn't code-signed:
   click **More info**, then **Run anyway**. Allow it through the firewall if asked.
3. Choose **Multiplayer**, type the server password you were given (Tab jumps to the Password box) and press Enter.

Needs 64-bit Windows 10 or newer and a GPU with OpenGL 3.3. Settings are saved in `slope-shooter.cfg` next to the exe.

**Building the Windows version yourself:** the supported way is cross-compiling from Linux (or WSL on Windows):
`make windows` downloads Zig, raylib and ENet into `~/.local/share/slope-shooter-win` and writes `slope-shooter-win64.zip`.
A native Windows build (for example MSYS2/MinGW with raylib and ENet installed, compiling `main.c`) should also work but is untested.

## Multiplayer

Dedicated server (no window):

    SLOPE_PASSWORD=choose-a-password ./slope-shooter --server --port 27960

The password is read from the `SLOPE_PASSWORD` environment variable so it stays out of `ps` and the shell history. Add `--xmas` (or
create a file called `xmas` next to the server binary) to switch on the Christmas decorations for everyone who joins.
Clients type the server address and password on the Multiplayer screen. Your settings are stored in `slope-shooter.cfg`
(git-ignored); `windows/slope-shooter.cfg.example` shows the format used for the default server address in the packaged builds.

## Tests

`./slope-shooter --test-net`, `--test-loop`, `--test-settings`, `--test-solid`, `--test-lagsim` and others run headless.

## Security notes

The server is password-protected, rate limits packets and connections per address, and validates every client packet.
Do not commit passwords, keys or your server address: run `./scripts/check-secrets.sh` before pushing.

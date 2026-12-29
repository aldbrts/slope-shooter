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

### Install on Arch / CachyOS (menu entry + icon)

    sudo pacman -S --needed git base-devel
    git clone https://github.com/aldbrts/slope-shooter.git
    cd slope-shooter/packaging/arch
    makepkg -si

`makepkg` downloads the latest tagged release, builds it, and `-si` installs it with pacman (it asks for your password and pulls in `raylib` and `enet`
automatically). Afterwards "Slope Shooter" is in your application launcher and `slope-shooter` works in a terminal. Update later by pulling the repo and
running `makepkg -si` again; remove with `sudo pacman -R slope-shooter`.

Installed this way, your settings, music cache and your own `.flac` files live in `~/.local/share/slope-shooter`. The package never updates itself
in-game; pacman does that.

Developers: `./packaging/arch/build-local.sh` builds the same package from your working copy (no release needed) into `dist/`; install it with
`sudo pacman -U dist/slope-shooter-0.0.0.local-1-x86_64.pkg.tar.zst`. Without root there is also `./install-desktop.sh` inside the Linux download.

## Windows

**Playing (no install, no compiler):**
1. Download `slope-shooter-win64.zip` from the [Releases](../../releases) page and unzip it somewhere (don't run it from inside the zip).
2. Double-click `Install.bat` for a proper install (Desktop and Start menu icons, plus an entry in Settings → Apps with Uninstall; no administrator needed), or just double-click `slope-shooter.exe` to run it from the folder. Windows may say "Windows protected your PC" because the game isn't code-signed:
   click **More info**, then **Run anyway**. Allow it through the firewall if asked.
3. Choose **Multiplayer**, type the server password you were given (Tab jumps to the Password box) and press Enter.

Needs 64-bit Windows 10 or newer and a GPU with OpenGL 3.3. Settings are saved in `slope-shooter.cfg` next to the exe.

**Building the Windows version yourself:** the supported way is cross-compiling from Linux (or WSL on Windows):
`make windows` downloads Zig, raylib and ENet into `~/.local/share/slope-shooter-win` and writes `slope-shooter-win64.zip`.
A native Windows build (for example MSYS2/MinGW with raylib and ENet installed, compiling `main.c`) should also work but is untested.

## Music

Put `.flac` files next to the game (or in a `music/` folder) and they play as a shuffled playlist (random first track) while you are in a game,
not on the menus. Volume: Settings → Audio → Music. No music is included in the repo or the downloads.

**Only the server needs the files, and everyone hears the same thing.** A dedicated server that has `.flac` files (next to the server binary or in its
`music/` folder) runs one shared shuffled playlist: it tells every player which track is playing and how far in, and each client follows that clock
(players are normally within ~10 ms of each other; a client that falls behind skips ahead, or re-joins if it is far off). A player who joins mid-song
hears it from the right spot. Players who have the same `.flac` files themselves (matched by content, not by name) use their own copies, otherwise
the track is downloaded into memory over the game connection and kept in a `music-cache/` folder next to your settings (max 1.5 GB, safe to delete),
so each track is downloaded only once, ever. Cost: about 1.1 Mbit/s of upload from the server per downloading player. `--music-kbps N` caps the
server's total music traffic (default 12000) and `--no-music` switches the feature off (then everyone shuffles their own files again).
`./scripts/check-music.sh` compares your local `.flac` files with the server's by SHA-256 (`--fix` uploads missing or different ones).

## Updating

Release builds (the downloads on the Releases page) update themselves: if a server says your version is too old, the game asks whether to
update. On Yes it downloads the latest release over HTTPS (using `curl`, which Windows 10+ and most Linux systems have), checks it against the
SHA-256 list published with the release, and after you press Restart swaps in the new files (your settings and music cache are kept) and
reopens. Builds from source (`make`) say `dev` and never touch themselves. Release maintainers: the tag you push (e.g. `v0.2`) becomes the
version, and the workflow publishes `VERSION` and `SHA256SUMS` next to the zips; deploy the matching server first.

## LAN party

Whoever hosts (any PC on the network, the host can play too):

- **Windows:** double-click `LAN-Host.bat` (server window + the game joins it) or `LAN-Server.bat` (server only). If Windows asks about the firewall, click **Allow access** (private networks).
- **Linux / CachyOS:** `./lan-server.sh --play` (or `slope-shooter-lan --play` if you installed the pacman package; both also have a "Host LAN game" menu entry). Without `--play` it's server only. Behind a firewall, allow UDP 27960 and 27959.

Everyone else: open the game → **Multiplayer**. It looks for LAN games by itself and fills in the address; press **Join** (several servers: press the LAN button / F5 to step through them).
The server window also prints the host's address if someone would rather type it. `--lan` makes it a 12-player server with generous music bandwidth;
if the host has `.flac` files in the game folder (`music/` works too) everybody hears the same synced playlist, downloaded over the LAN. LAN discovery only exists on `--lan` servers.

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

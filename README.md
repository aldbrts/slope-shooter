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

**Arch / CachyOS package (menu entry + icon):** `./packaging/arch/build-local.sh` builds a real pacman package from your working copy into `dist/`
(`sudo pacman -U dist/slope-shooter-*.pkg.tar.zst`). It installs `/usr/bin/slope-shooter`, an application-menu entry and the icon. When installed that
way your settings, music cache and your own `.flac` files live in `~/.local/share/slope-shooter`. `packaging/arch/PKGBUILD` is the AUR-style recipe
(builds a tagged GitHub release; see its header). The Linux download also has `./install-desktop.sh` for a menu entry without root.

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

**Only the server needs the files.** A dedicated server that has `.flac` files (next to the server binary or in its `music/` folder) offers them to
every player who has none of their own; each client downloads the current and next track into memory over the game connection
and plays them with the same shuffle. Finished downloads are kept in a `music-cache/` folder next to your settings (max 1.5 GB, safe to delete), so each track is downloaded only once, ever. Players with their own files use those instead. Cost: about 1.1 Mbit/s of upload from the server per
player while they play. `--music-kbps N` caps the server's total music traffic (default 12000) and `--no-music` switches the feature off.

## Updating

Release builds (the downloads on the Releases page) update themselves: if a server says your version is too old, the game asks whether to
update. On Yes it downloads the latest release over HTTPS (using `curl`, which Windows 10+ and most Linux systems have), checks it against the
SHA-256 list published with the release, and after you press Restart swaps in the new files (your settings and music cache are kept) and
reopens. Builds from source (`make`) say `dev` and never touch themselves. Release maintainers: the tag you push (e.g. `v0.2`) becomes the
version, and the workflow publishes `VERSION` and `SHA256SUMS` next to the zips; deploy the matching server first.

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

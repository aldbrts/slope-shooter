// updater.h -- in-game self-update for RELEASE builds (built with -DGAME_VERSION="vX.Y"; a plain `make` build says "dev" and never updates itself).
//
// When a server refuses you because your version is too old, the game asks "Update now?". On Yes it
//   1. copies itself to update-tmp/ and starts that copy as a helper (`--self-update`): a running exe can't be replaced on Windows,
//   2. the helper downloads VERSION, SHA256SUMS and the package for this platform from the project's latest GitHub release
//      (https only, via curl), checks the package against its SHA-256 from SHA256SUMS, and unpacks it with tar,
//   3. once you press "Restart", the game quits; the helper waits for it to exit, swaps in the new program files
//      (never your settings or music cache), starts the new game and exits.
// Nothing is run from the download except the new game itself after the swap. The helper uses no shell: arguments are passed directly.
//
// TO REMOVE: delete this file and the lines marked "UPDATER" in main.c.
#ifndef SLOPE_UPDATER_H
#define SLOPE_UPDATER_H

#ifndef GAME_VERSION
#define GAME_VERSION "dev"
#endif
#include <ctype.h>
#define UPD_BASE "https://github.com/aldbrts/slope-shooter/releases/latest/download/"      // (the project's public release page)
#ifdef _WIN32
#define UPD_ASSET "slope-shooter-win64.zip"
#define UPD_EXE "slope-shooter.exe"
#else
#define UPD_ASSET "slope-shooter-linux-x64.tar.gz"
#define UPD_EXE "slope-shooter"
#endif
#ifndef _WIN32
#include <unistd.h>
#include <sys/wait.h>
#include <errno.h>
#endif

static bool updAvailable(void) { return strcmp(GAME_VERSION, "dev") != 0; }

// ---- small helpers
static void selfExePath(char *out, size_t n) {
    out[0] = 0;
#ifdef _WIN32
    DWORD k = GetModuleFileNameA(NULL, out, (DWORD)n); if (k == 0 || k >= n) out[0] = 0;
#else
    ssize_t k = readlink("/proc/self/exe", out, n - 1); if (k > 0) out[k] = 0; else out[0] = 0;
#endif
}
static void dirOfPath(const char *p, char *out, size_t n) {          // the folder of a file path, without the trailing slash
    snprintf(out, n, "%s", p); char *a = strrchr(out, '/'), *b = strrchr(out, '\\'); char *s = a > b ? a : b; if (s) *s = 0;
}
static bool safeToken(const char *s, size_t maxLen) { size_t n = strlen(s); if (n == 0 || n > maxLen) return false; for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '.' && s[i] != '-' && s[i] != '_') return false; return true; }
static bool safePathArg(const char *s) { if (!*s) return false; for (; *s; s++) if (*s == '"' || *s == '\n' || *s == '\r' || (unsigned char)*s < 32) return false; return true; }
// run a program with an argument list (no shell). wait: block until it ends and return its exit code (-1 = could not start); otherwise detach and return 0.
static const char *spawnLdLib = NULL;                             // Linux: library folder for the next detached spawn (the helper copy lives in update-tmp/, away from lib/)
static int spawnProg(const char *prog, const char *const *argv, const char *cwd, bool wait) {
#ifdef _WIN32
    char cmd[2048]; size_t o = 0; cmd[0] = 0;
    for (int i = 0; argv[i]; i++) { int w = snprintf(cmd + o, sizeof cmd - o, "%s\"%s\"", i ? " " : "", argv[i]); if (w < 0 || (size_t)w >= sizeof cmd - o) return -1; o += (size_t)w; }
    STARTUPINFOA si; PROCESS_INFORMATION pi; memset(&si, 0, sizeof si); memset(&pi, 0, sizeof pi); si.cb = sizeof si;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, cwd, &si, &pi)) return -1;
    DWORD code = 0;
    if (wait) { WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); }
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    (void)prog; return wait ? (int)code : 0;
#else
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (cwd && chdir(cwd) != 0) _exit(126);
        signal(SIGCHLD, SIG_DFL);
        if (spawnLdLib) setenv("LD_LIBRARY_PATH", spawnLdLib, 1);
        if (!wait) setsid();
        execvp(prog, (char *const *)argv); _exit(127);
    }
    if (!wait) return 0;
    int st = 0; if (waitpid(pid, &st, 0) < 0) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
}
static bool pidAlive(long pid) {
#ifdef _WIN32
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid); if (!h) return false;
    bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT; CloseHandle(h); return alive;
#else
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
#endif
}
static void rmTree(const char *path) {
    if (!DirectoryExists(path)) { remove(path); return; }
    FilePathList fl = LoadDirectoryFiles(path);
    for (unsigned i = 0; i < fl.count; i++) { if (DirectoryExists(fl.paths[i])) rmTree(fl.paths[i]); else remove(fl.paths[i]); }
    UnloadDirectoryFiles(fl);
#ifdef _WIN32
    RemoveDirectoryA(path);
#else
    rmdir(path);
#endif
}
static bool copyFileSafe(const char *src, const char *dst, bool exec) {         // copy via a temporary name, then rename: never leaves a half-written file at dst
    int n = 0; unsigned char *d = LoadFileData(src, &n); if (!d || n <= 0) { if (d) UnloadFileData(d); return false; }
    const char *tmp = TextFormat("%s.new", dst); char tmpc[1024]; snprintf(tmpc, sizeof tmpc, "%s", tmp);
    bool ok = SaveFileData(tmpc, d, n); UnloadFileData(d);
#ifndef _WIN32
    if (ok && exec) chmod(tmpc, 0755);
#else
    (void)exec;
    if (ok) remove(dst);
#endif
    if (ok) ok = rename(tmpc, dst) == 0;
    if (!ok) remove(tmpc);
    return ok;
}

// ---- SHA-256
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } Sha256;
static const uint32_t SHA_K[64] = {0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void shaBlock(Sha256 *s, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) { uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10); w[i] = w[i - 16] + s0 + w[i - 7] + s1; }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25), ch = (e & f) ^ (~e & g), t1 = h + S1 + ch + SHA_K[i] + w[i];
        uint32_t S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22), mj = (a & b) ^ (a & c) ^ (b & c), t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}
static void shaInit(Sha256 *s) { static const uint32_t i0[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}; memcpy(s->h, i0, sizeof i0); s->len = 0; s->n = 0; }
static void shaUpdate(Sha256 *s, const uint8_t *p, size_t n) {
    s->len += n;
    while (n) { size_t k = 64 - s->n; if (k > n) k = n; memcpy(s->buf + s->n, p, k); s->n += k; p += k; n -= k; if (s->n == 64) { shaBlock(s, s->buf); s->n = 0; } }
}
static void shaHex(Sha256 *s, char out[65]) {
    uint64_t bits = s->len * 8; uint8_t pad = 0x80; shaUpdate(s, &pad, 1); pad = 0; while (s->n != 56) shaUpdate(s, &pad, 1);
    uint8_t lb[8]; for (int i = 0; i < 8; i++) lb[i] = (uint8_t)(bits >> (56 - 8 * i)); shaUpdate(s, lb, 8);
    for (int i = 0; i < 8; i++) snprintf(out + i * 8, 9, "%08x", s->h[i]);
}
static bool sha256File(const char *path, char out[65]) {
    FILE *f = fopen(path, "rb"); if (!f) return false;
    Sha256 s; shaInit(&s); static uint8_t buf[1 << 16]; size_t k;
    while ((k = fread(buf, 1, sizeof buf, f)) > 0) shaUpdate(&s, buf, k);
    fclose(f); shaHex(&s, out); return true;
}

// ---- the helper process ----------------------------------------------------------------------------------------------------
static void updStatus(const char *dir, const char *kind, const char *text) {
    char tmp[1200], fin[1100]; snprintf(fin, sizeof fin, "%s/status.txt", dir); snprintf(tmp, sizeof tmp, "%s.tmp", fin);
    FILE *f = fopen(tmp, "w"); if (!f) return; fprintf(f, "%s %s\n", kind, text); fclose(f);
#ifdef _WIN32
    remove(fin);
#endif
    rename(tmp, fin);
}
static bool curlGet(const char *base, const char *name, const char *out, const char *maxSize) {
    char url[600]; snprintf(url, sizeof url, "%s%s", base, name);
    const char *proto = getenv("SLOPE_UPDATE_BASE") ? "=https,file" : "=https";                      // (SLOPE_UPDATE_BASE is only for testing the updater against a local folder)
    const char *argv[] = {"curl", "-fsSL", "--proto", proto, "--max-time", "600", "--max-filesize", maxSize, "-o", out, url, NULL};
    return spawnProg("curl", argv, NULL, true) == 0;
}
static bool readLine(const char *path, char *out, size_t n) { FILE *f = fopen(path, "r"); if (!f) return false; bool ok = fgets(out, (int)n, f) != NULL; fclose(f); if (ok) out[strcspn(out, "\r\n")] = 0; return ok; }
static int runSelfUpdate(int argc, char **argv) {                 // `--self-update <appdir> <game pid>`: returns the process exit code
    if (argc < 4 || !safePathArg(argv[2])) return 2;
    char app[900], tmp[1000]; snprintf(app, sizeof app, "%s", argv[2]); snprintf(tmp, sizeof tmp, "%s/update-tmp", app);
    long pid = atol(argv[3]);
    const char *base = getenv("SLOPE_UPDATE_BASE") ? getenv("SLOPE_UPDATE_BASE") : UPD_BASE;
    char p1[1100], p2[1100], p3[1100], line[256];
    #define UFAIL(msg) do { updStatus(tmp, "error", msg); return 1; } while (0)
    updStatus(tmp, "working", "Checking for the latest version...");
    snprintf(p1, sizeof p1, "%s/VERSION", tmp);
    if (!curlGet(base, "VERSION", p1, "1000")) UFAIL("Could not download the version info (is curl installed and are you online?)");
    char ver[64]; if (!readLine(p1, ver, sizeof ver) || !safeToken(ver, 30)) UFAIL("The version info was not valid");
    if (!strcmp(ver, GAME_VERSION)) UFAIL("You already have the newest release; the server may be on another version (ask the host)");
    updStatus(tmp, "working", TextFormat("Downloading %s...", ver));
    snprintf(p2, sizeof p2, "%s/SHA256SUMS", tmp);
    if (!curlGet(base, "SHA256SUMS", p2, "100000")) UFAIL("Could not download the checksum list");
    char want[65] = {0};                                           // the line "<64 hex>  <asset name>"
    { FILE *f = fopen(p2, "r"); while (f && fgets(line, sizeof line, f)) { char hx[80], nm[160]; if (sscanf(line, "%79s %159s", hx, nm) == 2 && strlen(hx) == 64 && !strcmp(nm + (nm[0] == '*'), UPD_ASSET)) { memcpy(want, hx, 64); break; } } if (f) fclose(f); }
    for (int i = 0; i < 64; i++) if (!want[i] || !isxdigit((unsigned char)want[i])) UFAIL("The checksum list has no entry for this platform");
    snprintf(p3, sizeof p3, "%s/%s", tmp, UPD_ASSET);
    if (!curlGet(base, UPD_ASSET, p3, "200000000")) UFAIL("The download failed");
    char got[65]; if (!sha256File(p3, got)) UFAIL("Could not read the download");
    for (int i = 0; i < 64; i++) if (tolower((unsigned char)want[i]) != got[i]) UFAIL("The download did not match its checksum and was discarded");
    updStatus(tmp, "working", "Unpacking...");
    char ext[1100]; snprintf(ext, sizeof ext, "%s/x", tmp); rmTree(ext); mkdirOne(ext);
    { const char *targv[] = {"tar", "-xf", p3, "-C", ext, NULL}; if (spawnProg("tar", targv, NULL, true) != 0) UFAIL("Could not unpack the download (is tar installed?)"); }
    char newExe[1200]; snprintf(newExe, sizeof newExe, "%s/SlopeShooter/%s", ext, UPD_EXE);
    if (!FileExists(newExe)) UFAIL("The download did not contain the game");
    updStatus(tmp, "ready", ver);
    // wait for "Restart" (a file called go), "Later" (cancel), or the game closing
    char go[1100], cancel[1100]; snprintf(go, sizeof go, "%s/go", tmp); snprintf(cancel, sizeof cancel, "%s/cancel", tmp);
    for (int waited = 0; waited < 1800 * 5; waited++) {
        if (FileExists(cancel)) return 0;
        if (FileExists(go) && (!pidAlive(pid) || pid <= 0)) break;
        if (waited == 1800 * 5 - 1) return 0;
#ifdef _WIN32
        Sleep(200);
#else
        usleep(200000);
#endif
    }
    // swap: libraries first, the program last
    char dst[1200], src[1200];
    snprintf(src, sizeof src, "%s/SlopeShooter/lib", ext);
    if (DirectoryExists(src)) {
        snprintf(dst, sizeof dst, "%s/lib", app); mkdirOne(dst);
        FilePathList fl = LoadDirectoryFiles(src);
        for (unsigned i = 0; i < fl.count; i++) { snprintf(dst, sizeof dst, "%s/lib/%s", app, GetFileName(fl.paths[i])); copyFileSafe(fl.paths[i], dst, true); }
        UnloadDirectoryFiles(fl);
    }
    snprintf(src, sizeof src, "%s/SlopeShooter/README.txt", ext); snprintf(dst, sizeof dst, "%s/README.txt", app); if (FileExists(src)) copyFileSafe(src, dst, false);
    snprintf(dst, sizeof dst, "%s/%s", app, UPD_EXE);
#ifdef _WIN32
    char old[1200]; snprintf(old, sizeof old, "%s.old", dst); remove(old);
    if (FileExists(dst) && rename(dst, old) != 0) UFAIL("Could not replace the game (is it still running?)");
    if (!copyFileSafe(newExe, dst, true)) { rename(old, dst); UFAIL("Could not install the new game; the old one was restored"); }
#else
    if (!copyFileSafe(newExe, dst, true)) UFAIL("Could not install the new game");
#endif
    if (!getenv("SLOPE_UPDATE_NORELAUNCH")) { const char *rargv[] = {dst, NULL}; spawnProg(dst, rargv, app, false); }
    return 0;
    #undef UFAIL
}
// at game start: remove what a finished update left behind
static void updCleanup(void) {
    if (!updAvailable()) return;
    rmTree(TextFormat("%supdate-tmp", GetApplicationDirectory()));
    remove(TextFormat("%s%s.old", GetApplicationDirectory(), UPD_EXE));
}

// ---- the game side ---------------------------------------------------------------------------------------------------------
enum { UPD_NONE, UPD_ASK, UPD_RUN, UPD_READY, UPD_FAIL };
static int updState = UPD_NONE;
static char updMsg[200] = "";
static double updLastChange = 0, updPollAt = 0;
static const char *updTmp(void) { return TextFormat("%supdate-tmp", GetApplicationDirectory()); }
static void updStart(void) {                                      // Yes
    char self[1000]; selfExePath(self, sizeof self);
    if (!self[0] || !safePathArg(self)) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "Could not find the game's own file"); return; }
    char app[900]; dirOfPath(self, app, sizeof app); if (!safePathArg(app)) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "Unusable install folder"); return; }
    char tmp[1000]; snprintf(tmp, sizeof tmp, "%s/update-tmp", app);
    rmTree(tmp); mkdirOne(tmp);
    char helper[1100];
#ifdef _WIN32
    snprintf(helper, sizeof helper, "%s/updater.exe", tmp);
#else
    snprintf(helper, sizeof helper, "%s/updater", tmp);
#endif
    if (!copyFileSafe(self, helper, true)) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "Could not prepare the updater (is the folder writable?)"); return; }
    char pidS[24]; snprintf(pidS, sizeof pidS, "%ld",
#ifdef _WIN32
        (long)GetCurrentProcessId()
#else
        (long)getpid()
#endif
    );
    const char *argv[] = {helper, "--self-update", app, pidS, NULL};
    char ldlib[1000]; snprintf(ldlib, sizeof ldlib, "%s/lib", app);
#ifndef _WIN32
    spawnLdLib = ldlib;
#endif
    int sp = spawnProg(helper, argv, tmp, false); spawnLdLib = NULL;
    if (sp != 0) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "Could not start the updater"); return; }
    updState = UPD_RUN; snprintf(updMsg, sizeof updMsg, "Starting..."); updLastChange = GetTime();
}
static void updPoll(void) {                                       // each frame while updating
    if (updState != UPD_RUN && updState != UPD_READY) return;
    double now = GetTime(); if (now - updPollAt < 0.25) return; updPollAt = now;
    char line[300]; if (!readLine(TextFormat("%s/status.txt", updTmp()), line, sizeof line)) { if (now - updLastChange > 60) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "The updater did not start"); } return; }
    char *sp = strchr(line, ' '); if (!sp) return; *sp++ = 0;
    if (!strcmp(line, "working")) { if (strcmp(updMsg, sp)) { snprintf(updMsg, sizeof updMsg, "%s", sp); updLastChange = now; } }
    else if (!strcmp(line, "ready") && updState == UPD_RUN) { updState = UPD_READY; snprintf(updMsg, sizeof updMsg, "%s", sp); }
    else if (!strcmp(line, "error")) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "%s", sp); }
    if (updState == UPD_RUN && now - updLastChange > 300) { updState = UPD_FAIL; snprintf(updMsg, sizeof updMsg, "The update timed out"); }
}
static void updTouch(const char *name) { FILE *f = fopen(TextFormat("%s/%s", updTmp(), name), "w"); if (f) fclose(f); }
#endif

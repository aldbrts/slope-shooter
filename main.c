// SLOPE SHOOTER - snowboard instagib arena (raylib + C)
//
// Ride a banked canyon down an endless cliff face. One railgun, one hit, one frag.
// Controls: Mouse steer/aim | W tuck | S brake | A/D carve-strafe | SPACE jump
//           LMB railgun | RMB zoom | R restart match | F11 fullscreen
//
// Build: see Makefile.   Debug: ./slope-shooter --auto <frames> [shot.png]

#ifdef _WIN32
#include <io.h>                                                // (_get_osfhandle: is the console attached?)
__declspec(dllimport) int __stdcall AttachConsole(unsigned long);
__declspec(dllimport) int __stdcall AllocConsole(void);
// Windows: pull in winsock (for ENet) first, without the GDI/USER parts whose names (Rectangle, CloseWindow, ShowCursor, DrawText...) clash with raylib
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOUSER
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <time.h>
#define localtime_r(t, tmv) (localtime_s((tmv), (t)) ? NULL : (tmv))
#endif
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include "raylib.h"
#include "raymath.h"
#include "rlgl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#if !defined(RAYLIB_VERSION_MAJOR) || RAYLIB_VERSION_MAJOR < 5 || (RAYLIB_VERSION_MAJOR == 5 && RAYLIB_VERSION_MINOR < 5)
#define IsAudioStreamValid IsAudioStreamReady                    // (the dedicated server builds against raylib 5.0, which still calls it "Ready")
#endif
// FLAC decoding (public-domain dr_flac, taken from raylib's own source tree). The stock raylib build has FLAC turned off,
// so we decode ourselves and feed raylib an AudioStream: works with any raylib build.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define DRFLAC_API static
#define DRFLAC_PRIVATE static
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_OGG
#include "third_party/dr_flac.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include <enet/enet.h>
#include <ctype.h>
// Debug key injection (SLOPE_KEYS="DOWN,ENTER,..." in an --auto run): a scripted key press is seen by every IsKeyPressed check, so the real menu
// code can be driven and tested without a human (or synthetic input into someone's desktop).
static int injKey = 0;
static bool injPressed(int k) { return injKey != 0 && injKey == k; }
static bool kpReal(int k) { return IsKeyPressed(k) || injPressed(k); }
#define IsKeyPressed(k) kpReal(k)

// ---------------------------------------------------------------- tuning
#define SLOPE       0.55f    // average descent per unit of -z
#define GRAV        26.0f
#define W_HALF      40.0f    // flat-ish canyon floor half width
#define CLAMP_X     62.0f    // invisible wall on the banked cliffs
#define MAXBOTS     15
#define MAXR        (MAXBOTS + 1)  // rider 0 is the player
static int numBots = 7;        // chosen in the singleplayer menu
#define NR          (numBots + 1)
#define KILL_LIMIT  20
#define RAIL_CD     0.9f
#define KL          140.0f   // kicker spacing
#define KR          22.0f    // kicker ramp length
#define KD          6.0f     // kicker drop length
#define KH          7.0f     // kicker height
#define STREAK_STEP 5         // a message goes out each time a rider's killstreak reaches a multiple of this
// OPEN COURSE help: a rider who has fallen behind the pack is helped to catch up. How much (0..1) is decided by computeAlone; what the
// help DOES is below (less friction plus a push along the direction of travel, fading out near a top speed). Tuned with --test-gap.
#define ALONE_START 35.0f    // a rider this far (m) uphill of the middle of the pack starts to get help...
#define ALONE_RANGE 120.0f   // ...at full strength this much further out
#define VIEW_FRONT  170.0f   // how far (m) you can make out other riders ahead of you / to the side (markers, radar, drawing)...
#define VIEW_BACK   0.5f     // ...and how much farther you see UPHILL (behind you): at 0.5 straight behind is 255 m. Players ahead of the pack are at a
                             // disadvantage (they get shot from behind), so the way back gets a longer view.
#define ALONE_BOOST 0.2f     // at full help ground and air friction drop by this fraction (the push below does most of the work)
static float aloneBoost = ALONE_BOOST;   // (variables so that --test-gap can try other strengths)
static float alonePush = 60.0f;          // extra acceleration (m/s^2) down the slope at full help: gets you back up to speed quickly after a crash...
static float aloneCap = 125.0f;          // ...fading out as you approach this speed (m/s), so the help can't push you into dangerous speeds
#define BANK_X      44.0f    // |x| beyond this is "on the bank" (the canyon floor ends at 40, the invisible wall is at 62)
#define BANK_RATE   1.0f     // inward pull (m/s^2) = BANK_RATE * (seconds spent on the banks)^2: 1 after 1 s, 9 after 3 s, 16 after 4 s...
#define BANK_PULL   160.0f   // ...up to this (about 12 s in); for scale, the bank slope itself pulls you in at ~23
#define BANK_RESET  2.0f     // spend this long off the bank (grounded or flying) and the timer starts again from nothing
#define BANK_CAP    sqrtf(BANK_PULL / BANK_RATE)   // the timer stops growing here (and travels in snapshots as a byte)
#define NCELL       16       // the course is NCELL kicker cells long and then repeats: lap after lap is the same mountain
#define LOOPL       (NCELL * KL)
#define PCZ         (LOOPL / 59.0f)   // pillar row spacing (59 rows per lap)

static const Color FOG = {206, 224, 242, 255};

// ---------------------------------------------------------------- helpers
static float smooth01(float t) { t = Clamp(t, 0, 1); return t * t * (3 - 2 * t); }
static float frand(float a, float b) { return a + (b - a) * (GetRandomValue(0, 10000) / 10000.0f); }
static float wrapPi(float a) {
    if (!isfinite(a)) return 0;                              // (a loop on a huge or infinite angle would never end: a single hostile packet could freeze the server)
    if (a > 4 * PI || a < -4 * PI) a = fmodf(a, 2 * PI);
    while (a > PI) a -= 2 * PI;
    while (a < -PI) a += 2 * PI;
    return a;
}
static unsigned hashu(int a, int b) {
    unsigned h = (unsigned)a * 374761393u + (unsigned)b * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
static float hashf(int a, int b) { return (hashu(a, b) & 0xFFFFFF) / 16777216.0f; }
static int cmod(int c) { return ((c % NCELL) + NCELL) % NCELL; }     // which of the course's cells this (unbounded) cell number is
static Vector3 V3(float x, float y, float z) { return (Vector3){x, y, z}; }
static Vector3 add(Vector3 a, Vector3 b) { return Vector3Add(a, b); }
static Vector3 mul(Vector3 a, float s) { return Vector3Scale(a, s); }
static Vector3 sub(Vector3 a, Vector3 b) { return Vector3Subtract(a, b); }
static float dot(Vector3 a, Vector3 b) { return Vector3DotProduct(a, b); }
// The world is an endless slope whose features repeat every LOOPL metres: terrain(z + k*LOOPL) = terrain(z) + k*SLOPE*LOOPL.
// Two riders on different laps are close to each other when their positions agree modulo LOOPL, so anything that compares
// two riders uses nearImg(): the copy of p (shifted by whole laps, height included) that is closest to ref.
static Vector3 nearImg(Vector3 p, Vector3 ref) {
    float k = roundf((ref.z - p.z) / LOOPL);
    return k == 0 ? p : V3(p.x, p.y + SLOPE * k * LOOPL, p.z + k * LOOPL);
}
static float backK(float dzUp, float d) {          // view-distance multiplier toward a point dzUp metres uphill of you, d metres away
    float b = d > 0.01f ? dzUp / d : 0; return 1.0f + VIEW_BACK * (b < 0 ? 0 : b > 1 ? 1 : b);
}
static float wrapZ(float dz) { return dz - roundf(dz / LOOPL) * LOOPL; }       // a z-difference, as the short way round
static Color lerpCol(Color a, Color b, float t) {
    return (Color){(unsigned char)(a.r + (b.r - a.r) * t), (unsigned char)(a.g + (b.g - a.g) * t),
                   (unsigned char)(a.b + (b.b - a.b) * t), 255};
}

// ---------------------------------------------------------------- obstacle slots
// Every 140 m "cell" has two slots (left / right of the centre lane) in v = 66..134 m below the
// kicker; the ground smooths out from v = 34 on so the approach is easy to ride. A slot holds nothing, a canopy, a backstop wall, a straight tunnel or a curved tunnel.
// The terrain is flattened under slots that have a feature so roofs keep a steady clearance.
enum { OB_NONE, OB_CANOPY, OB_BACKSTOP, OB_TUNNEL, OB_CURVED };
static int slotType(int cell, int slot) {
    float h = hashf(cmod(cell) * 2 + slot, 501);
    return h < 0.10f ? OB_NONE : h < 0.35f ? OB_CANOPY : h < 0.60f ? OB_BACKSTOP : h < 0.80f ? OB_TUNNEL : OB_CURVED;
}
static float flatW(float x, float z) {                  // 0..1 weight of the flat pad around features
    float u = -z;
    int cell = (int)floorf(u / KL);
    float v = u - cell * KL;
    if (v < 34 || v > 140) return 0;
    float wv = smooth01((v - 34) / 32.0f) * smooth01((140 - v) / 6);   // bumps fade out over ~30 m before the features
    float w = 0;
    for (int slot = 0; slot < 2; slot++) {
        if (!slotType(cell, slot)) continue;
        float xa = slot ? 6.0f : -46.0f, xb = slot ? 46.0f : -6.0f;
        float wx = smooth01((x - (xa - 5)) / 5) * smooth01(((xb + 5) - x) / 5);
        if (wx > w) w = wx;
    }
    return wv * w;
}

// ---------------------------------------------------------------- terrain
static float terrainH(float x, float z) {
    float h = SLOPE * z + 0.0025f * x * x;
    float d = fabsf(x) - W_HALF;
    if (d > 0) h += 0.06f * d * d;                       // banked cliff walls
    h += (1.0f - flatW(x, z)) * (1.5f * sinf(z * 0.05609987f + x * 0.04f) + 1.1f * sinf(x * 0.13f - z * 0.07012484f) +
         0.5f * sinf(z * 0.1907399f + x * 0.21f));   // (z frequencies are whole numbers of waves per lap)             // rolling bumps (flattened under obstacle pads)
    float u = -z;                                          // distance travelled downhill
    int cell = (int)floorf(u / KL);
    float v = u - cell * KL;
    float prof = 0;
    if (v < KR) { float s = v / KR; prof = KH * s * s; }  // kicker ramp...
    else if (v < KR + KD) prof = KH * (1 - (v - KR) / KD); // ...and its cliff drop
    if (prof > 0) {
        float kx = (hashf(cmod(cell), 77) - 0.5f) * 44.0f;
        h += prof * (1 - smooth01((fabsf(x - kx) - 8) / 7));
    }
    return h;
}
static Vector3 terrainN(float x, float z) {
    float e = 0.4f;
    float hx = terrainH(x + e, z) - terrainH(x - e, z);
    float hz = terrainH(x, z + e) - terrainH(x, z - e);
    return Vector3Normalize(V3(-hx / (2 * e), 1, -hz / (2 * e)));
}

// ---------------------------------------------------------------- pillars (ice spires)
typedef struct { float x, z, base, r, h; } Pillar;
static Pillar pil[1024];
static int npil;

static void buildPillarsMulti(const float *zs, int nz) {      // spires around EVERY given z (the server has riders far apart)
    npil = 0;
    int done[512], nd = 0;
    for (int q = 0; q < nz; q++) {
      int i0 = (int)floorf((zs[q] - 320) / PCZ), i1 = (int)floorf((zs[q] + 320) / PCZ);
      for (int iz = i0; iz <= i1; iz++) {
        bool dup = false;
        for (int d = 0; d < nd; d++) if (done[d] == iz) { dup = true; break; }
        if (dup) continue;
        if (nd < 512) done[nd++] = iz;
        int izm = ((iz % 59) + 59) % 59;
        for (int ix = -1; ix <= 1; ix++) {
            if (hashf(ix * 13 + 5, izm) > 0.5f) continue;
            float x = ix * 24 + (hashf(ix, izm * 3 + 1) - 0.5f) * 14;
            float z = iz * PCZ + hashf(ix + 9, izm * 5 + 2) * PCZ;
            if (flatW(x, z) > 0.01f) continue;                   // keep spires out of obstacle pads
            if (npil < 1024) pil[npil++] = (Pillar){x, z, terrainH(x, z), 1.7f, 9.0f};
        }
      }
    }
}
static void buildPillars(float cz) { buildPillarsMulti(&cz, 1); }

// ---------------------------------------------------------------- boxes (walls / roofs / posts)
// A box is an oriented footprint (centre, half extents, yaw) with a vertical band measured RELATIVE
// to the terrain under each point: [terrain+lo, terrain+hi]. Walls sink below ground (lo<0); roofs
// hover (lo>0) so riders slide underneath; tops are solid surfaces you can land and ride on.
typedef struct { float x, z, hx, hz, c, s, lo, hi, rad, crown; unsigned char kind, nodraw; } Box;   // kind: 0 wall 1 roof 2 post; crown = ridge height added along the centre line
#define MAXBOX 2800
static Box boxes[MAXBOX];
static int multiCells[256], multiN = -1;
static int nbox = 0, boxCellLo = 1 << 30, boxCellHi = -(1 << 30);
#define TW       4.5f     // tunnel half clear width
#define ROOF_LO  4.6f     // underside height above the ground (was 3.4)
#define ROOF_HI  5.6f
#define WALL_HI  (ROOF_HI - 0.1f)   // tunnel side walls end just under the roof edge (no coplanar faces -> no flicker)
#define WALL_LO  -3.0f
#define SEG      5.5f
#define RR       0.6f     // rider radius
#define CROWN    1.8f     // tunnel roofs are peaked: ridge this far above the edges, sloping down to both sides

static void addBox(float x, float z, float hx, float hz, float yaw, float lo, float hi, int kind) {
    if (nbox >= MAXBOX) return;
    Box *b = &boxes[nbox++];
    b->x = x; b->z = z; b->hx = hx; b->hz = hz; b->c = cosf(yaw); b->s = sinf(yaw);
    b->lo = lo; b->hi = hi; b->kind = (unsigned char)kind; b->rad = sqrtf(hx * hx + hz * hz); b->crown = 0; b->nodraw = 0;
}
static void addRoof(float x, float z, float hx, float hz, float yaw, float lo, float hi, float crown) {
    addBox(x, z, hx, hz, yaw, lo, hi, 1);
    if (nbox > 0) boxes[nbox - 1].crown = crown;
}
// Height of a box's top surface above the terrain at local across-position lx (peaked if crowned).
static float boxTopOff(const Box *b, float lx) { return b->hi + b->crown * (1.0f - fminf(1.0f, fabsf(lx) / b->hx)); }

// Tunnels are DRAWN as one continuous swept shape (no overlapping pieces, so nothing can z-fight), while the
// overlapping boxes above remain as the collision shape. A tunnel is a centreline of joints with a heading at each.
#define MAXJ 12
#define MAXTUN 96
typedef struct { int n; float x[MAXJ], z[MAXJ], yaw[MAXJ]; } Tunnel;
static Tunnel tuns[MAXTUN];
static int ntun = 0;

static void buildSlot(int cell, int slot) {
    int type = slotType(cell, slot);
    if (!type) return;
    float u0 = cell * KL, sd = slot ? 1.0f : -1.0f;
    cell = cmod(cell);                            // (positions use the real cell, everything random uses its place in the lap)
    float xc = sd * ((type == OB_CURVED ? 13.0f : 14.0f) + hashf(cell, 600 + slot) * (type == OB_CURVED ? 3.0f : 8.0f));
    float v0 = 76 + hashf(cell, 700 + slot) * 8;
    #define WZ(v) (-(u0 + (v)))
    if (type == OB_CANOPY) {                      // roof on four posts: shelter from above
        float vc = v0 + 22;
        addBox(xc, WZ(vc), 8.0f, 6.5f, 0, ROOF_LO, ROOF_HI, 1);
        for (int a = -1; a <= 1; a += 2) for (int b = -1; b <= 1; b += 2)
            addBox(xc + a * 7.2f, WZ(vc + b * 5.6f), 0.55f, 0.55f, 0, WALL_LO, ROOF_LO, 2);
    } else if (type == OB_BACKSTOP) {             // wall on the uphill side + flared wings: shelter from behind
        float vw = v0 + 18;
        // One straight wall. Roughly half are square to the slope, the rest slanted either way.
        float h = hashf(cell, 900 + slot), yaw = 0;
        if (h > 0.5f) yaw = (hashf(cell, 910 + slot) > 0.5f ? 1.0f : -1.0f) * (0.5f + hashf(cell, 920 + slot) * 0.3f);
        addBox(xc, WZ(vw), 10.0f, 0.7f, yaw, WALL_LO, 4.6f, 0);
    } else if (type == OB_TUNNEL) {               // straight tunnel
        float L = 44, vc = v0 + L / 2;
        int firstBox = nbox;
        addBox(xc - (TW + 0.5f), WZ(vc), 0.5f, L / 2, 0, WALL_LO, WALL_HI, 0);
        addBox(xc + (TW + 0.5f), WZ(vc), 0.5f, L / 2, 0, WALL_LO, WALL_HI, 0);
        addRoof(xc, WZ(vc), TW + 1.08f, L / 2, 0, ROOF_LO, ROOF_HI, CROWN);
        if (ntun < MAXTUN && nbox - firstBox == 3) {
            Tunnel *T = &tuns[ntun++]; T->n = 9;
            for (int j = 0; j < 9; j++) { T->x[j] = xc; T->z[j] = WZ(v0 + L * j / 8.0f); T->yaw[j] = 0; }
            for (int k = firstBox; k < nbox; k++) boxes[k].nodraw = 1;
        }
    } else {                                      // curved tunnel, bending away from the centre lane
        const int N = 9;
        float theta = 0.6f + hashf(cell, 800 + slot) * 0.35f, px = xc, pv = v0;
        int firstBox = nbox;
        Tunnel *T = ntun < MAXTUN ? &tuns[ntun] : NULL;
        if (T) { T->n = N + 1; T->x[0] = px; T->z[0] = WZ(pv); }
        float segYaw[16];
        for (int i = 0; i < N; i++) {
            float yaw = sd * theta * (i + 0.5f) / N, sx = sinf(yaw), cv = cosf(yaw);
            float mx = px + sx * SEG * 0.5f, mv = pv + cv * SEG * 0.5f, cy = cosf(yaw), sy = sinf(yaw);
            float off = TW + 0.5f;
            addBox(mx - off * cy, WZ(mv) - off * sy, 0.5f, SEG / 2 + 0.5f, yaw, WALL_LO, WALL_HI, 0);
            addBox(mx + off * cy, WZ(mv) + off * sy, 0.5f, SEG / 2 + 0.5f, yaw, WALL_LO, WALL_HI, 0);
            float up = (i & 1) * 0.08f;           // alternate segments sit a hair higher so overlapping roof pieces never z-fight
            addRoof(mx, WZ(mv), TW + 1.08f, SEG / 2 + 0.7f, yaw, ROOF_LO + up, ROOF_HI + up, CROWN);
            px += sx * SEG; pv += cv * SEG;
            segYaw[i] = yaw;
            if (T) { T->x[i + 1] = px; T->z[i + 1] = WZ(pv); }
        }
        if (T && nbox - firstBox == 3 * N) {
            for (int j = 0; j <= N; j++) {          // heading at a joint = average of the two segments that meet there
                float a0 = segYaw[j > 0 ? j - 1 : 0], a1 = segYaw[j < N ? j : N - 1];
                T->yaw[j] = 0.5f * (a0 + a1);
            }
            ntun++;
            for (int k = firstBox; k < nbox; k++) boxes[k].nodraw = 1;
        }
    }
    #undef WZ
}

// (Re)build the boxes for the cells around z = cz; only does work when the window moves a whole cell.
static void ensureObstacles(float cz) {
    int lo = (int)floorf(-(cz + 330) / KL), hi = (int)floorf(-(cz - 330) / KL);
    if (lo == boxCellLo && hi == boxCellHi) return;
    boxCellLo = lo; boxCellHi = hi; nbox = 0; ntun = 0; multiN = -1;
    for (int c = lo; c <= hi; c++) { buildSlot(c, 0); buildSlot(c, 1); }
}

// Server: obstacles around EVERY rider, not just the middle of the pack. (When two riders were far apart, the
// window centred on their average held neither of them and the one outside it rode straight through walls.)
static void ensureObstaclesMulti(const float *zs, int nz) {
    int cells[256], nc = 0;
    for (int q = 0; q < nz; q++) {
        int lo = (int)floorf(-(zs[q] + 330) / KL), hi = (int)floorf(-(zs[q] - 330) / KL);
        for (int c = lo; c <= hi && nc < 256; c++) {
            bool dup = false;
            for (int k = 0; k < nc; k++) if (cells[k] == c) { dup = true; break; }
            if (!dup) cells[nc++] = c;
        }
    }
    if (multiN == nc && !memcmp(multiCells, cells, sizeof(int) * nc)) return;     // same cells as last tick
    nbox = 0; ntun = 0; boxCellLo = 1 << 30; boxCellHi = -(1 << 30);
    memcpy(multiCells, cells, sizeof(int) * nc); multiN = nc;
    for (int k = 0; k < nc; k++) { buildSlot(cells[k], 0); buildSlot(cells[k], 1); }
}

// Height of the surface a rider with feet at feetY would stand on: terrain, or the top of a box
// they are above (landing on roofs / walls).
static float groundH(float x, float z, float feetY) {
    float g = terrainH(x, z), best = g;
    for (int i = 0; i < nbox; i++) {
        Box *b = &boxes[i];
        float dx = x - b->x, dz = z - b->z;
        if (dx * dx + dz * dz > (b->rad + 1) * (b->rad + 1)) continue;
        float lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
        if (fabsf(lx) > b->hx + 0.2f || fabsf(lz) > b->hz + 0.2f) continue;
        float top = g + boxTopOff(b, lx);
        if (feetY >= top - 1.2f && top > best) best = top;
    }
    return best;
}

// Surface normal under a rider: terrain, or the (peaked) top of a box they are standing on. Using the real
// surface is what makes a rider on a roof slide sideways down the pitch instead of just straight downhill.
static Vector3 groundN(float x, float z, float feetY) {
    const float e = 0.4f;
    float gx = (groundH(x + e, z, feetY) - groundH(x - e, z, feetY)) / (2 * e);
    float gz = (groundH(x, z + e, feetY) - groundH(x, z - e, feetY)) / (2 * e);
    if (gx * gx + gz * gz > 1.6f * 1.6f) {          // at a box edge: the sample straddles a drop, use the terrain
        gx = (terrainH(x + e, z) - terrainH(x - e, z)) / (2 * e);
        gz = (terrainH(x, z + e) - terrainH(x, z - e)) / (2 * e);
    }
    return Vector3Normalize(V3(-gx, 1, -gz));
}

// Distance along ray to the first pillar / box hit (maxd if none). No terrain.
static float rayObstacles(Vector3 o, Vector3 d, float maxd) {
    float best = maxd;
    for (int i = 0; i < npil; i++) {
        Pillar *p = &pil[i];
        float ox = o.x - p->x, oz = o.z - p->z;
        float a = d.x * d.x + d.z * d.z;
        if (a < 1e-6f) continue;
        float b = ox * d.x + oz * d.z, c = ox * ox + oz * oz - p->r * p->r;
        float disc = b * b - a * c;
        if (disc < 0) continue;
        float t = (-b - sqrtf(disc)) / a;
        if (t < 0 || t >= best) continue;
        float y = o.y + d.y * t;
        if (y > p->base - 3 && y < p->base + p->h) best = t;
    }
    for (int i = 0; i < nbox; i++) {
        Box *b = &boxes[i];
        float ox = o.x - b->x, oz = o.z - b->z;
        float lox = ox * b->c + oz * b->s, loz = ox * b->s - oz * b->c;
        float ldx = d.x * b->c + d.z * b->s, ldz = d.x * b->s - d.z * b->c;
        float t0 = 0, t1 = best;
        if (fabsf(ldx) < 1e-6f) { if (fabsf(lox) > b->hx) continue; }
        else {
            float a = (-b->hx - lox) / ldx, c = (b->hx - lox) / ldx;
            if (a > c) { float tmp = a; a = c; c = tmp; }
            if (a > t0) t0 = a;
            if (c < t1) t1 = c;
        }
        if (fabsf(ldz) < 1e-6f) { if (fabsf(loz) > b->hz) continue; }
        else {
            float a = (-b->hz - loz) / ldz, c = (b->hz - loz) / ldz;
            if (a > c) { float tmp = a; a = c; c = tmp; }
            if (a > t0) t0 = a;
            if (c < t1) t1 = c;
        }
        if (t0 > t1) continue;
        float span = t1 - t0;
        int n = (int)(span / 0.5f) + 2;                       // sample the part of the ray inside the footprint
        for (int k = 0; k < n; k++) {
            float t = t0 + 0.001f + (span - 0.002f > 0 ? span - 0.002f : 0) * k / (float)(n - 1);
            Vector3 q = add(o, mul(d, t));
            float y = q.y - terrainH(q.x, q.z);
            if (y >= b->lo && y <= boxTopOff(b, lox + ldx * t)) { best = t; break; }
        }
    }
    return best;
}

// Distance along ray to the first terrain / pillar / box hit (maxd if none).
static float rayWorld(Vector3 o, Vector3 d, float maxd) {
    float best = rayObstacles(o, d, maxd);
    for (float t = 1.0f; t < best; t += 1.5f) {
        Vector3 q = add(o, mul(d, t));
        if (q.y < terrainH(q.x, q.z)) { best = t; break; }
    }
    return best;
}

// ---------------------------------------------------------------- riders
typedef struct { float fwd, strafe; bool brake, jump, crouch; } Input;

typedef struct {
    Vector3 pos, vel;
    float yaw, pitch;
    bool grounded, alive;
    float respawn, cd, jumpLock;
    bool voted, isHum;         // online: voted to restart the match / is a human player (not a bot)
    float bankOff;             // seconds since last on a bank (capped at BANK_RESET)
    float bankT;               // seconds spent on the banked walls (they only hold you for a while: see stepRider)
    float alone;               // 0..1: how far this rider is from every other rider (see computeAlone): less friction when alone
    int kills, deaths;
    int streak;                // kills in a row without dying (5 or more: on fire)
    Color col;
    const char *name;
    // AI
    int aimAt;                 // rider this one is currently aiming at (-1 = nobody): drives the HUD warning arrows
    int target;
    float aimT, react, thinkT, strafeT, strafe, stuckT, phase;
} Rider;

static Rider R[MAXR];
static bool over = false;
static int winner = -1;
static float gameTime = 0;
static float landImpact = 0;     // set by physics when the player lands hard
static bool autoplay = false;
static int stuckRespawns = 0;     // diagnostics: bots that had to be teleported because they were stuck
static bool oldLaunch = false;
static float launchKeep = 0.75f;  // fraction of ramp climb speed kept on a plain (no-jump) launch
static float launchPop = 4.5f;   // minimum upward speed (m/s) when leaving a ramp   // test only: A/B against the previous launch logic

// ---------------------------------------------------------------- particles / beams / feed
typedef struct { Vector3 p, v; float life, max, size; Color c; bool grav; } Part;
static Part parts[900];
static int partIdx;
static bool wOff = false, wOffLocal = false;   // experiment: W (tuck / forward input) does nothing. wOff is what applies now; online the server decides (MSG_RULES)
static float airK = 0.0012f;   // air resistance: deceleration = airK * speed^2 (ground friction is ~3.5x this), which is what caps your top speed
static bool replaying = false;   // client prediction re-running old inputs: no sounds/particles/camera kicks
static void emit(Vector3 p, Vector3 v, float life, float size, Color c, bool grav) {
    if (replaying) return;
    Part *q = &parts[partIdx++ % 900];
    *q = (Part){p, v, life, life, size, c, grav};
}
typedef struct { Vector3 a, b; Color c; float life; } Beam;
static Beam beams[24];
static int beamIdx;
static void addBeam(Vector3 a, Vector3 b, Color c) { beams[beamIdx++ % 24] = (Beam){a, b, c, 0.45f}; }

// The server queues what happened this tick (shots, kills) and sends it to every client so they can draw beams,
// play sounds and fill the kill feed. Entry layouts: shot = 1, shooter, 6 floats; kill = 2, killer, victim.
static bool serverMode = false;
static uint8_t evBuf[1100];
static int evLen = 0, evCnt = 0;
static void evShot(int shooter, Vector3 a, Vector3 b) {
    if (!serverMode || evLen + 26 > (int)sizeof evBuf) return;
    float f[6] = {a.x, a.y, a.z, b.x, b.y, b.z};
    evBuf[evLen] = 1; evBuf[evLen + 1] = (uint8_t)shooter; memcpy(evBuf + evLen + 2, f, 24);
    evLen += 26; evCnt++;
}
static void evKill(int killer, int victim) {
    if (!serverMode || evLen + 3 > (int)sizeof evBuf) return;
    evBuf[evLen++] = 2; evBuf[evLen++] = (uint8_t)killer; evBuf[evLen++] = (uint8_t)victim; evCnt++;
}

static char feed[6][80];
static float feedLife[6];
static void pushFeed(const char *s) {
    for (int i = 5; i > 0; i--) { memcpy(feed[i], feed[i - 1], 80); feedLife[i] = feedLife[i - 1]; }
    snprintf(feed[0], 80, "%s", s);
    feedLife[0] = 6.0f;
}

static Sound sShot, sKill, sDie, sJump, sCrunch;
static bool audioOK = false;
static float volMaster = 1.0f, volAmbient = 1.0f, volPlayer = 1.0f, volMusic = 0.6f;   // set in the Audio menu

// ---- music: every .flac next to the game (or in a music/ folder) is shuffled into a playlist that plays from the moment the
// game starts, through menus, matches and restart votes, until you quit. It never looks at the match state.
// Signal path (kept as clean as possible): FLAC -> decoded to 32-bit float (bit-exact) -> ring buffer -> raylib stream -> mixer.
// The audio thread pulls from a ~6 s ring buffer, so a slow frame in the game can't starve the sound device (that was the stutter).
#define MAXTRACKS 64
#define MUS_CHUNK 4096                                           // frames decoded per call
#define MUS_RING (1 << 18)                                       // ring capacity in frames (~5.9 s at 44.1 kHz)
static char trackPath[MAXTRACKS][512];
static int nTracks = 0, trackOrder[MAXTRACKS], orderPos = 0, lastTrack = -1;
static drflac *mFlac = NULL;
static AudioStream mStream;
static bool mStreamOk = false, musicOn = false;
static unsigned mRate = 0, mRng = 1;
static float mVolSet = -1.0f, mGain = 0.0f;                      // mGain fades the music in/out (0..1) as you enter/leave a game
static bool mPaused = true;
static float *mRing = NULL;                                      // interleaved stereo floats
static atomic_ullong mWr = 0, mRd = 0;                           // frames written / read (only ever increase; single producer, single consumer)
static atomic_uint mUnderruns = 0;
static unsigned mLoggedUnder = 0;
static bool mRemote = false;                                     // the tracks come from the server (we have no .flac files of our own)
static void musicRemoteTick(void);                               // (network part, below) each frame: requests data, opens the decoder once enough has arrived
static bool musicRemoteSafe(void);                               // enough of the current track is downloaded ahead of the decoder
static bool musicRemoteNext(void);                               // switch to the prefetched next track; false = it hasn't arrived yet
static bool syncOn = false;                                      // following the server's shared playlist clock (see "synced music" below)
static void syncStop(void);
static long long syncDebt = 0;                                   // sync: frames of silence still to insert (the ring is usually full, so it is paid out as space frees up)
static long long headPos = 0;                                    // sync: decode head = frame index within the current track (the ring holds the audio between what is playing and here)
static unsigned mNextRate = 0;                                   // set when the next track has another sample rate: the stream is rebuilt once the ring drains
static unsigned mRand(void) { mRng ^= mRng << 13; mRng ^= mRng >> 17; mRng ^= mRng << 5; return mRng; }
static void musicShuffle(void) {                                 // Fisher-Yates; a new round never starts with the track that just played
    for (int i = 0; i < nTracks; i++) trackOrder[i] = i;
    for (int i = nTracks - 1; i > 0; i--) { int j = (int)(mRand() % (unsigned)(i + 1)); int t = trackOrder[i]; trackOrder[i] = trackOrder[j]; trackOrder[j] = t; }
    if (nTracks > 1 && trackOrder[0] == lastTrack) { int t = trackOrder[0]; trackOrder[0] = trackOrder[1]; trackOrder[1] = t; }
    orderPos = 0;
}
static void musicScan(void) {
    const char *dirs[4] = {".", GetApplicationDirectory(), "music", TextFormat("%smusic", GetApplicationDirectory())};
    for (int d = 0; d < 4; d++) {
        FilePathList fl = LoadDirectoryFilesEx(dirs[d], ".flac", false);
        for (unsigned i = 0; i < fl.count && nTracks < MAXTRACKS; i++) {
            bool dup = false;                                    // the same file reached through two of the folders
            for (int k = 0; k < nTracks; k++) if (!strcmp(GetFileName(trackPath[k]), GetFileName(fl.paths[i]))) dup = true;
            if (!dup) snprintf(trackPath[nTracks++], sizeof trackPath[0], "%s", fl.paths[i]);
        }
        UnloadDirectoryFiles(fl);
    }
}
// audio thread: copy frames out of the ring (silence on underrun)
static void musicCallback(void *buffer, unsigned int frames) {
    float *out = (float *)buffer;
    unsigned long long rd = atomic_load_explicit(&mRd, memory_order_relaxed), wr = atomic_load_explicit(&mWr, memory_order_acquire);
    unsigned avail = (unsigned)(wr - rd), n = avail < frames ? avail : frames;
    for (unsigned i = 0; i < n; i++) { size_t p = (size_t)((rd + i) & (MUS_RING - 1)) * 2; out[i * 2] = mRing[p]; out[i * 2 + 1] = mRing[p + 1]; }
    if (n < frames) { memset(out + (size_t)n * 2, 0, (size_t)(frames - n) * 2 * sizeof(float)); if (mStreamOk) atomic_fetch_add(&mUnderruns, 1); }
    atomic_store_explicit(&mRd, rd + n, memory_order_release);
}
static bool musicOpenNext(void) {                                // open the next track in the shuffle; false if none can be played
    for (int tries = 0; tries < nTracks; tries++) {
        if (orderPos >= nTracks) musicShuffle();
        int t = trackOrder[orderPos++];
        drflac *f = drflac_open_file(trackPath[t], NULL);
        if (!f || f->channels < 1 || f->channels > 8) { if (f) drflac_close(f); continue; }
        if (mFlac) drflac_close(mFlac);
        mFlac = f; lastTrack = t;
        if (mStreamOk && mRate != f->sampleRate) mNextRate = f->sampleRate;
        else if (!mStreamOk) mNextRate = f->sampleRate;
        return true;
    }
    return false;
}
// main thread: decode into the ring (bit-exact float), up to maxChunks per call. Returns false if the playlist can't continue.
static bool musicFill(int maxChunks) {
    static float tmp[MUS_CHUNK * 8];
    for (int c = 0; c < maxChunks; c++) {
        if (mNextRate || !mFlac) break;                          // waiting for the ring to drain before a sample-rate change (or nothing opened yet)
        if (mRemote && !musicRemoteSafe()) break;                // (downloaded music: never decode past what has arrived)
        unsigned long long wr = atomic_load_explicit(&mWr, memory_order_relaxed), rd = atomic_load_explicit(&mRd, memory_order_acquire);
        if (MUS_RING - (size_t)(wr - rd) < MUS_CHUNK) break;      // ring full
        if (syncDebt > 0) {                                      // we are ahead of the server's clock: wait it out with silence
            size_t n = syncDebt < MUS_CHUNK ? (size_t)syncDebt : MUS_CHUNK;
            for (size_t q = 0; q < n; q++) { size_t p = (size_t)((wr + q) & (MUS_RING - 1)) * 2; mRing[p] = mRing[p + 1] = 0.0f; }
            atomic_store_explicit(&mWr, wr + n, memory_order_release); syncDebt -= (long long)n; continue;
        }
        int ch = (int)mFlac->channels;
        int got = (int)drflac_read_pcm_frames_f32(mFlac, MUS_CHUNK, tmp);
        if (got <= 0) {                                          // end of track (or unreadable): straight on to the next, no gap
            if (mRemote) { if (!musicRemoteNext()) break; c--; continue; }
            if (!musicOpenNext()) return false;
            c--; continue;
        }
        for (int i = 0; i < got; i++) {
            size_t p = (size_t)((wr + (unsigned)i) & (MUS_RING - 1)) * 2;
            mRing[p] = tmp[i * ch]; mRing[p + 1] = ch >= 2 ? tmp[i * ch + 1] : tmp[i * ch];
        }
        atomic_store_explicit(&mWr, wr + (unsigned)got, memory_order_release); headPos += got;
    }
    return true;
}
static void musicStartStream(unsigned rate) {
    if (mStreamOk) { SetAudioStreamCallback(mStream, NULL); StopAudioStream(mStream); UnloadAudioStream(mStream); mStreamOk = false; }
    mStream = LoadAudioStream(rate, 32, 2);                      // 32-bit float samples: nothing is squeezed to 16 bits on the way
    mRate = rate; mNextRate = 0; mVolSet = -1.0f;
    if (!IsAudioStreamValid(mStream)) return;
    SetAudioStreamCallback(mStream, musicCallback);
    mStreamOk = true;
    PlayAudioStream(mStream);
    if (mPaused) PauseAudioStream(mStream);                      // (a rebuilt stream keeps the playing / paused state)
}
static void musicInit(void) {
    if (!audioOK || (autoplay && !getenv("SLOPE_MUSIC"))) return;      // (SLOPE_MUSIC=1: debug runs with music)
    musicScan();
    if (nTracks == 0) return;
    mRng = (unsigned)time(NULL) * 2654435761u ^ (unsigned)(GetTime() * 1e6) ^ 0x9e3779b9u; if (!mRng) mRng = 1;
    for (int i = 0; i < 8; i++) mRand();
    mRing = (float *)calloc((size_t)MUS_RING * 2, sizeof(float));
    if (!mRing) return;
    musicShuffle();                                              // the first track is the first of a random shuffle
    if (!musicOpenNext()) return;
    musicOn = true;
    unsigned r = mNextRate; mNextRate = 0;
    musicFill(40);                                               // ~4 s buffered, ready for the moment you enter a game
    mPaused = true; mGain = 0.0f;
    musicStartStream(r);
    musicOn = mStreamOk;
    if (musicOn) TraceLog(LOG_INFO, "MUSIC: %d tracks, starting with %s", nTracks, GetFileName(trackPath[lastTrack]));
}
// `inGame`: music plays only while a game is running (match, pause menu, restart vote...), not on the title / setup / multiplayer screens
static void musicUpdate(bool inGame) {
    if (!musicOn) return;
    float dt = GetFrameTime(); if (dt > 0.1f) dt = 0.1f;
    mGain = Clamp(mGain + (inGame ? dt / 1.2f : -dt / 0.4f), 0.0f, 1.0f);        // slow fade in, quicker fade out
    if (syncOn) {                                                // synced: no stream while out of the game; entering it starts at the server's position
        if (inGame && mPaused) { mPaused = false; TraceLog(LOG_INFO, "MUSIC: game started, joining the server's playlist"); }
        if (!inGame && !mPaused && mGain <= 0.0f) { syncStop(); mPaused = true; TraceLog(LOG_INFO, "MUSIC: left the game, music stopped"); }
    } else {
    if (inGame && mPaused && mStreamOk) { ResumeAudioStream(mStream); mPaused = false; TraceLog(LOG_INFO, "MUSIC: game started, music in"); }
    if (!inGame && !mPaused && mGain <= 0.0f && mStreamOk) { PauseAudioStream(mStream); mPaused = true; TraceLog(LOG_INFO, "MUSIC: left the game, music paused"); }
    }          // paused: the playlist position is kept
    float v = 0.6f * volMusic * mGain * mGain;
    if (mStreamOk && v != mVolSet) { SetAudioStreamVolume(mStream, v); mVolSet = v; }
    if (mNextRate && atomic_load(&mRd) == atomic_load(&mWr)) musicStartStream(mNextRate);   // sample rate changed: new stream once the old one has played out
    if (!musicFill(8)) { musicOn = false; return; }
    unsigned u = atomic_load(&mUnderruns); if (u != mLoggedUnder) { mLoggedUnder = u; TraceLog(LOG_WARNING, "MUSIC: audio underrun #%u", u); }
}
static void musicClose(void) {
    musicOn = false; mRemote = false;
    if (mStreamOk) { SetAudioStreamCallback(mStream, NULL); StopAudioStream(mStream); UnloadAudioStream(mStream); mStreamOk = false; }
    if (mFlac) { drflac_close(mFlac); mFlac = NULL; }
    free(mRing); mRing = NULL;
}
static void playAt(Sound s, Vector3 at, float base) {
    if (!audioOK) return;
    float d = Vector3Distance(nearImg(at, R[0].pos), R[0].pos);
    float v = base * volPlayer * Clamp(1.0f - d / 220.0f, 0, 1);
    if (v < 0.02f) return;
    SetSoundVolume(s, v);
    PlaySound(s);
}
static Sound makeSound(float dur, float f0, float f1, float noise, float decay) {
    int rate = 22050, n = (int)(dur * rate);
    short *d = malloc(n * sizeof(short));
    float ph = 0, lp = 0;
    for (int i = 0; i < n; i++) {
        float t = (float)i / n;
        ph += 2 * PI * (f0 + (f1 - f0) * t) / rate;
        float s = sinf(ph) * (1 - noise) + (GetRandomValue(-1000, 1000) / 1000.0f) * noise;
        lp += (s - lp) * 0.18f;                       // low-pass: rounds off harsh highs
        float atk = fminf(1.0f, i / 200.0f);          // short fade-in avoids clicks
        d[i] = (short)(lp * atk * expf(-t * decay) * 12000);
    }
    Wave w = {.frameCount = n, .sampleRate = rate, .sampleSize = 16, .channels = 1, .data = d};
    Sound s = LoadSoundFromWave(w);
    free(d);
    return s;
}

// Soft looping snow "woosh": heavily low-passed noise with a slow swell (no crackle).
static Sound makeCrunch(void) {
    int rate = 22050, n = (int)(0.8f * rate);
    short *d = malloc(n * sizeof(short));
    float lp = 0, lp2 = 0, lp3 = 0;
    for (int i = 0; i < n; i++) {
        float nz = GetRandomValue(-1000, 1000) / 1000.0f;
        lp += (nz - lp) * 0.07f;
        lp2 += (lp - lp2) * 0.07f;
        lp3 += (lp2 - lp3) * 0.12f;
        float t = (float)i / n;
        float swell = 0.65f + 0.35f * sinf(2 * PI * 2.0f * t);   // two gentle swells per loop
        float win = sinf(PI * t); win *= win;                     // fade ends so the loop is seamless
        d[i] = (short)(lp3 * swell * win * 30000);
    }
    Wave w = {.frameCount = n, .sampleRate = rate, .sampleSize = 16, .channels = 1, .data = d};
    Sound s = LoadSoundFromWave(w);
    free(d);
    return s;
}

// Live-synthesized slide: a quiet, smooth "shhh" (wide, softened band of noise around 600-700 Hz).
// Volume stays essentially constant while you ride; the tone shifts up a touch with speed. Streamed so it never loops audibly.
#define SLIDE_BUF 1024
static AudioStream slideStream;
static bool slideOK = false;
static float slAmp = 0, slFreq = 850, slWob = 0, slAir = 0;
static float slX1, slX2, slY1, slY2;                       // biquad state
static float slB0, slA1, slA2 = 0;                         // bandpass coefficients (b1=0, b2=-b0)
static void slideCoeffs(float f, float Q) {
    float w = 2 * PI * f / 22050.0f, al = sinf(w) / (2 * Q), a0 = 1 + al;
    slB0 = al / a0; slA1 = -2 * cosf(w) / a0; slA2 = (1 - al) / a0;
}
// 'on' 0..1 = riding the snow; 'pitch' 0..1 = speed-based pitch lift
static void updateSlide(float on, float pitch) {
    if (!slideOK) return;
    for (int pass = 0; pass < 2 && IsAudioStreamProcessed(slideStream); pass++) {
        static short buf[SLIDE_BUF];
        for (int i = 0; i < SLIDE_BUF; i++) {
            if ((i & 31) == 0) {                                           // retune every 32 samples
                float target = 600.0f + 120.0f * pitch + 20.0f * slWob * 8.0f;
                slFreq += (target - slFreq) * 0.02f;
                slideCoeffs(slFreq, 2.0f);                  // low Q = broad and breathy, not a pitched whistle
            }
            slAmp += (on - slAmp) * 0.0012f;                               // ~40 ms fade in/out
            float nz = GetRandomValue(-1000, 1000) / 1000.0f;
            slWob += (nz - slWob) * 0.0006f;                               // slow wander (+-)
            float y = slB0 * (nz - slX2) - slA1 * slY1 - slA2 * slY2;      // resonant bandpass = the whistle
            slX2 = slX1; slX1 = nz; slY2 = slY1; slY1 = y;
            slAir += (y - slAir) * 0.35f;                                  // extra smoothing pole: rounds off the top end
            float s = slAir * 0.0316f * slAmp * volAmbient * (1.0f + 1.0f * slWob);
            buf[i] = (short)Clamp(s * 32767.0f, -30000, 30000);
        }
        UpdateAudioStream(slideStream, buf, SLIDE_BUF);
    }
}

// ---------------------------------------------------------------- physics
static void collidePillars(Rider *r, Vector3 old) {
    for (int i = 0; i < npil; i++) {
        Pillar *p = &pil[i];
        float dx = r->pos.x - p->x, dz = r->pos.z - p->z, rr = p->r + 0.7f;
        float odx = old.x - p->x, odz = old.z - p->z;
        // swept: if the move went past the middle of the spire in one tick, eject on the side we came from
        float d2 = dx * dx + dz * dz;
        bool crossed = odx * odx + odz * odz >= rr * rr && dx * odx + dz * odz < 0;
        if (crossed) {                                          // closest point of the move to the centre
            float mx = dx - odx, mz = dz - odz, l2 = mx * mx + mz * mz, t = l2 > 1e-6f ? -(odx * mx + odz * mz) / l2 : 0;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            float cx = odx + mx * t, cz = odz + mz * t;
            if (cx * cx + cz * cz >= rr * rr) crossed = false;  // it went around
        }
        if ((d2 < rr * rr || crossed) && r->pos.y < p->base + p->h && r->pos.y > p->base - 4) {
            float sx = crossed ? odx : dx, sz = crossed ? odz : dz, d = sqrtf(sx * sx + sz * sz);
            float nx = d > 0.001f ? sx / d : 1, nz = d > 0.001f ? sz / d : 0;
            r->pos.x = p->x + nx * rr;
            r->pos.z = p->z + nz * rr;
            float vn = r->vel.x * nx + r->vel.z * nz;
            if (vn < 0) { r->vel.x -= nx * vn * 1.4f; r->vel.z -= nz * vn * 1.4f; }
        }
    }
}

// Solid boxes (walls, posts) are resolved with a SWEPT test: the rider's movement this tick (old -> new position) is
// intersected with the box grown by the rider's radius, which tells us which FACE they came in through. They are put
// back on that face (sliding along it). Deciding by velocity or by the "shallowest axis" (what this used to do) can
// eject a rider out of the far side of a thin wall or post, and a fast rider could skip over a wall in one tick.
static const Box *dbgBox = NULL;      // test hook: print the collision maths for one box
// A rider inside a roof slab's band: if they were standing on / above it last tick (the terrain-relative roof top simply rose under them
// as they moved), put them on top of it; otherwise it is the underside and their head bumps it.
static void roofBand(Rider *r, Vector3 old, const Box *b, float lx, float yb, float yt) {
    float g0 = terrainH(old.x, old.z);
    float ox = (old.x - b->x) * b->c + (old.z - b->z) * b->s;
    float yt0 = g0 + boxTopOff(b, ox);
    if (old.y >= yt0 - 1.2f) { r->pos.y = yt; if (r->vel.y < 0) r->vel.y = 0; r->grounded = false; }
    else { r->pos.y = yb - 2.0f; if (r->vel.y > 0) r->vel.y = 0; }
    (void)lx;
}
static bool dbgAll = false;
static void collideBoxes(Rider *r, Vector3 old) {
    Vector3 dbgLast = r->pos;
    for (int i = 0; i < nbox; i++) {
        if (dbgAll && i > 0 && (r->pos.x != dbgLast.x || r->pos.z != dbgLast.z || r->pos.y != dbgLast.y)) { printf("          [collide-all] box %d moved the rider (%.3f,%.3f,%.3f) -> (%.3f,%.3f,%.3f)\n", i - 1, dbgLast.x, dbgLast.y, dbgLast.z, r->pos.x, r->pos.y, r->pos.z); dbgLast = r->pos; }
        Box *b = &boxes[i];
        float dx = r->pos.x - b->x, dz = r->pos.z - b->z;
        float odx = old.x - b->x, odz = old.z - b->z;
        float reach = b->rad + RR + 1;
        if (dx * dx + dz * dz > reach * reach && odx * odx + odz * odz > reach * reach &&
            (fabsf(dx - odx) < 30.0f && fabsf(dz - odz) < 30.0f)) {
            // far from both ends of this tick's move: only a very long move could still cross it (segment vs circle)
            float mx = dx - odx, mz = dz - odz, len2 = mx * mx + mz * mz, t = len2 > 1e-6f ? -(odx * mx + odz * mz) / len2 : 0;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            float cx = odx + mx * t, cz = odz + mz * t;
            if (cx * cx + cz * cz > reach * reach) continue;
        }
        float lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
        float ox = odx * b->c + odz * b->s, oz = odx * b->s - odz * b->c;
        float ex = b->hx + RR, ez = b->hz + RR;
        float g = terrainH(r->pos.x, r->pos.z), yb = g + b->lo, yt = g + boxTopOff(b, lx);     // (the peaked roof top, not the flat edge height)
        float feet = r->pos.y, head = feet + 2.0f;
        float feet0 = old.y - (terrainH(old.x, old.z) - g);     // where the rider was, relative to this ground
        if (b->lo > 1.5f) {                                     // roof: only the head bumps on the underside
            bool inNow = fabsf(lx) < ex && fabsf(lz) < ez, inOld = fabsf(ox) < ex && fabsf(oz) < ez;
            if (inNow || inOld) {
                // Was our head under it last tick, and is it up in (or past) the slab now? Then we hit the underside, wherever this tick's move
                // ended: a fast rise can skip the whole slab in one tick, or carry us out past its edge while we are still going up.
                float ybOld = terrainH(old.x, old.z) + b->lo;
                bool bumped = old.y + 2.0f <= ybOld + 0.02f && head > yb;
                if (bumped) { r->pos.y = yb - 2.0f; if (r->vel.y > 0) r->vel.y = 0; }
                else if (inNow && !(feet >= yt - 1.2f || head <= yb)) roofBand(r, old, b, lx, yb, yt);
                if (inNow) continue;
            }
            // not over it now: but a fast rider can still clip through the slab's SIDE (the corner of a canopy): same swept test as a wall below
        }
        bool bandNow = !(feet >= yt - 1.2f || head <= yb), bandOld = !(feet0 >= yt - 0.4f || feet0 + 2.0f <= yb);   // entering from the side: only clearly-above-it counts as above
        if (b == dbgBox) printf("          [collide] old l=(%.2f,%.2f) new l=(%.2f,%.2f) feet %.2f (old %.2f) band %.2f..%.2f bandNow %d bandOld %d\n", ox, oz, lx, lz, feet, feet0, yb, yt - 1.2f, bandNow, bandOld);
        bool bandMid = false;                                    // (a fast move over steep ground: judge the height half way too, not just at the two ends)
        {
            float mx = 0.5f * (r->pos.x + old.x), mz = 0.5f * (r->pos.z + old.z), my = 0.5f * (r->pos.y + old.y);
            float gm = terrainH(mx, mz), mdx = mx - b->x, mdz = mz - b->z, mlx = mdx * b->c + mdz * b->s;
            bandMid = !(my >= gm + boxTopOff(b, mlx) - 1.2f || my + 2.0f <= gm + b->lo);
        }
        if (!bandNow && !bandOld && !bandMid) continue;          // above it (on top) or underneath

        // slab test of the segment (ox,oz)->(lx,lz) against |x|<=ex, |z|<=ez
        float ddx = lx - ox, ddz = lz - oz;
        float tmin = -1e9f, tmax = 1e9f; int axis = -1; bool hit = true;
        float ps[2] = {ox, oz}, ds[2] = {ddx, ddz}, es[2] = {ex, ez};
        for (int k = 0; k < 2; k++) {
            if (fabsf(ds[k]) < 1e-6f) { if (fabsf(ps[k]) > es[k]) hit = false; continue; }
            float t1 = (-es[k] - ps[k]) / ds[k], t2 = (es[k] - ps[k]) / ds[k];
            if (t1 > t2) { float tt = t1; t1 = t2; t2 = tt; }
            if (t1 > tmin) { tmin = t1; axis = k; }
            if (t2 < tmax) tmax = t2;
        }
        if (!hit || tmin > tmax || tmax < 0 || tmin > 1) continue;
        bool nowInside = fabsf(lx) < ex && fabsf(lz) < ez;
        bool startedInside = fabsf(ox) < ex && fabsf(oz) < ez;
        if (b->lo > 1.5f && startedInside) continue;               // (under a canopy, or on top of it: the slab's sides are only for riders coming in from outside)      // (a sliver inside the face, left by another push: must be ejected, not waved through)
        if (!nowInside && !startedInside && !(tmin >= 0 && tmin <= 1)) continue;
        bool bandEntry = bandNow;
        if (tmin >= 0 && tmin <= 1) {                            // the height that matters is the height where we hit the face
            float ex_ = old.x + (r->pos.x - old.x) * tmin, ez_ = old.z + (r->pos.z - old.z) * tmin, ey_ = old.y + (r->pos.y - old.y) * tmin;
            float gE = terrainH(ex_, ez_), elx = (ex_ - b->x) * b->c + (ez_ - b->z) * b->s;
            bandEntry = !(ey_ >= gE + boxTopOff(b, elx) - 1.2f || ey_ + 2.0f <= gE + b->lo);
        }
        if (!bandNow && !bandEntry && !nowInside && !startedInside) continue;
        Vector3 nrm;                                             // direction (world) pointing OUT of the face we use
        float sgn, coord;
        if (tmin >= 0 && axis >= 0) {
            // came in from outside: put the rider back on the face it crossed
            sgn = ps[axis] > 0 ? 1.0f : -1.0f;
        } else {
            // already inside at the start of the move (spawned in it, pushed in by something else): nearest face by position
            // (use where the rider WAS: using where they are now can eject them out of the far side)
            bool oldInside = fabsf(ox) < ex && fabsf(oz) < ez;
            float rx = oldInside ? ox : lx, rz = oldInside ? oz : lz;
            axis = (ex - fabsf(rx) < ez - fabsf(rz)) ? 0 : 1;
            sgn = (axis == 0 ? rx : rz) >= 0 ? 1.0f : -1.0f;
        }
        coord = (axis == 0 ? ex : ez) + 0.002f;
        if (!nowInside && startedInside && tmin < 0 && sgn * (axis == 0 ? lx : lz) >= coord) continue;   // started in the sliver but is leaving the way they were facing out of: let them go
        if (axis == 0) { lx = sgn * coord; nrm = V3(b->c * sgn, 0, b->s * sgn); }
        else { lz = sgn * coord; nrm = V3(b->s * sgn, 0, -b->c * sgn); }
        r->pos.x = b->x + lx * b->c + lz * b->s;
        r->pos.z = b->z + lx * b->s - lz * b->c;
        float vn = dot(r->vel, nrm);
        if (vn < 0) r->vel = sub(r->vel, mul(nrm, vn * 1.3f));
    }
    // Last word on ceilings. A push out of a post or wall above can slide us onto ground of a different height, which moves the
    // underside of a roof we were already checked against: so check the roofs again with where we ended up.
    for (int i = 0; i < nbox; i++) {
        Box *b = &boxes[i];
        if (b->lo <= 1.5f) continue;
        float dx = r->pos.x - b->x, dz = r->pos.z - b->z;
        if (dx * dx + dz * dz > (b->rad + RR + 1) * (b->rad + RR + 1)) continue;
        float lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
        if (fabsf(lx) >= b->hx + RR || fabsf(lz) >= b->hz + RR) continue;
        float g = terrainH(r->pos.x, r->pos.z), yb = g + b->lo, yt = g + boxTopOff(b, lx), feet = r->pos.y;
        float ybOld = terrainH(old.x, old.z) + b->lo;
        if (old.y + 2.0f <= ybOld + 0.02f && feet >= yt - 1.2f) { r->pos.y = yb - 2.0f; if (r->vel.y > 0) r->vel.y = 0; }
        else if (!(feet >= yt - 1.2f || feet + 2.0f <= yb)) roofBand(r, old, b, lx, yb, yt);
    }
}

// Never end a tick inside the terrain: lift onto the surface and keep the speed along it (a jump into rising snow while landing is locked
// out, or a push that slid us onto higher ground).
static void liftOutOfTerrain(Rider *r) {
    float g = terrainH(r->pos.x, r->pos.z);
    if (r->pos.y >= g) return;
    r->pos.y = g;
    Vector3 n = groundN(r->pos.x, r->pos.z, g + 1.0f);
    float vn = dot(r->vel, n);
    if (vn < 0) r->vel = sub(r->vel, mul(n, vn));
}

static void alonePushVel(Rider *r, Vector3 downhill, float dt) {   // the catch-up push: always DOWN the slope (a push along the velocity ran you up the hill after a bounce off a wall)
    if (alonePush <= 0 || r->alone <= 0) return;
    float sd = dot(r->vel, downhill);                                   // speed down the slope (negative: going back up)
    r->vel = add(r->vel, mul(downhill, alonePush * r->alone * smooth01((aloneCap - sd) / 20.0f) * dt));
}
static void stepRider(Rider *r, int idx, Input in, float dt) {
    if (wOff) in.fwd = 0;
    float ys = sinf(r->yaw), yc = cosf(r->yaw);
    Vector3 f2 = V3(ys, 0, -yc), r2 = V3(yc, 0, ys);
    Vector3 p0 = r->pos;                       // where this tick's move starts (for swept collision)
    r->jumpLock -= dt;

    if (r->grounded) {
        Vector3 n = groundN(r->pos.x, r->pos.z, r->pos.y);
        Vector3 f = Vector3Normalize(sub(f2, mul(n, dot(f2, n))));
        Vector3 rt = Vector3Normalize(Vector3CrossProduct(f, n));
        Vector3 g = V3(0, -GRAV * (in.crouch ? 1.2f : (in.fwd > 0 ? 1.1f : 1.0f)), 0);
        Vector3 gt = sub(g, mul(n, dot(g, n)));
        r->vel = add(r->vel, mul(gt, dt));

        float vf = dot(r->vel, f), vl = dot(r->vel, rt);
        float grip = 3.2f;
        if (in.strafe != 0) grip = 0.9f;
        if (in.brake) grip = 7.0f;
        float vl2 = vl * expf(-grip * dt);
        float lost = fabsf(vl) - fabsf(vl2);
        vf += (vf >= 0 ? 1.0f : -1.0f) * lost * 0.75f;          // carving converts sideslip into drive
        vl = vl2 + in.strafe * 20.0f * dt;
        r->vel = add(mul(f, vf), mul(rt, vl));

        float sp = Vector3Length(r->vel);
        float drag = (0.05f + 0.0035f * sp) * (1 - aloneBoost * r->alone) + (in.brake ? 1.3f : 0.0f);
        if (in.fwd > 0) drag *= 0.8f;
        if (in.crouch) drag *= 0.65f;   // crouch tuck: less drag, more pull
        r->vel = mul(r->vel, fmaxf(0, 1 - drag * dt));
        { float gl = Vector3Length(gt); if (gl > 1e-3f) alonePushVel(r, mul(gt, 1.0f / gl), dt); }      // (pushes DOWNHILL, whichever way you are moving)

        if (in.jump && r->jumpLock <= 0) {
            r->vel = add(r->vel, mul(n, 11.0f));
            r->grounded = false;
            r->jumpLock = 0.25f;
            if (idx == 0 && !replaying) { if (audioOK) { SetSoundVolume(sJump, 0.25f * volPlayer); PlaySound(sJump); } }
        }
        r->pos = add(r->pos, mul(r->vel, dt));

        if (r->grounded) {
            float fy = fmaxf(r->pos.y, p0.y - terrainH(p0.x, p0.z) + terrainH(r->pos.x, r->pos.z));   // (a roof top rises with the hill under it: judge where our feet were in the new ground's frame too)
            float nh = groundH(r->pos.x, r->pos.z, fy);
            float gap = r->pos.y - nh;
            // Decide between hugging the slope and flying off it. Projecting velocity onto the new
            // surface every frame throws away upward ramp speed, so slow or angled riders used to
            // slide down the far side of a kicker instead of launching. Detect the lip/crest instead.
            Vector3 n2 = groundN(r->pos.x, r->pos.z, r->pos.y);
            float vn = dot(r->vel, n2);                              // >0: surface is falling away from us
            Vector3 proj = sub(r->vel, mul(n2, vn));
            bool justJumped = r->jumpLock > 0.2f;                  // a jump this very frame: don't touch it
            float vyPrev = r->vel.y;                                 // climbing speed coming off the ramp
            bool lip = vn > 2.5f;                                    // surface drops away faster than we do
            bool crest = vyPrev > 2.0f && proj.y < vyPrev - 2.0f;    // rising, and the surface just flattened/dropped
            if (gap > 0.4f || (!oldLaunch && (lip || crest))) {
                r->grounded = false;                                 // ballistic: keep full velocity
                if (!oldLaunch && vyPrev > 1.0f) {
                    if (!justJumped) r->vel.y *= launchKeep; // guaranteed minimum pop off any ramp
                    float pop = launchPop;
                    if (r->vel.y < pop) r->vel.y = pop;
                }
            } else {                                                 // hug the slope
                float s0 = Vector3Length(r->vel);
                r->pos.y = nh;
                r->vel = proj;
                float l = Vector3Length(r->vel);
                if (l > 0.01f) r->vel = mul(r->vel, s0 / l);
            }
        }
    } else {
        r->vel.y -= GRAV * dt;
        // Source-engine style air acceleration: the speed gain is capped by the velocity
        // component ALONG the wish direction, not by total speed. Hold A/D and sweep the
        // mouse the same way to keep adding speed while airborne.
        Vector3 wish = add(mul(f2, in.fwd), mul(r2, in.strafe));
        if (Vector3Length(wish) > 0.01f) {
            wish = Vector3Normalize(wish);
            const float wishSpeed = 15.0f, airCap = 3.0f, airAccel = 12.0f;
            int n = (int)fmaxf(1, roundf(dt * 120.0f));      // ~120 Hz so gains are framerate independent
            float sdt = dt / n;
            for (int k = 0; k < n; k++) {
                float add_ = airCap - dot(r->vel, wish);
                if (add_ <= 0) break;
                float acc = fminf(airAccel * wishSpeed * sdt, add_);
                r->vel = add(r->vel, mul(wish, acc));
            }
        }
        r->vel = mul(r->vel, fmaxf(0.0f, 1 - (0.02f + airK * Vector3Length(r->vel)) * (1 - aloneBoost * r->alone) * dt));
        alonePushVel(r, Vector3Normalize(V3(0, -SLOPE, -1)), dt);
        float y0 = r->pos.y;                                  // feet height before the move
        r->pos = add(r->pos, mul(r->vel, dt));
        // a fast faller can travel further than the "on top of it" tolerance in one tick, so judge by whichever of the
        // old and new feet height is higher: if you were above the surface when the tick began, you land on it
        float y0rel = y0 - terrainH(p0.x, p0.z) + terrainH(r->pos.x, r->pos.z);   // (roofs and walls follow the terrain: compare in the new ground's frame)
        float nh = groundH(r->pos.x, r->pos.z, fmaxf(r->pos.y, y0rel));
        if (r->pos.y <= nh && r->jumpLock <= 0.12f) {   // touchdown
            r->pos.y = nh;
            Vector3 n = groundN(r->pos.x, r->pos.z, r->pos.y);
            float vn = dot(r->vel, n);
            if (vn < 0) {
                if (idx == 0 && !replaying) landImpact = -vn;
                r->vel = sub(r->vel, mul(n, vn));
                for (int k = 0; k < 8; k++)
                    emit(r->pos, V3(frand(-4, 4), frand(2, 6), frand(-4, 4)), 0.6f, 0.2f, WHITE, true);
            }
            r->grounded = true;
        }
    }
    // The banks: slide up them as much as you like, but not for ever. Time spent on them builds up (and drains slowly when you
    // are off); the longer it is, the harder gravity drags you back towards the middle. Barely noticeable at first.
    if (r->grounded && fabsf(r->pos.x) > BANK_X) { r->bankT = fminf(BANK_CAP, r->bankT + dt); r->bankOff = 0; }
    else {
        r->bankOff = fminf(BANK_RESET, r->bankOff + dt);
        r->bankT = r->bankOff >= BANK_RESET ? 0.0f : fmaxf(0.0f, r->bankT - (r->grounded ? 0.4f : 0.2f) * dt);    // (a quick return keeps most of it)
    }
    if (r->bankT > 0 && fabsf(r->pos.x) > BANK_X - 2.0f)
        r->vel.x -= (r->pos.x > 0 ? 1.0f : -1.0f) * fminf(BANK_PULL, BANK_RATE * r->bankT * r->bankT) * dt;
    if (fabsf(r->pos.x) > CLAMP_X) {
        float s = r->pos.x > 0 ? 1.0f : -1.0f;
        r->pos.x = s * CLAMP_X;
        if (r->vel.x * s > 0) r->vel.x = 0;
    }
    liftOutOfTerrain(r);                                // (first, so every collision below sees the height we will really end at)
    collidePillars(r, p0);
    collideBoxes(r, p0);
    // last word on the ground: a push out of a wall or spire can slide us onto steeper ground. Lift, then look at the spires once more
    // in case the lift carried us into one's height band.
    { float y = r->pos.y; liftOutOfTerrain(r); if (r->pos.y != y) collidePillars(r, p0); }

    // snow spray
    float sp = Vector3Length(r->vel);
    if (in.crouch && r->grounded && sp > 5 && r->alive) {
        // crouching plows through the snow: heavy spray thrown out to both sides and hanging around the board
        Vector3 fw = Vector3Length(r->vel) > 0.1f ? Vector3Normalize(r->vel) : f2;
        for (int k = 0; k < 4; k++) {
            float side = (k & 1) ? 1.0f : -1.0f;
            Vector3 o = add(r->pos, add(mul(fw, frand(2.5f, 6.0f)),
                            add(mul(r2, side * frand(1.4f, 3.2f)), V3(0, frand(0.0f, 0.2f), 0))));
            Vector3 v = add(mul(r->vel, frand(0.3f, 0.7f)),
                            add(mul(r2, side * frand(2.0f, 5.0f)), V3(frand(-1, 1), frand(0.4f, 1.8f), frand(-1, 1))));
            emit(o, v, frand(0.5f, 0.9f), frand(0.1f, 0.25f), (Color){255, 255, 255, 105}, true);
        }
    }
    if (r->grounded && sp > 8 && r->alive) {
        for (int k = 0; k < 2; k++)
            emit(add(r->pos, V3(0, 0.1f, 0)),
                 add(mul(r->vel, -0.12f), V3(frand(-1.5f, 1.5f), frand(1.5f, 4), frand(-1.5f, 1.5f))),
                 0.5f, frand(0.1f, 0.2f), WHITE, true);
    }
}

// ---------------------------------------------------------------- combat
static float rayRider(Vector3 o, Vector3 d, const Rider *r) {
    static const float hy[2] = {0.9f, 1.65f}, hr[2] = {0.85f, 0.6f};
    float best = -1;
    for (int k = 0; k < 2; k++) {
        Vector3 c = add(r->pos, V3(0, hy[k], 0));
        Vector3 oc = sub(c, o);
        float t = dot(oc, d);
        if (t < 0) continue;
        float d2 = dot(oc, oc) - t * t;
        if (d2 > hr[k] * hr[k]) continue;
        float th = t - sqrtf(hr[k] * hr[k] - d2);
        if (th < 0) th = 0;
        if (best < 0 || th < best) best = th;
    }
    return best;
}

static void burst(Vector3 p, Color c) {
    for (int i = 0; i < 46; i++) {
        Vector3 v = V3(frand(-1, 1), frand(-0.2f, 1), frand(-1, 1));
        v = mul(Vector3Normalize(v), frand(4, 16));
        emit(add(p, V3(0, 1.1f, 0)), v, frand(0.5f, 1.1f), frand(0.15f, 0.35f), (i & 1) ? c : WHITE, true);
    }
}

static char banner[80];                  // the big streak announcement in the middle of the screen (not the kill feed)
static float bannerT = 0;                // seconds left
#define BANNER_T 3.0f
static void streakMsg(int k) {
    if (k == 0) snprintf(banner, sizeof banner, "YOU ARE ON A %d KILL STREAK", R[k].streak);
    else snprintf(banner, sizeof banner, "%s IS ON A %d KILL STREAK", R[k].name, R[k].streak);
    bannerT = BANNER_T;
}
static void killRider(int v, int k) {
    if (!R[v].alive) return;
    Rider *V = &R[v];
    evKill(k, v);
    V->alive = false;
    V->respawn = 2.6f;
    V->deaths++;
    V->target = k;   // reused as "who killed me" while dead
    if (k != v) R[k].kills++; else R[v].kills--;
    V->streak = 0;
    if (k != v && ++R[k].streak % STREAK_STEP == 0) streakMsg(k);
    char msg[80];
    snprintf(msg, 80, "%s  >>  %s", R[k].name, V->name);
    pushFeed(msg);
    burst(nearImg(V->pos, R[0].pos), V->col);
    if (v == 0) { if (audioOK) { SetSoundVolume(sDie, 0.45f * volPlayer); PlaySound(sDie); } }
    if (k == 0 && v != 0) { if (audioOK) { SetSoundVolume(sKill, 0.35f * volPlayer); PlaySound(sKill); } }
    if (R[k].kills >= KILL_LIMIT && !over) { over = true; winner = k; }
}

#define SPLASH_R 3.0f   // blast radius (m) around where a shot lands in the ground or an obstacle
static float hitMarker = 0;
static void fireShot(int shooter, Vector3 o, Vector3 d, Vector3 muzzle) {
    float wall = rayWorld(o, d, 500);
    int hit = -1;
    float ht = wall;
    for (int i = 0; i < NR; i++) {
        if (i == shooter || !R[i].alive) continue;
        Rider ti = R[i]; ti.pos = nearImg(R[i].pos, o);        // (it may be on another lap)
        float t = rayRider(o, d, &ti);
        if (t >= 0 && t < ht) { ht = t; hit = i; }
    }
    Vector3 end = add(o, mul(d, ht));
    Vector3 lapOff = sub(nearImg(muzzle, R[0].pos), muzzle);               // (a shooter on another lap: draw where the camera can see it)
    addBeam(add(muzzle, lapOff), add(end, lapOff), R[shooter].col);
    evShot(shooter, muzzle, end);
    for (int i = 0; i < 6; i++)
        emit(add(end, lapOff), V3(frand(-5, 5), frand(0, 6), frand(-5, 5)), 0.4f, 0.15f, R[shooter].col, true);
    playAt(sShot, muzzle, shooter == 0 ? 0.5f : 0.3f);
    if (hit >= 0) {
        if (shooter == 0) hitMarker = 0.3f;
        killRider(hit, shooter);
    } else if (wall < 499.0f) {
        // Splash, like a soldier's rocket: a shot that lands in the ground/an obstacle also gets anyone standing
        // next to the impact. Only riders on the ground count (a rider in the air is only hit by a direct shot),
        // and the blast needs a clear line from the impact point (no hitting through walls). No self-damage.
        Vector3 at = sub(end, mul(d, 0.3f));
        for (int i = 0; i < NR; i++) {
            if (i == shooter || !R[i].alive || !R[i].grounded) continue;
            Vector3 rp = nearImg(R[i].pos, at);
            Vector3 lo = add(rp, V3(0, 0.2f, 0)), hi = add(rp, V3(0, 1.6f, 0));
            Vector3 q = V3(lo.x, Clamp(at.y, lo.y, hi.y), lo.z);       // nearest point on the rider's body
            Vector3 to = sub(q, at);
            float dist = Vector3Length(to);
            if (dist > SPLASH_R) continue;
            if (dist > 0.05f && rayWorld(at, mul(to, 1 / dist), dist) < dist - 0.05f) continue;
            if (shooter == 0) hitMarker = 0.3f;
            killRider(i, shooter);
        }
        for (int i = 0; i < 14; i++) {                                  // a quick ring of snow so the blast reads
            float a = i * (6.2832f / 14);
            emit(end, V3(cosf(a) * 9, frand(1, 4), sinf(a) * 9), 0.35f, 0.3f, (Color){235, 242, 250, 255}, false);
        }
    }
}

// ---------------------------------------------------------------- spawning
static Vector3 prevPos[MAXR];
static void spawnRider(int i, float refZ) {
    Vector3 best = V3(0, 0, refZ);
    float bestScore = -1;
    for (int c = 0; c < 12; c++) {
        float x = frand(-32, 32), z = refZ + frand(-70, 50);
        bool bad = flatW(x, z) > 0.01f;                       // not on an obstacle pad
        for (int p = 0; p < npil; p++)
            if (fabsf(pil[p].x - x) < 6 && fabsf(pil[p].z - z) < 6) bad = true;
        if (bad) continue;
        float md = 1e9f;
        for (int j = 0; j < NR; j++)
            if (j != i && R[j].alive) { Vector3 rj = nearImg(R[j].pos, V3(x, 0, z)); md = fminf(md, Vector3Distance(V3(x, 0, z), V3(rj.x, 0, rj.z))); }
        if (md > bestScore) { bestScore = md; best = V3(x, 0, z); }
    }
    Rider *r = &R[i];
    r->pos = V3(best.x, terrainH(best.x, best.z) + 0.02f, best.z);
    r->vel = V3(0, 0, -14);
    r->yaw = i == 0 ? 0 : frand(-0.4f, 0.4f);
    r->pitch = 0;
    r->grounded = true;
    r->alive = true;
    r->cd = 0.6f;
    r->jumpLock = 0.3f;
    r->target = -1;
    r->aimT = 0;
    r->react = frand(1.2f, 2.0f);
    r->stuckT = 0; r->bankT = 0; r->bankOff = 0;
    r->phase = frand(0, 6.28f);
    prevPos[i] = r->pos;                  // no interpolation sweep across a teleport
}

#define NAME_MAX 12
static void cleanName(char *dst, const char *src, int n) {      // printable ASCII without spaces, at most NAME_MAX characters
    int k = 0;
    for (int i = 0; i < n && src[i] && k < NAME_MAX; i++) if ((unsigned char)src[i] >= 33 && (unsigned char)src[i] < 127) dst[k++] = src[i];
    dst[k] = 0;
}
static bool netMode;                                    // playing on a server (set further down)
static const char *const DEF_NAMES[MAXR] = {"YOU", "BLITZ", "FROST", "VOLT", "NOVA", "RAZOR", "ECHO", "HAZE",
                                            "VIPER", "ONYX", "JOLT", "CINDER", "DRIFT", "PIXEL", "RIFT", "SABLE"};
static char nameTab[MAXR][NAME_MAX + 1];      // names players chose, by SERVER slot ("" = the default name). Server: from MSG_NAME. Client: from MSG_NAMES.
static const char *defName(int slot) { return slot == 0 && (serverMode || netMode) ? "ACE" : DEF_NAMES[slot]; }   // slot 0 is "YOU" only in singleplayer: online it is just another seat
static void applyNames(void);
static void newMatch(void) {
    const char *const *names = DEF_NAMES;
    static const Color cols[MAXR] = {{70, 220, 255, 255}, {255, 90, 40, 255}, {255, 60, 190, 255},
                                   {255, 220, 40, 255}, {120, 255, 90, 255}, {170, 100, 255, 255},
                                   {255, 150, 30, 255}, {40, 255, 200, 255},
                                   {160, 200, 60, 255}, {200, 200, 210, 255}, {255, 120, 120, 255}, {120, 160, 255, 255},
                                   {230, 170, 255, 255}, {255, 190, 110, 255}, {90, 200, 160, 255}, {190, 130, 90, 255}};
    over = false; winner = -1; gameTime = 0;
    memset(parts, 0, sizeof parts); memset(beams, 0, sizeof beams);
    memset(feedLife, 0, sizeof feedLife);
    for (int i = 0; i < NR; i++) {
        memset(&R[i], 0, sizeof(Rider));
        R[i].name = names[i];
        R[i].col = cols[i];
        R[i].alive = false;
        R[i].aimAt = -1;
    }
    applyNames();
    ensureObstacles(0);
    buildPillars(0);
    R[0].pos = V3(0, terrainH(0, 0), 0);
    spawnRider(0, 0);
    for (int i = 1; i < NR; i++) spawnRider(i, 0);
}

// ---------------------------------------------------------------- bot AI
static Vector3 eyeOf(const Rider *r) { return add(r->pos, V3(0, 1.5f, 0)); }

static bool simNoFire = false;            // --test-gap: the simulated players do not shoot
static float simFireMul = 1.0f;           // --test-gap: scales how rarely they do
static Input thinkBot(int i, float dt) {
    Rider *b = &R[i];
    Input in = {1, 0, false, false, false};
    float t = gameTime;

    // target selection (every ~0.25s)
    b->thinkT -= dt;
    if (b->thinkT <= 0) {
        b->thinkT = 0.25f + frand(0, 0.1f);
        int best = -1;
        float bd = 150;
        for (int j = 0; j < NR; j++) {
            if (j == i || !R[j].alive) continue;
            Vector3 to = sub(add(nearImg(R[j].pos, eyeOf(b)), V3(0, 1.2f, 0)), eyeOf(b));
            float d = Vector3Length(to);
            if (d >= bd) continue;
            if (rayWorld(eyeOf(b), mul(to, 1 / d), d) >= d - 0.001f) { bd = d; best = j; }
        }
        if (best != b->target) b->aimT = 0;
        b->target = best;
    }
    if (b->target >= 0 && R[b->target].alive) b->aimT += dt; else { b->aimT = 0; b->target = -1; }

    // steering: weave downhill, avoid walls and spires
    float want = sinf(t * 0.7f + b->phase) * 0.8f;
    if (b->pos.x > 28) want -= (b->pos.x - 28) * 0.07f;
    if (b->pos.x < -28) want += (-28 - b->pos.x) * 0.07f;
    float ys = sinf(b->yaw), yc = cosf(b->yaw);
    for (int p = 0; p < npil; p++) {
        float rx = pil[p].x - b->pos.x, rz = pil[p].z - b->pos.z;
        float ahead = rx * ys - rz * yc, lat = rx * yc + rz * ys;
        if (ahead > 0 && ahead < 40 && fabsf(lat) < 5)
            want += (lat > 0 ? -1.0f : 1.0f) * (1 - ahead / 40) * 1.6f;
    }
    {   // feeler rays: steer around walls, roofs' pillars, bunkers; follow the bend of a curved tunnel
        Vector3 o = add(b->pos, V3(0, 1.0f, 0));
        float pd[3];
        const float off[3] = {-0.6f, 0.0f, 0.6f};
        for (int k = 0; k < 3; k++) {
            float a = b->yaw + off[k];
            pd[k] = rayObstacles(o, Vector3Normalize(V3(sinf(a), -SLOPE * cosf(a), -cosf(a))), 24.0f);   // parallel to the slope
        }
        if (pd[1] < 24.0f) want = b->yaw + (pd[0] > pd[2] ? -1.0f : 1.0f) * (0.35f + 0.9f * (1 - pd[1] / 24.0f));
        if (pd[0] < 8.0f) want += 0.8f * (1 - pd[0] / 8.0f);
        if (pd[2] < 8.0f) want -= 0.8f * (1 - pd[2] / 8.0f);
    }
    float dy = wrapPi(want - b->yaw);
    b->yaw += Clamp(dy, -3.0f * dt, 3.0f * dt);

    // dodge-strafe + hops
    b->strafeT -= dt;
    if (b->strafeT <= 0) {
        b->strafeT = frand(0.4f, 1.1f);
        b->strafe = (float)GetRandomValue(-1, 1);
    }
    in.strafe = b->target >= 0 ? b->strafe : 0;
    if (frand(0, 1) < (b->target >= 0 ? 0.6f : 0.15f) * dt) in.jump = true;

    // shoot
    if (!simNoFire && b->target >= 0 && !over && b->aimT > b->react && b->cd <= 0) {
        Rider *T = &R[b->target];
        Vector3 e = eyeOf(b);
        Vector3 tp = add(nearImg(T->pos, e), V3(0, 1.1f, 0));
        float dist = Vector3Distance(e, tp);
        float err = 1.0f + dist * 0.03f + Vector3Length(T->vel) * 0.05f;
        Vector3 off = V3(frand(-1, 1), frand(-1, 1), frand(-1, 1));
        tp = add(tp, mul(off, err));
        Vector3 d = Vector3Normalize(sub(tp, e));
        fireShot(i, e, d, add(e, mul(d, 1.0f)));
        b->cd = frand(2.5f, 4.0f) * simFireMul;
        b->aimT = 0;
    }
    return in;
}

// ---------------------------------------------------------------- rendering
static void drawTerrain(Vector3 cam) {
    enum { NX = 60, NZ = 110 };
    static float gh[NZ + 1][NX + 1], gf[NZ + 1][NX + 1];
    const float CS = 2.5f;
    int gk = (int)floorf((cam.z + 30.0f) / CS);              // the mesh reaches further uphill (behind you) than downhill, to match the longer view that way
    for (int j = 0; j <= NZ; j++) {
        float z = (gk - NZ / 2 + j) * CS;
        for (int i = 0; i <= NX; i++) {
            float x = (i - NX / 2) * CS;
            gh[j][i] = terrainH(x, z);
            float dx = x - cam.x, dz = z - cam.z;
            float dd = sqrtf(dx * dx + dz * dz);
            gf[j][i] = smooth01((dd / backK(dz, dd) - 55.0f) / 55.0f);
        }
    }
    const Vector3 L = {0.37f, 0.74f, -0.28f};
    rlDrawRenderBatchActive();            // flush what was queued so far with the old culling state
    rlDisableBackfaceCulling();
    rlBegin(RL_TRIANGLES);
    int vcount = 0;
    for (int j = 0; j < NZ; j++) {
        if (vcount > 20000) { rlEnd(); rlDrawRenderBatchActive(); rlBegin(RL_TRIANGLES); vcount = 0; }
        vcount += NX * 6;
        int row = gk - NZ / 2 + j;
        float z0 = row * CS, z1 = z0 + CS;
        float stripe = ((row >> 2) & 1) ? 0.965f : 1.0f;
        for (int i = 0; i < NX; i++) {
            float x0 = (i - NX / 2) * CS, x1 = x0 + CS;
            Vector3 A = V3(x0, gh[j][i], z0), B = V3(x0, gh[j + 1][i], z1);
            Vector3 C = V3(x1, gh[j][i + 1], z0), D = V3(x1, gh[j + 1][i + 1], z1);
            float fA = gf[j][i], fB = gf[j + 1][i], fC = gf[j][i + 1], fD = gf[j + 1][i + 1];
            if (fA >= 1 && fB >= 1 && fC >= 1 && fD >= 1) continue;
            for (int tri = 0; tri < 2; tri++) {
                Vector3 p0 = tri ? C : A, p1 = B, p2 = tri ? D : C;
                float f0 = tri ? fC : fA, f1 = fB, f2 = tri ? fD : fC;
                Vector3 n = Vector3Normalize(Vector3CrossProduct(sub(p1, p0), sub(p2, p0)));
                if (n.y < 0) n = mul(n, -1);
                float lam = fmaxf(0, dot(n, L));
                float b = (0.55f + 0.45f * lam) * stripe;
                float rock = smooth01((0.80f - n.y) / 0.25f);
                Color base = {(unsigned char)(244 * b * (0.9f + 0.1f * b)), (unsigned char)(248 * b),
                              (unsigned char)(255 * (0.78f + 0.22f * b) * stripe), 255};
                Color rk = {(unsigned char)(92 * (0.5f + lam)), (unsigned char)(104 * (0.5f + lam)),
                            (unsigned char)(128 * (0.5f + lam)), 255};
                Color c = lerpCol(base, rk, rock);
                Color c0 = lerpCol(c, FOG, f0), c1 = lerpCol(c, FOG, f1), c2 = lerpCol(c, FOG, f2);
                rlColor4ub(c0.r, c0.g, c0.b, 255); rlVertex3f(p0.x, p0.y, p0.z);
                rlColor4ub(c1.r, c1.g, c1.b, 255); rlVertex3f(p1.x, p1.y, p1.z);
                rlColor4ub(c2.r, c2.g, c2.b, 255); rlVertex3f(p2.x, p2.y, p2.z);
            }
        }
    }
    rlEnd();
    rlDrawRenderBatchActive();            // raylib batches: draw NOW, while culling is still off
    rlEnableBackfaceCulling();
}

static bool xmasTree(const Pillar *p, float f);                  // XMAS (christmas.h)
static void drawPillars(Vector3 cam) {
    for (int i = 0; i < npil; i++) {
        Pillar *p = &pil[i];
        float dx = p->x - cam.x, dz = p->z - cam.z;
        if (dx * dx + dz * dz > 170 * 170) continue;
        float f = smooth01((sqrtf(dx * dx + dz * dz) - 55.0f) / 55.0f);
        Color lo = lerpCol((Color){95, 150, 215, 255}, FOG, f), hi = lerpCol((Color){190, 232, 255, 255}, FOG, f);
        Color ed = lerpCol((Color){60, 100, 170, 255}, FOG, f);
        if (xmasTree(p, f)) continue;                                // XMAS: most spires are Christmas trees (only when the decorations are on)
        Vector3 b0 = V3(p->x, p->base - 4, p->z), b1 = V3(p->x, p->base + p->h * 0.7f, p->z),
                b2 = V3(p->x, p->base + p->h, p->z);
        DrawCylinderEx(b0, b1, p->r + 0.5f, 0.95f, 7, lo);
        DrawCylinderEx(b1, b2, 0.95f, 0.0f, 7, hi);
        DrawCylinderWiresEx(b0, b1, p->r + 0.5f, 0.95f, 7, ed);
    }
}

// World point on a box at local (lx, lz) with a vertical offset above the terrain at that spot.
static Vector3 boxPtTop(const Box *b, float lx, float lz);
static Vector3 boxPt(const Box *b, float lx, float lz, float off) {
    float wx = b->x + lx * b->c + lz * b->s, wz = b->z + lx * b->s - lz * b->c;
    return V3(wx, terrainH(wx, wz) + off, wz);
}

static Vector3 boxPtTop(const Box *b, float lx, float lz) { return boxPt(b, lx, lz, boxTopOff(b, lx)); }

static void emitQuad(Vector3 a, Vector3 b, Vector3 c, Vector3 d, Color base, Vector3 cam, float fog) {
    static const Vector3 L = {0.37f, 0.74f, -0.28f};
    Vector3 n = Vector3Normalize(Vector3CrossProduct(sub(b, a), sub(c, a)));
    Vector3 ctr = mul(add(add(a, b), add(c, d)), 0.25f);
    if (dot(n, sub(cam, ctr)) < 0) n = mul(n, -1);               // light the side the camera sees
    float lam = fmaxf(0, dot(n, L));
    float sh = 0.5f + 0.5f * lam;
    if (n.y < -0.5f) sh *= 0.6f;                                 // roof undersides are dark
    sh = 0.35f + 0.65f * sh;                                     // keep shadows readable, not black
    Color col = {(unsigned char)(base.r * sh), (unsigned char)(base.g * sh), (unsigned char)(base.b * (0.92f + 0.08f * sh)), 255};
    col = lerpCol(col, FOG, fog);
    rlColor4ub(col.r, col.g, col.b, 255);
    rlVertex3f(a.x, a.y, a.z); rlVertex3f(b.x, b.y, b.z); rlVertex3f(c.x, c.y, c.z);
    rlVertex3f(a.x, a.y, a.z); rlVertex3f(c.x, c.y, c.z); rlVertex3f(d.x, d.y, d.z);
}

static void drawObstacles(Vector3 cam) {
    static const Color baseC[3] = {{168, 204, 232, 255}, {222, 238, 250, 255}, {146, 176, 208, 255}};
    rlDrawRenderBatchActive();            // flush what was queued so far with the old culling state
    rlDisableBackfaceCulling();
    rlBegin(RL_TRIANGLES);
    int vcount = 0;                      // raylib's immediate-mode buffer holds ~32k vertices; flush ourselves before it fills
    for (int i = 0; i < nbox; i++) {
        Box *b = &boxes[i];
        if (b->nodraw) continue;                                 // tunnels are drawn as one mesh (drawTunnels)
        if (vcount > 20000) { rlEnd(); rlDrawRenderBatchActive(); rlBegin(RL_TRIANGLES); vcount = 0; }
        float dx = b->x - cam.x, dz = b->z - cam.z, dist = sqrtf(dx * dx + dz * dz), bk = backK(dz, dist);
        if (dist - b->rad >= 170 * bk) continue;
        float fog = smooth01(((dist - b->rad) / bk - 55.0f) / 110.0f);
        Color base = baseC[b->kind];
        // Faces are cut into short pieces (<= ~5 m): very long thin triangles that pass behind the camera
        // (you're inside the tunnel!) were being dropped, which made the ceiling vanish.
        int nx = (int)ceilf(2 * b->hx / 5.0f), nz = (int)ceilf(2 * b->hz / 5.0f);
        if (nx < 1) nx = 1;
        if (nz < 1) nz = 1;
        if (b->crown > 0 && (nx & 1)) nx++;                  // keep a piece boundary on the ridge line
        #define PTT(fx, fz) boxPtTop(b, -b->hx + 2 * b->hx * (fx), -b->hz + 2 * b->hz * (fz))
        #define PT(fx, fz, off) boxPt(b, -b->hx + 2 * b->hx * (fx), -b->hz + 2 * b->hz * (fz), off)
        for (int jx = 0; jx < nx; jx++) for (int jz = 0; jz < nz; jz++) {
            float x0 = (float)jx / nx, x1 = (float)(jx + 1) / nx, z0 = (float)jz / nz, z1 = (float)(jz + 1) / nz;
            emitQuad(PTT(x0, z0), PTT(x1, z0), PTT(x1, z1), PTT(x0, z1), base, cam, fog);   // top (peaked on tunnel roofs)
            Color band = (jz & 1) ? (Color){(unsigned char)(base.r * 0.9f), (unsigned char)(base.g * 0.9f), (unsigned char)(base.b * 0.93f), 255} : base;
            emitQuad(PT(x0, z0, b->lo), PT(x1, z0, b->lo), PT(x1, z1, b->lo), PT(x0, z1, b->lo), band, cam, fog);   // underside (banded: speed cue)
        }
        for (int jz = 0; jz < nz; jz++) {                                // the two long sides
            float z0 = (float)jz / nz, z1 = (float)(jz + 1) / nz;
            Color band = (jz & 1) ? (Color){(unsigned char)(base.r * 0.9f), (unsigned char)(base.g * 0.9f), (unsigned char)(base.b * 0.93f), 255} : base;
            for (int sx = 0; sx < 2; sx++)
                emitQuad(PTT(sx, z0), PTT(sx, z1), PT(sx, z1, b->lo), PT(sx, z0, b->lo), band, cam, fog);
        }
        for (int jx = 0; jx < nx; jx++) {                                // the two ends
            float x0 = (float)jx / nx, x1 = (float)(jx + 1) / nx;
            for (int sz = 0; sz < 2; sz++)
                emitQuad(PTT(x0, sz), PTT(x1, sz), PT(x1, sz, b->lo), PT(x0, sz, b->lo), base, cam, fog);
        }
        #undef PT
        #undef PTT
        vcount += (nx * nz * 2 + nz * 2 + nx * 2) * 6;
    }
    rlEnd();
    rlDrawRenderBatchActive();            // raylib batches: draw NOW, while culling is still off
    rlEnableBackfaceCulling();
}

// One continuous tunnel: roof (peaked, with underside and edge faces), and the two side walls, each swept along the
// joints with shared corner points, so neighbouring pieces meet exactly and never overlap.
static Vector3 tpt(const Tunnel *T, int j, float u, float off) {
    float x = T->x[j] + u * cosf(T->yaw[j]), z = T->z[j] + u * sinf(T->yaw[j]);
    return V3(x, terrainH(x, z) + off, z);
}
static void drawTunnels(Vector3 cam) {
    static const Color wallC = {168, 204, 232, 255}, roofC = {222, 238, 250, 255};
    const float RW = TW + 1.08f, OW = TW + 1.0f;
    rlDrawRenderBatchActive();
    rlDisableBackfaceCulling();
    rlBegin(RL_TRIANGLES);
    int vcount = 0;
    for (int ti = 0; ti < ntun; ti++) {
        const Tunnel *T = &tuns[ti];
        float nearD = 1e9f;
        for (int j = 0; j < T->n; j++) { float tx = T->x[j] - cam.x, tz = T->z[j] - cam.z, td = hypotf(tx, tz); nearD = fminf(nearD, td / backK(tz, td)); }
        if (nearD > 170 + 8) continue;
        if (vcount > 16000) { rlEnd(); rlDrawRenderBatchActive(); rlBegin(RL_TRIANGLES); vcount = 0; }
        vcount += (T->n - 1) * 8 * 6 * 2;
        for (int j = 0; j + 1 < T->n; j++) {
            float mx = 0.5f * (T->x[j] + T->x[j + 1]) - cam.x, mz = 0.5f * (T->z[j] + T->z[j + 1]) - cam.z;
            float md = sqrtf(mx * mx + mz * mz), fog = smooth01((md / backK(mz, md) - 8.0f - 55.0f) / 110.0f);
            Color under = roofC;
            if (j & 1) { under.r = (unsigned char)(under.r * 0.9f); under.g = (unsigned char)(under.g * 0.9f); under.b = (unsigned char)(under.b * 0.93f); }   // faint banding so depth reads inside
            #define P(k, u, off) tpt(T, (k), (u), (off))
            // roof top: two slopes meeting at the ridge
            emitQuad(P(j, -RW, ROOF_HI), P(j, 0, ROOF_HI + CROWN), P(j + 1, 0, ROOF_HI + CROWN), P(j + 1, -RW, ROOF_HI), roofC, cam, fog);
            emitQuad(P(j, 0, ROOF_HI + CROWN), P(j, RW, ROOF_HI), P(j + 1, RW, ROOF_HI), P(j + 1, 0, ROOF_HI + CROWN), roofC, cam, fog);
            // roof underside and the two outer edges of the slab
            emitQuad(P(j, -RW, ROOF_LO), P(j, RW, ROOF_LO), P(j + 1, RW, ROOF_LO), P(j + 1, -RW, ROOF_LO), under, cam, fog);
            emitQuad(P(j, -RW, ROOF_LO), P(j, -RW, ROOF_HI), P(j + 1, -RW, ROOF_HI), P(j + 1, -RW, ROOF_LO), roofC, cam, fog);
            emitQuad(P(j, RW, ROOF_LO), P(j, RW, ROOF_HI), P(j + 1, RW, ROOF_HI), P(j + 1, RW, ROOF_LO), roofC, cam, fog);
            // side walls (inner and outer face), from below the ground up to the roof
            for (int sd = -1; sd <= 1; sd += 2) {
                emitQuad(P(j, sd * TW, WALL_LO), P(j, sd * TW, ROOF_LO), P(j + 1, sd * TW, ROOF_LO), P(j + 1, sd * TW, WALL_LO), wallC, cam, fog);
                emitQuad(P(j, sd * OW, WALL_LO), P(j, sd * OW, ROOF_LO), P(j + 1, sd * OW, ROOF_LO), P(j + 1, sd * OW, WALL_LO), wallC, cam, fog);
            }
            #undef P
        }
        // end caps: the thickness of the roof slab and of the walls where the tunnel opens
        for (int e = 0; e < 2; e++) {
            int j = e ? T->n - 1 : 0;
            float ex = T->x[j] - cam.x, ez = T->z[j] - cam.z, ed = hypotf(ex, ez), fog = smooth01((ed / backK(ez, ed) - 8.0f - 55.0f) / 110.0f);
            #define P(u, off) tpt(T, j, (u), (off))
            emitQuad(P(-RW, ROOF_LO), P(0, ROOF_LO), P(0, ROOF_HI + CROWN), P(-RW, ROOF_HI), roofC, cam, fog);
            emitQuad(P(0, ROOF_LO), P(RW, ROOF_LO), P(RW, ROOF_HI), P(0, ROOF_HI + CROWN), roofC, cam, fog);
            for (int sd = -1; sd <= 1; sd += 2) emitQuad(P(sd * TW, WALL_LO), P(sd * OW, WALL_LO), P(sd * OW, ROOF_LO), P(sd * TW, ROOF_LO), wallC, cam, fog);
            #undef P
        }
    }
    rlEnd();
    rlDrawRenderBatchActive();
    rlEnableBackfaceCulling();
}

#include "christmas.h"                                            // XMAS: the Christmas decorations (server option --xmas, see christmas.h)

static void drawOriented(Vector3 pos, Vector3 n, float yaw) {
    rlTranslatef(pos.x, pos.y, pos.z);
    Vector3 ax = Vector3CrossProduct(V3(0, 1, 0), n);
    float al = Vector3Length(ax);
    if (al > 0.001f) rlRotatef(acosf(Clamp(n.y, -1, 1)) * RAD2DEG, ax.x / al, ax.y / al, ax.z / al);
    rlRotatef(-yaw * RAD2DEG, 0, 1, 0);
}

static void drawRider(const Rider *r, Vector3 cam) {
    float dx = r->pos.x - cam.x, dz = r->pos.z - cam.z;
    { float rd = 200.0f * backK(dz, sqrtf(dx * dx + dz * dz)); if (dx * dx + dz * dz > rd * rd) return; }
    Vector3 n = r->grounded ? terrainN(r->pos.x, r->pos.z) : V3(0, 1, 0);
    Color dark = {r->col.r / 3, r->col.g / 3, r->col.b / 3, 255};
    rlPushMatrix();
    drawOriented(add(r->pos, V3(0, 0.08f, 0)), n, r->yaw);
    DrawCubeV(V3(0, 0, 0), V3(0.55f, 0.1f, 2.1f), r->col);               // board
    DrawCubeV(V3(0, 0.02f, -1.05f), V3(0.4f, 0.06f, 0.25f), WHITE);      // nose
    DrawCubeV(V3(0, 0.75f, 0), V3(0.7f, 0.9f, 0.4f), dark);              // torso
    DrawCubeV(V3(0, 0.75f, -0.2f), V3(0.55f, 0.2f, 0.12f), r->col);      // chest light
    DrawCubeV(V3(0, 0.2f, 0.0f), V3(0.5f, 0.35f, 0.3f), dark);           // legs
    DrawSphere(V3(0, 1.5f, 0), 0.27f, (Color){235, 240, 250, 255});       // head
    DrawCubeV(V3(0, 1.52f, -0.2f), V3(0.4f, 0.1f, 0.1f), r->col);        // visor
    DrawCubeV(V3(0.38f, 0.85f, -0.5f), V3(0.12f, 0.14f, 1.1f), (Color){50, 55, 70, 255}); // rail
    DrawCubeV(V3(0.38f, 0.85f, -1.1f), V3(0.16f, 0.18f, 0.14f), r->col);
    rlPopMatrix();
}

static void drawBeams(void) {
    BeginBlendMode(BLEND_ADDITIVE);
    for (int i = 0; i < 24; i++) {
        Beam *b = &beams[i];
        if (b->life <= 0) continue;
        float a = b->life / 0.45f;
        DrawCylinderEx(b->a, b->b, 0.04f + 0.12f * a, 0.04f + 0.12f * a, 6, Fade(b->c, 0.55f * a));
        DrawCylinderEx(b->a, b->b, 0.02f * a + 0.01f, 0.02f * a + 0.01f, 4, Fade(WHITE, a));
    }
    EndBlendMode();
}

static void drawParts(void) {
    for (int i = 0; i < 900; i++) {
        Part *p = &parts[i];
        if (p->life <= 0) continue;
        float a = p->life / p->max;
        Color pc = p->c;
        pc.a = (unsigned char)(pc.a * Clamp(a * 1.5f, 0, 1));
        DrawCube(p->p, p->size, p->size, p->size, pc);
    }
}

static void drawGun(Vector3 eye, Vector3 dir, Vector3 right, Vector3 up, float cdFrac, Color col) {
    Vector3 p0 = add(add(add(eye, mul(right, 0.2f)), mul(up, -0.17f)), mul(dir, 0.55f));
    Vector3 p1 = add(add(add(eye, mul(right, 0.15f)), mul(up, -0.1f)), mul(dir, 1.7f));
    DrawCylinderEx(p0, p1, 0.022f, 0.014f, 8, (Color){38, 42, 56, 255});
    Vector3 m = Vector3Lerp(p0, p1, 0.6f);
    Color glow = lerpCol((Color){40, 40, 50, 255}, col, cdFrac);
    DrawCylinderEx(add(m, mul(dir, -0.03f)), add(m, mul(dir, 0.03f)), 0.03f, 0.03f, 8, glow);
    Vector3 q = Vector3Lerp(p0, p1, 0.15f);
    DrawCylinderEx(add(q, mul(dir, -0.1f)), q, 0.034f, 0.03f, 8, (Color){70, 76, 96, 255});
}

// ---------------------------------------------------------------- obstacle tests (./slope-shooter --test-obstacles)
static float slotXc(int cell, int slot, int type) {
    return (slot ? 1.0f : -1.0f) * ((type == OB_CURVED ? 13.0f : 14.0f) + hashf(cmod(cell), 600 + slot) * (type == OB_CURVED ? 3.0f : 8.0f));
}
static float slotV0(int cell, int slot) { return 76 + hashf(cmod(cell), 700 + slot) * 8; }
static Rider *freshRider(int i, Vector3 pos, Vector3 vel, float yaw, bool grounded) {
    memset(&R[i], 0, sizeof(Rider));
    R[i].alive = true; R[i].grounded = grounded; R[i].pos = pos; R[i].vel = vel; R[i].yaw = yaw;
    R[i].target = -1; R[i].react = 99; R[i].jumpLock = 0;
    return &R[i];
}
static void runSplashTest(void) {
    printf("\nsplash: shooter fires at the snow beside a target (hitscan, so projectile speed is untouched)\n");
    nbox = 0; boxCellLo = 1 << 30; ensureObstacles(0);
    float z = -30;
    float gaps[] = {1.0f, 2.5f, 3.5f, 6.0f};
    for (int air = 0; air < 2; air++) for (int k = 0; k < 4; k++) {
        freshRider(0, V3(0, terrainH(0, z + 30) + 0.02f, z + 30), V3(0, 0, 0), 0, true);
        Vector3 eye = eyeOf(&R[0]);
        Vector3 d = Vector3Normalize(V3(0, -0.8f, -1));
        Vector3 imp = add(eye, mul(d, rayWorld(eye, d, 500)));       // where the shot will actually land
        Vector3 tpos = V3(imp.x + gaps[k], terrainH(imp.x + gaps[k], imp.z), imp.z);
        freshRider(1, air ? add(tpos, V3(0, 3, 0)) : tpos, V3(0, 0, 0), 0, !air);
        fireShot(0, eye, d, eye);
        printf("  target %s, %.1f m from impact: %s\n", air ? "in the air " : "on the snow", gaps[k], R[1].alive ? "survives" : "KILLED");
    }
}
static void runObstacleTests(void) {
    const char *names[] = {"none", "canopy", "backstop", "tunnel", "curved"};
    printf("slot layout (cell slot type xc v0):\n");
    for (int c = 0; c < 6; c++) for (int sl = 0; sl < 2; sl++) {
        int t = slotType(c, sl);
        printf("  %d %d %-8s xc=%6.1f v0=%5.1f\n", c, sl, names[t], slotXc(c, sl, t), slotV0(c, sl));
    }
    int found[5][3][2], nfound[5] = {0};
    for (int c = 0; c < 40; c++) for (int sl = 0; sl < 2; sl++) {
        int t = slotType(c, sl);
        if (nfound[t] < 3) { found[t][nfound[t]][0] = c; found[t][nfound[t]][1] = sl; nfound[t]++; }
    }
    Input go = {1, 0, false, false, false};
    float dt = 1.0f / 60.0f;

    printf("\n[1] straight tunnel, rider centered at 30 m/s (expect: passes through)\n");
    for (int k = 0; k < nfound[OB_TUNNEL]; k++) {
        int c = found[OB_TUNNEL][k][0], sl = found[OB_TUNNEL][k][1];
        float xc = slotXc(c, sl, OB_TUNNEL), v0 = slotV0(c, sl), u0 = c * KL;
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100));
        float z0 = -(u0 + v0 - 10);
        Rider *p = freshRider(0, V3(xc, terrainH(xc, z0) + 0.02f, z0), V3(0, 0, -30), 0, true);
        float minSp = 1e9f; bool through = false; float maxDev = 0;
        for (int f = 0; f < 600; f++) {
            stepRider(p, 0, go, dt);
            float v = -p->pos.z - u0 - v0;
            if (v > 5 && v < 40) { minSp = fminf(minSp, Vector3Length(p->vel)); maxDev = fmaxf(maxDev, fabsf(p->pos.x - xc)); }
            if (v > 48) { through = true; break; }
        }
        printf("  cell %d slot %d: %s  min speed inside %.1f m/s, max sideways drift %.1f m\n", c, sl, through ? "PASSED" : "BLOCKED", minSp, maxDev);
    }

    printf("\n[2] drive straight at a tunnel side wall at 25 m/s (expect: never gets inside the wall)\n");
    {
        int c = found[OB_TUNNEL][0][0], sl = found[OB_TUNNEL][0][1];
        float xc = slotXc(c, sl, OB_TUNNEL), v0 = slotV0(c, sl), u0 = c * KL;
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100));
        float z0 = -(u0 + v0 + 22), x0 = xc - 12;
        for (int dtc = 0; dtc < 2; dtc++) {
            float step = dtc ? 1.0f / 30.0f : dt;
            Rider *p = freshRider(0, V3(x0, terrainH(x0, z0) + 0.02f, z0), V3(25, 0, 0), 1.5708f, true);
            float maxX = -1e9f;
            for (int f = 0; f < 150; f++) { stepRider(p, 0, go, step); maxX = fmaxf(maxX, p->pos.x); }
            printf("  dt=1/%d: wall outer face at x=%.1f, rider max x=%.1f -> %s\n", dtc ? 30 : 60, xc - 5.5f, maxX,
                   maxX < xc - 5.5f ? "held" : "PENETRATED");
        }
    }

    printf("\n[3] drop onto a canopy roof from 14 m (expect: lands on top, %.1f m above ground)\n", ROOF_HI);
    for (int k = 0; k < nfound[OB_CANOPY] && k < 2; k++) {
        int c = found[OB_CANOPY][k][0], sl = found[OB_CANOPY][k][1];
        float xc = slotXc(c, sl, OB_CANOPY), v0 = slotV0(c, sl), u0 = c * KL, z0 = -(u0 + v0 + 22);
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100));
        Rider *p = freshRider(0, V3(xc, terrainH(xc, z0) + 14, z0), V3(0, 0, 0), 0, false);
        p->jumpLock = -1;
        Input idle = {0, 0, false, false, false};
        float h = -1;
        for (int f = 0; f < 120 && h < 0; f++) { stepRider(p, 0, idle, dt); if (p->grounded) h = p->pos.y - terrainH(p->pos.x, p->pos.z); }
        printf("  cell %d slot %d: landed %.2f m above ground\n", c, sl, h);
    }
    printf("  walking under a canopy at 30 m/s, jump held (expect head bump, still passes):\n");
    {
        int c = found[OB_CANOPY][0][0], sl = found[OB_CANOPY][0][1];
        float xc = slotXc(c, sl, OB_CANOPY), v0 = slotV0(c, sl), u0 = c * KL, z0 = -(u0 + v0 + 8);
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100));
        Rider *p = freshRider(0, V3(xc, terrainH(xc, z0) + 0.02f, z0), V3(0, 0, -30), 0, true);
        Input hop = {1, 0, false, true, false};
        float maxH = 0; bool passed = false;
        for (int f = 0; f < 200; f++) {
            stepRider(p, 0, hop, dt);
            float v = -p->pos.z - u0 - v0;
            if (v > 17 && v < 27) maxH = fmaxf(maxH, p->pos.y - terrainH(p->pos.x, p->pos.z));   // strictly under the roof
            if (v > 40) { passed = true; break; }
        }
        printf("  max height above ground under the roof %.2f m (roof underside %.1f, head 2.0 -> expect <= %.1f), %s\n", maxH, ROOF_LO, ROOF_LO - 2.0f, passed ? "passed" : "STUCK");
    }

    printf("\n[3b] drop onto the peaked tunnel roof (expect: lands %.1f m up on the ridge, lower on the slopes, then slides sideways off the pitch)\n", ROOF_HI + CROWN);
    {
        int c = found[OB_TUNNEL][0][0], sl = found[OB_TUNNEL][0][1];
        float xc = slotXc(c, sl, OB_TUNNEL), v0 = slotV0(c, sl), u0 = c * KL, z0 = -(u0 + v0 + 22);
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100));
        float offs[3] = {-2.5f, 0.0f, 2.5f};
        for (int k = 0; k < 3; k++) {
            float x0 = xc + offs[k];
            Rider *p = freshRider(0, V3(x0, terrainH(x0, z0) + 16, z0), V3(0, 0, 0), 0, false);
            p->jumpLock = -1;
            Input idle = {0, 0, false, false, false};
            float landH = -1, vx30 = 0, dx = 0; int landedAt = -1;
            for (int f = 0; f < 150; f++) {
                stepRider(p, 0, idle, dt);
                if (p->grounded && landedAt < 0) { landedAt = f; landH = p->pos.y - terrainH(p->pos.x, p->pos.z); }
                if (landedAt >= 0 && f == landedAt + 12) { vx30 = p->vel.x; dx = p->pos.x - x0; }
            }
            printf("  dropped at %+.1f m from the ridge: landed %.2f m above ground; 12 frames later sideways speed %+.1f m/s, moved %+.1f m sideways\n", offs[k], landH, vx30, dx);
        }
    }

    printf("\n[4] bots (AI) driving through tunnels, 15 s each (expect: exit the far end)\n");
    for (int t = OB_TUNNEL; t <= OB_CURVED; t++) for (int k = 0; k < nfound[t]; k++) {
        int c = found[t][k][0], sl = found[t][k][1];
        float xc = slotXc(c, sl, t), v0 = slotV0(c, sl), u0 = c * KL;
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100)); buildPillars(-(u0 + 100));
        for (int i = 0; i < NR; i++) R[i].alive = false;
        float z0 = -(u0 + v0 - 12);
        Rider *b = freshRider(1, V3(xc, terrainH(xc, z0) + 0.02f, z0), V3(0, 0, -25), 0, true);
        float tExit = -1, minX = 1e9f, maxX = -1e9f;
        int underRoof = 0;
        for (int f = 0; f < 900; f++) {
            gameTime += dt;
            b->cd -= dt;
            Input in = thinkBot(1, dt);
            stepRider(b, 1, in, dt);
            minX = fminf(minX, b->pos.x); maxX = fmaxf(maxX, b->pos.x);
            for (int q = 0; q < nbox; q++) {                     // is the bot inside a roofed section right now?
                Box *bx = &boxes[q];
                if (bx->kind != 1) continue;
                float ddx = b->pos.x - bx->x, ddz = b->pos.z - bx->z;
                if (fabsf(ddx * bx->c + ddz * bx->s) < bx->hx && fabsf(ddx * bx->s - ddz * bx->c) < bx->hz &&
                    b->pos.y < terrainH(b->pos.x, b->pos.z) + ROOF_LO) { underRoof++; break; }
            }
            if (-b->pos.z - u0 - v0 > 48 && tExit < 0) { tExit = f * dt; break; }
        }
        printf("  %-7s cell %2d slot %d: %s%s  frames inside the roofed part: %d  (x range %.0f..%.0f)\n", names[t], c, sl, tExit >= 0 ? "EXITED at " : "DID NOT EXIT",
               tExit >= 0 ? TextFormat("%.1fs", tExit) : "", underRoof, minX, maxX);
    }

    printf("\n[5] hitscan rays\n");
    {
        int c = found[OB_CANOPY][0][0], sl = found[OB_CANOPY][0][1];
        float xc = slotXc(c, sl, OB_CANOPY), v0 = slotV0(c, sl), u0 = c * KL, z0 = -(u0 + v0 + 22);
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100)); buildPillars(-(u0 + 100));
        float g = terrainH(xc, z0);
        printf("  from 30 m above the roof straight down : %.1f (roof top is %.1f below)\n", rayObstacles(V3(xc, g + 30, z0), V3(0, -1, 0), 100), 30 - ROOF_HI);
        printf("  from under the roof straight up        : %.1f (underside is %.1f above)\n", rayObstacles(V3(xc, g + 1.7f, z0), V3(0, 1, 0), 100), ROOF_LO - 1.7f);
        printf("  from under the roof out the open side  : %.1f (100 = clear)\n", rayObstacles(V3(xc, g + 1.7f, z0), V3(1, 0, 0), 100));
        c = found[OB_BACKSTOP][0][0]; sl = found[OB_BACKSTOP][0][1];
        xc = slotXc(c, sl, OB_BACKSTOP); v0 = slotV0(c, sl); u0 = c * KL;
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(u0 + 100)); buildPillars(-(u0 + 100));
        float zs = -(u0 + v0 + 5); g = terrainH(xc, zs);
        Vector3 along = Vector3Normalize(V3(0, -SLOPE, -1));
        printf("  shooter uphill of a backstop, aimed down the slope: %.1f (wall is ~12.3 away)\n", rayObstacles(V3(xc, g + 1.7f, zs), along, 100));
        float zf = -(u0 + v0 + 30); g = terrainH(xc, zf);
        printf("  shooter on the open (downhill) side, aimed uphill : %.1f (wall is ~11.3 away)\n", rayObstacles(V3(xc, g + 1.7f, zf), Vector3Normalize(V3(0, SLOPE, 1)), 100));
        float zs2 = -(u0 + v0 + 5), xs = xc + 18; g = terrainH(xs, zs2);
        printf("  shooter uphill but 18 m off to the side, aimed down: %.1f (100 = clear)\n", rayObstacles(V3(xs, g + 1.7f, zs2), along, 100));
    }
}

// ---------------------------------------------------------------- kicker test (./slope-shooter --test-kicker)
// Drives a rider into a kicker at various speeds / angles / lateral offsets and reports air time.
static void runKickerTests(void) {
    int cell = 3;
    float kx = (hashf(cmod(cell), 77) - 0.5f) * 44.0f;
    printf("kicker cell %d at x=%.1f\n", cell, kx);
    float speeds[] = {8, 12, 18, 28, 40, 55};
    float yaws[] = {0, 0.2f, -0.2f, 0.45f, -0.45f};
    float xoffs[] = {0, 4, 7, 9, 11, 13};
    printf("rows: speed | cols: lateral offset at lip (m)  | cell = air time after the lip (s), '--' = stays on ground\n");
    int noAir = 0, total = 0;
    for (int yi = 0; yi < 5; yi++) {
        printf("\nyaw %.2f rad\n speed |", yaws[yi]);
        for (int xi = 0; xi < 6; xi++) printf(" %5.0f", xoffs[xi]);
        printf("\n");
        for (int si = 0; si < 6; si++) {
            printf("  %4.0f |", speeds[si]);
            for (int xi = 0; xi < 6; xi++) {
                memset(&R[0], 0, sizeof(Rider));
                npil = 0;
                Rider *p = &R[0];
                p->alive = true; p->grounded = true; p->yaw = yaws[yi];
                float u0 = cell * KL - 45;
                float x0 = kx + xoffs[xi] - tanf(yaws[yi]) * (45 + KR);
                p->pos = V3(x0, terrainH(x0, -u0) + 0.02f, -u0);
                p->vel = mul(V3(sinf(p->yaw), 0, -cosf(p->yaw)), speeds[si]);
                Input in = {1, 0, false, false, false};
                float dt = 1.0f / 60.0f, air = 0;
                float lipX = 0; bool lipSeen = false;
                for (int k = 0; k < 480; k++) {
                    stepRider(p, 0, in, dt);
                    float u = -p->pos.z - cell * KL;
                    if (!lipSeen && u >= KR) { lipSeen = true; lipX = p->pos.x; }
                    if (lipSeen && u < KR + 40 && !p->grounded) air += dt;
                }
                float w = 1 - smooth01((fabsf(lipX - kx) - 8) / 7);   // kicker strength under the lip
                if (w < 0.2f) { printf("   off "); continue; }       // path missed the kicker, not a valid case
                total++;
                if (air < 0.12f) { noAir++; printf("    -- "); } else printf(" %5.2f", air);
            }
            printf("\n");
        }
    }
    printf("\nno-air cases: %d / %d\n", noAir, total);

    // Regression 1: plain riding on bumpy terrain (kicker-free x, no jump) -> how much of the time are we airborne?
    printf("\nbump riding, 600 frames, no kickers crossed: speed | air%% | takeoffs\n");
    for (int si = 0; si < 4; si++) {
        float sp[] = {12, 25, 40, 55};
        memset(&R[0], 0, sizeof(Rider)); npil = 0;
        Rider *p = &R[0];
        p->alive = true; p->grounded = true; p->yaw = 0;
        float z0 = -(cell * KL + KR + KD + 25);      // start just past a kicker's drop
        p->pos = V3(35, terrainH(35, z0) + 0.02f, z0);
        p->vel = V3(0, 0, -sp[si]);
        Input in = {1, 0, false, false, false};
        int airF = 0, takeoffs = 0; bool was = true;
        for (int k = 0; k < 600; k++) {
            if (-p->pos.z - (cell + 1) * KL > -30) break;   // stop before the next kicker
            stepRider(p, 0, in, 1.0f / 60.0f);
            if (!p->grounded) airF++;
            if (!p->grounded && was) takeoffs++;
            was = !p->grounded ? false : true;
            if (p->grounded) was = true;
        }
        printf("  %5.0f | %4.0f%% | %d\n", sp[si], 100.0f * airF / 600, takeoffs);
    }

    // Regression 2: jump timed at the lip should still beat not jumping.
    printf("\njump timing at the lip (speed 28, straight, centered): jump at u-offset -> air time\n");
    for (int ji = -1; ji < 6; ji++) {
        memset(&R[0], 0, sizeof(Rider)); npil = 0;
        Rider *p = &R[0];
        p->alive = true; p->grounded = true; p->yaw = 0;
        float u0 = cell * KL - 45;
        p->pos = V3(kx, terrainH(kx, -u0) + 0.02f, -u0);
        p->vel = V3(0, 0, -28);
        float air = 0, peak = 0, dist = 0;
        for (int k = 0; k < 480; k++) {
            float u = -p->pos.z - cell * KL;
            Input in = {1, 0, false, ji >= 0 && u > KR - 2.0f * ji && u < KR - 2.0f * ji + 1.5f, false};
            stepRider(p, 0, in, 1.0f / 60.0f);
            if (u >= KR - 3 && u < KR + 60 && !p->grounded) { dist = u - KR; air += 1.0f / 60.0f; peak = fmaxf(peak, p->pos.y - terrainH(p->pos.x, p->pos.z)); }
        }
        if (ji < 0) printf("  no jump        -> %.2f s, peak %.1f m, flew %.0f m past lip\n", air, peak, dist); else printf("  %2.0f m before lip -> %.2f s, peak %.1f m, flew %.0f m past lip\n", 2.0f * ji, air, peak, dist);
    }
}

// ---------------------------------------------------------------- main
// ---------------------------------------------------------------- fixed-step simulation (what a server runs)
// Everything that decides gameplay lives in simTick(): it needs no window, no audio and no mouse, so the same code
// can run in a headless server. Rendering interpolates between ticks (see prevPos / alpha in main).
#define SIM_DT (1.0f / 60.0f)
typedef struct { Input in; float yaw, pitch; bool fire; float viewTick; } UserCmd;   // one tick of a player's input (what clients send). viewTick = server tick the shooter was SEEING (0 = none) for lag compensation
static UserCmd cmds[MAXR];
#define ABSENT_T 1.0e9f           // respawn value meaning "no rider in this slot" (server --no-bots); also travels in snapshots
static int botTarget = 99;       // server: how many EMPTY slots hold a bot (changeable by clients with MSG_BOTS)
static bool freeBots = true;    // bots are never moved to you; they ride, lap and catch up like online players (default; unticked in the singleplayer menu to get the old catch-up)   // singleplayer option: bots are never moved to you; they ride, lap and catch up like online players
static bool noBots = false;     // server option: slots without a human stay empty instead of holding a bot
static bool human[MAXR];        // riders driven by cmds[] (the local player; later, remote clients). Everyone else is a bot.
static int focus = 0;           // rider the arena is built around (spawns, obstacle streaming); -1 = middle of all riders
static bool headless = false;   // no window at all: every rider is a bot
static uint32_t simTickNo = 0;

static float arenaZ(int self) {
    if (serverMode)                                     // online: spawn and gather bots around a human player (laps make "the average" meaningless)
        for (int j = 0; j < NR; j++) if (j != self && human[j] && R[j].alive) return R[j].pos.z;
    if (focus >= 0 && focus != self) return R[focus].pos.z;
    float sz = 0; int n = 0;
    for (int j = 0; j < NR; j++) if (j != self && R[j].alive) { sz += R[j].pos.z; n++; }
    if (n) return sz / n;
    return self >= 0 ? R[self].pos.z : 0;
}

static Vector3 rpos(int i, float a) { return Vector3Lerp(prevPos[i], R[i].pos, a); }   // render position between two ticks

// ---- lag compensation: positions of every rider for the last HIST ticks. When a player fires, the server briefly
// moves the OTHER riders back to where that player was seeing them (their screen shows others ~115 ms in the past
// plus the network delay), judges the shot, then puts everyone back. Capped at 15 ticks (250 ms) so a laggy player
// can't shoot far into the past.
#define HIST 64
#define MAX_REWIND 15
static Vector3 histP[HIST][MAXR];
static bool histA[HIST][MAXR];
static uint32_t histT[HIST];
static Vector3 lagSaved[MAXR];
static bool lagMoved[MAXR];
static int lagRewound = 0;       // riders moved by the last lagBegin (for tests/diagnostics)
static long lagShots = 0, lagShotsComp = 0;   // human shots, and how many of them were rewound
static void recordHistory(void) {
    int k = simTickNo % HIST;
    histT[k] = simTickNo;
    for (int i = 0; i < NR; i++) { histP[k][i] = R[i].pos; histA[k][i] = R[i].alive; }
}
static void lagBegin(float view, int shooter) {
    lagRewound = 0;
    memset(lagMoved, 0, sizeof lagMoved);
    if (!(view > 0) || simTickNo < 2) return;
    float latest = (float)(simTickNo - 1);                    // newest recorded tick (this tick isn't recorded yet)
    view = Clamp(view, latest - MAX_REWIND, latest);
    uint32_t t0 = (uint32_t)floorf(view), t1 = (float)(t0 + 1) <= latest ? t0 + 1 : t0;
    float f = view - (float)t0;
    if (histT[t0 % HIST] != t0 || histT[t1 % HIST] != t1) return;
    for (int i = 0; i < NR; i++) {
        if (i == shooter || !R[i].alive || !histA[t0 % HIST][i] || !histA[t1 % HIST][i]) continue;
        Vector3 a = histP[t0 % HIST][i], b = histP[t1 % HIST][i];
        if (Vector3Distance(a, b) > 25) continue;             // teleported (respawn): don't blend across it
        lagSaved[i] = R[i].pos; lagMoved[i] = true; lagRewound++;
        R[i].pos = Vector3Lerp(a, b, f);
    }
}
static void lagEnd(void) { for (int i = 0; i < NR; i++) if (lagMoved[i]) R[i].pos = lagSaved[i]; }

// Who is rider i aiming at right now? Bots: their AI target once they've been tracking it a moment. Humans: whoever is
// close to the middle of their crosshair (within ~5 degrees, in range and in line of sight).
static int aimSlotOf(int i) {
    Rider *r = &R[i];
    if (!r->alive) return -1;
    if (!human[i]) return (r->target >= 0 && r->target < NR && r->aimT > 0.35f && R[r->target].alive) ? r->target : -1;
    Vector3 eye = add(r->pos, V3(0, 1.7f, 0));
    Vector3 dir = V3(sinf(r->yaw) * cosf(r->pitch), sinf(r->pitch), -cosf(r->yaw) * cosf(r->pitch));
    int best = -1; float bestD = 200;
    for (int j = 0; j < NR; j++) {
        if (j == i || !R[j].alive) continue;
        Vector3 to = sub(add(nearImg(R[j].pos, eye), V3(0, 1.1f, 0)), eye);
        float d = Vector3Length(to);
        if (d < 1 || d > bestD || dot(dir, to) < 0.996f * d) continue;            // not within ~5 degrees
        if (rayWorld(eye, mul(to, 1 / d), d) < d - 0.001f) continue;              // something in the way
        best = j; bestD = d;
    }
    return best;
}

static void logLine(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Friction eases off as a rider gets far from everyone else (distance along the loop, the short way round), so whoever pulls
// ahead (or falls behind) builds speed and comes back round to the others sooner instead of riding alone. Quantised to a byte
// because it travels in snapshots and clients predict with the same number.
static bool aloneMuted[MAXR];                        // the rider that loses the buff to keep the count odd (see computeAlone)
// Which rule decides how much help (0..1) a rider gets. Compared by --test-gap (see there for the results).
//   0 BASE   nearest rider overall; helped only if it is downhill of you; smoothstep of the distance (the original rule)
//   1 EARLY  the same but starting earlier and ramping faster
//   2 AHEAD  distance to the nearest rider AHEAD (downhill) of you, smoothstep, whoever is behind you
//   3 PD     AHEAD, eased off the faster you are already closing in (stops overshooting / flying past)
//   4 TTC    time-to-contact: wants to close the gap within ALONE_TTC seconds; helps only as much as that needs
//   5 PACK   distance to the median of everyone else (the middle of the pack), helped only if you are uphill of it
static int aloneAlgo = 5;
static bool aloneMute = false;      // (the odd-count rule was for the old nearest-rider rule, where two riders alone together were both helped equally)
static float aloneS = -1, aloneR = -1, aloneTTC = 7.0f, aloneDV = 18.0f;     // overrides for experiments (-1: the algorithm's own)
static void computeAlone(void) {
    float S0 = aloneAlgo == 0 ? 60.0f : ALONE_START, R0 = aloneAlgo == 0 ? 180.0f : ALONE_RANGE;
    float S = aloneS >= 0 ? aloneS : S0, Rg = aloneR >= 0 ? aloneR : R0;
    for (int i = 0; i < NR; i++) {
        Rider *r = &R[i]; r->alone = 0;
        if (!r->alive || !human[i]) continue;               // only real players get the help (bots still count as 'someone nearby' below)
        float dmin = 1e9f, nearDz = 0, gA = 1e9f; int jA = -1;
        float dzs[MAXR]; int nd = 0;
        for (int j = 0; j < NR; j++) {
            if (j == i || !R[j].alive) continue;
            float dx = r->pos.x - R[j].pos.x, dz = wrapZ(r->pos.z - R[j].pos.z), d = sqrtf(dx * dx + dz * dz);
            if (d < dmin) { dmin = d; nearDz = dz; }
            if (dz > 0 && d < gA) { gA = d; jA = j; }          // dz > 0: j is downhill of i, i.e. ahead
            dzs[nd++] = dz;
        }
        if (dmin > 1e8f) continue;                       // nobody else around: nothing to catch up with
        float a = 0;
        switch (aloneAlgo) {
        case 0: case 1:
            if (nearDz < 0 || (nearDz == 0 && R[i].pos.x < 0)) continue;   // only the one BEHIND (uphill of) its nearest rider gets the help, so the pack closes up
            a = smooth01((dmin - S) / Rg);
            break;
        case 2: if (jA < 0) continue; a = smooth01((gA - S) / Rg); break;
        case 3: {
            if (jA < 0) continue;
            float closing = R[jA].vel.z - r->vel.z;                        // m/s the gap is shrinking by
            a = smooth01((gA - S) / Rg) * Clamp(1.0f - fmaxf(closing, 0) / 12.0f, 0, 1);
            break; }
        case 4: {
            if (jA < 0 || gA <= S) continue;
            float closing = R[jA].vel.z - r->vel.z, want = (gA - S) / aloneTTC;
            a = Clamp((want - closing) / aloneDV, 0, 1);
            break; }
        case 5: {
            for (int x = 1; x < nd; x++) { float v = dzs[x]; int y = x - 1; while (y >= 0 && dzs[y] > v) { dzs[y + 1] = dzs[y]; y--; } dzs[y + 1] = v; }
            float med = nd & 1 ? dzs[nd / 2] : 0.5f * (dzs[nd / 2 - 1] + dzs[nd / 2]);
            if (med <= 0) continue;                                        // the pack is behind or level: nothing to chase
            a = smooth01((med - S) / Rg);
            break; }
        }
        r->alone = roundf(a * 255.0f) / 255.0f;
    }
    // The number of riders with the buff must be ODD: if everyone who is far from the pack were buffed equally (say two
    // riders, both alone), they would ride at the same speed and never meet. So when the count is even, one of them loses
    // the buff (the least buffed; whoever lost it last time keeps losing it, so it doesn't flip back and forth).
    int cnt = 0; for (int i = 0; i < NR; i++) if (R[i].alone > 0) cnt++; else aloneMuted[i] = false;
    if (aloneMute && cnt > 0 && cnt % 2 == 0) {
        int pick = -1;
        for (int i = 0; i < NR; i++) if (aloneMuted[i] && R[i].alone > 0) pick = i;
        if (pick < 0) for (int i = 0; i < NR; i++) if (R[i].alone > 0 && (pick < 0 || R[i].alone <= R[pick].alone)) pick = i;   // (ties: the later slot)
        for (int i = 0; i < NR; i++) aloneMuted[i] = false;
        aloneMuted[pick] = true; R[pick].alone = 0;
    } else for (int i = 0; i < NR; i++) aloneMuted[i] = false;
}
static const char *solidViolation(const Rider *r);
static const char *sweepViolation(Vector3 a, Vector3 b);
static bool paranoid = false;                 // --paranoid: check every rider (players and bots) against every solid after every tick
static long paranoidTicks = 0, paranoidBad = 0;
static void simTick(float dt) {
    gameTime += dt;
    simTickNo++;
    float zs[MAXR]; int nz = 0;
    for (int i = 0; i < NR; i++) if (R[i].alive) zs[nz++] = R[i].pos.z;
    if (nz == 0) zs[nz++] = focus >= 0 ? R[focus].pos.z : arenaZ(-1);
    if (serverMode || freeBots) { ensureObstaclesMulti(zs, nz); buildPillarsMulti(zs, nz); }
    else { float zc = focus >= 0 ? R[focus].pos.z : arenaZ(-1); ensureObstacles(zc); buildPillars(zc); }
    int botRank = 0;
    computeAlone();
    for (int i = 0; i < NR; i++) R[i].isHum = human[i];
    bool autoAggro = autoplay && !headless;          // debug autopilot: rider 0 hunts harder than the other bots
    for (int i = 0; i < NR; i++) {
        Rider *r = &R[i];
        r->cd -= dt;
        if (serverMode && !human[i]) {                  // empty slot: the first botTarget of them hold a bot, the rest stay empty
            if (botRank++ >= botTarget) { r->alive = false; r->respawn = ABSENT_T; r->aimAt = -1; continue; }
            if (r->respawn >= 1.0e8f) { r->respawn = 0.5f; r->kills = r->deaths = r->streak = 0; r->alive = false; }   // a bot joins
        }
        if (!r->alive) {
            r->respawn -= dt;
            if (r->respawn <= 0 && (!human[i] || !over)) {
                int kl = r->target;                                         // (while dead, target is whoever killed us)
                // Prefer to come back BEHIND (uphill of) whoever killed us, so we can chase them down.
                if (kl >= 0 && kl < NR && kl != i && R[kl].alive) spawnRider(i, R[kl].pos.z + 80);
                else spawnRider(i, arenaZ(i));
            }
            continue;
        }
        Input in;
        if (human[i]) {
            in = cmds[i].in;
            r->yaw = cmds[i].yaw;
            r->pitch = Clamp(cmds[i].pitch, -1.45f, 1.45f);
        } else {
            in = thinkBot(i, dt);                    // bots aim and fire inside thinkBot
        }
        Vector3 preStep = r->pos;
        stepRider(r, i, in, dt);
        if (paranoid) {
            paranoidTicks++;
            const char *why = solidViolation(r);
            if (!why) why = sweepViolation(preStep, r->pos);
            if (why) { paranoidBad++; if (paranoidBad <= 40) logLine("PARANOID: %s %d %s: (%.2f,%.2f,%.2f) -> (%.2f,%.2f,%.2f) vel (%.0f,%.0f,%.0f)", human[i] ? "player" : "bot", i, why, preStep.x, preStep.y, preStep.z, r->pos.x, r->pos.y, r->pos.z, r->vel.x, r->vel.y, r->vel.z); }
        }
        if (human[i]) {
            if (cmds[i].fire && !over && r->cd <= 0) {
                Vector3 eye = add(r->pos, V3(0, 1.7f, 0));
                Vector3 dir = V3(sinf(r->yaw) * cosf(r->pitch), sinf(r->pitch), -cosf(r->yaw) * cosf(r->pitch));
                Vector3 right = Vector3Normalize(Vector3CrossProduct(dir, V3(0, 1, 0)));
                Vector3 up = Vector3CrossProduct(right, dir);
                lagBegin(cmds[i].viewTick, i);
                lagShots++; if (lagRewound) lagShotsComp++;
                fireShot(i, eye, dir, add(add(add(eye, mul(right, 0.2f)), mul(up, -0.14f)), mul(dir, 1.3f)));
                lagEnd();
                r->cd = RAIL_CD;
            }
        } else {
            if (autoAggro && i == 0 && r->target >= 0 && R[r->target].alive && r->cd <= 0 && r->aimT > 0.5f) {
                Vector3 eye = add(r->pos, V3(0, 1.7f, 0));
                Vector3 dir = Vector3Normalize(sub(add(nearImg(R[r->target].pos, eye), V3(0, 1.1f, 0)), eye));
                fireShot(0, eye, dir, add(eye, mul(dir, 1)));
                r->cd = RAIL_CD; r->aimT = 0.2f;
            }
            if (i != 0 || headless) {                // keep the arena together (unless the bots are free-roaming)
                float dz = wrapZ(r->pos.z - arenaZ(i));
                if (Vector3Length(r->vel) < 4) r->stuckT += dt; else r->stuckT = 0;
                if (r->stuckT > 2.0f) stuckRespawns++;
                if ((!freeBots && (dz > 130 || dz < -260)) || r->stuckT > 2.0f) spawnRider(i, arenaZ(i));
            }
        }
    }
    for (int i = 0; i < NR; i++)                        // keep coordinates small (float precision): drop a rider back by whole laps, which looks identical
        if (R[i].pos.z < -12 * LOOPL) {
            float k = 10, dy = SLOPE * k * LOOPL;
            R[i].pos.z += k * LOOPL; R[i].pos.y += dy; prevPos[i].z += k * LOOPL; prevPos[i].y += dy;
        }
    for (int i = 0; i < NR; i++) R[i].aimAt = aimSlotOf(i);
    recordHistory();
}

// (history is recorded at the end of each tick)
// Order-sensitive hash of everything that matters: two runs with the same seed must produce the same value.
static uint64_t simHash(void) {
    uint64_t h = 1469598103934665603ULL;
    #define MIX(x) do { uint32_t u_; memcpy(&u_, &(x), 4); h = (h ^ u_) * 1099511628211ULL; } while (0)
    for (int i = 0; i < NR; i++) {
        MIX(R[i].pos.x); MIX(R[i].pos.y); MIX(R[i].pos.z); MIX(R[i].vel.x); MIX(R[i].vel.y); MIX(R[i].vel.z);
        MIX(R[i].yaw); MIX(R[i].pitch);
        int k = R[i].kills * 131 + R[i].deaths * 7 + R[i].alive * 3 + R[i].grounded; MIX(k);
    }
    #undef MIX
    return h;
}

static void runLagTest(void) {
    printf("\nlag compensation: a target runs sideways at 30 m/s; the shooter aims at where it was 8 ticks (133 ms) ago\n");
    SetRandomSeed(1); numBots = 1; focus = -1; headless = true;
    int hitsOff = 0, hitsOn = 0, trials = 12;
    for (int mode = 0; mode < 2; mode++) for (int trial = 0; trial < trials; trial++) {
        newMatch(); simTickNo = 100; memset(histT, 0, sizeof histT);
        float z = -60 - trial * 3.0f, x0 = -20;
        freshRider(0, V3(0, terrainH(0, z + 40) + 0.02f, z + 40), V3(0, 0, 0), 0, true);
        freshRider(1, V3(x0, terrainH(x0, z), z), V3(0, 0, 0), 0, true);
        Vector3 seen = V3(0, 0, 0);
        for (int k = 0; k < 20; k++) {                         // 20 ticks of history, target moving +x
            simTickNo++;
            float x = x0 + 0.5f * k;                           // 30 m/s at 60 ticks/s
            R[1].pos = V3(x, terrainH(x, z), z);
            recordHistory();
            if (k == 20 - 1 - 8) seen = R[1].pos;              // where the shooter was looking 8 ticks ago
        }
        simTickNo++;                                           // the tick in which the shot is processed
        Vector3 eye = add(R[0].pos, V3(0, 1.7f, 0));
        Vector3 aim = Vector3Normalize(sub(add(seen, V3(0, 1.0f, 0)), eye));
        R[1].alive = true; R[0].kills = 0;
        float view = (float)(simTickNo - 1 - 8);               // the tick the shooter's screen showed
        if (mode == 1) lagBegin(view, 0); else lagRewound = 0;
        fireShot(0, eye, aim, eye);
        if (mode == 1) lagEnd();
        bool hit = !R[1].alive;
        if (mode == 0) hitsOff += hit; else hitsOn += hit;
    }
    printf("  without compensation: %d/%d shots hit\n", hitsOff, trials);
    printf("  with compensation:    %d/%d shots hit -> %s\n", hitsOn, trials, (hitsOn == trials && hitsOff < trials / 2) ? "PASSED" : "FAILED");
    // the rewind must be undone, and must be capped
    newMatch(); simTickNo = 200;
    for (int k = 0; k < 30; k++) { simTickNo++; R[1].pos = V3(k * 1.0f, 0, -50); recordHistory(); }
    simTickNo++;
    Vector3 now = R[1].pos;
    lagBegin((float)(simTickNo - 1 - 40), 0);                  // asks 40 ticks into the past: must be limited to 15
    float rewoundBy = now.x - R[1].pos.x;
    lagEnd();
    printf("  asking for 40 ticks back is capped to %.0f ticks, and positions restored afterwards: %s -> %s\n", rewoundBy, R[1].pos.x == now.x ? "yes" : "NO",
           (fabsf(rewoundBy - MAX_REWIND) < 0.01f && R[1].pos.x == now.x) ? "PASSED" : "FAILED");
}
// Stress test for "phasing through" solids: riders are thrown at every wall/post from random sides, angles, speeds and
// input combinations; a failure is a tick where the rider is embedded in a solid or has crossed its thin axis.
static void runPhaseTest(void) {
    printf("phase-through stress test (walls, tunnel sides, backstops, posts)\n");
    SetRandomSeed(7); numBots = 1; focus = -1; headless = true;
    newMatch();
    typedef struct { long runs, fail; float firstSpeed; int firstSide; } Stat;
    Stat st[4][5] = {{{0}}};                       // [obstacle][speed bucket]
    long underground = 0;                           // riders that tunnelled into the terrain itself (reported separately)
    const float buckets[5] = {40, 80, 110, 140, 170};
    int shown = 0, replays = 0;
    for (int cell = 0; cell < 24; cell++) {
        nbox = 0; boxCellLo = 1 << 30;
        ensureObstacles(-(cell * KL + 100));
        for (int bi = 0; bi < nbox; bi++) {
            Box B = boxes[bi];
            if (B.kind == 1) continue;                                        // roofs aren't horizontal obstacles
            for (int trial = 0; trial < 40; trial++) {
                int bucket = trial % 5;
                float speed = buckets[bucket] * (0.8f + 0.2f * frand(0, 1));
                float ang = frand(0, 6.2832f);                                // side we come from (any direction)
                float dist = 25 + frand(0, 15);
                float tx = frand(-B.hx, B.hx), tz = frand(-B.hz, B.hz);       // aim at a random spot inside it
                // local->world: lx along (c,s), lz along (s,-c)
                Vector3 tgt = V3(B.x + tx * B.c + tz * B.s, 0, B.z + tx * B.s - tz * B.c);
                Vector3 start = V3(tgt.x + cosf(ang) * dist, 0, tgt.z + sinf(ang) * dist);
                float gy = terrainH(start.x, start.z);
                bool inSolid = false;                                          // (don't start inside another solid)
                for (int k = 0; k < nbox; k++) {
                    Box *o = &boxes[k]; if (o->kind == 1) continue;
                    float ax = start.x - o->x, az = start.z - o->z;
                    if (fabsf(ax * o->c + az * o->s) < o->hx + RR + 0.5f && fabsf(ax * o->s - az * o->c) < o->hz + RR + 0.5f) inSolid = true;
                }
                if (inSolid) continue;
                bool air = frand(0, 1) < 0.25f;
                Rider *p = freshRider(0, V3(start.x, gy + 0.02f + (air ? frand(0, 6) : 0), start.z), V3(0, 0, 0), 0, !air);
                Vector3 dir = Vector3Normalize(V3(tgt.x - start.x, 0, tgt.z - start.z));
                p->yaw = atan2f(dir.x, -dir.z);
                p->vel = mul(dir, speed);
                Input in = {1, frand(0, 1) < 0.3f ? (frand(0, 1) < 0.5f ? 1.0f : -1.0f) : 0.0f, false, frand(0, 1) < 0.2f, frand(0, 1) < 0.4f};
                Rider initR = *p; Input initIn = in;
                bool failed = false; float px0 = p->pos.x, pz0 = p->pos.z;
                float tr[10][6]; int ntr = 0;
                for (int t = 0; t < 240 && !failed; t++) {
                    float oldx = p->pos.x, oldz = p->pos.z, oldy = p->pos.y;
                    stepRider(p, 0, in, SIM_DT);
                    {   float *q = tr[ntr % 10]; ntr++;
                        q[0] = p->pos.x; q[1] = p->pos.z; q[2] = p->vel.x; q[3] = p->vel.z; q[4] = p->pos.y - terrainH(p->pos.x, p->pos.z); q[5] = p->grounded; }
                    if (Vector3Distance(p->pos, V3(B.x, p->pos.y, B.z)) > B.rad + 60 && t > 10) break;
                    for (int k = 0; k < nbox && !failed; k++) {
                        Box *b = &boxes[k];
                        if (b->kind == 1) continue;
                        float g = terrainH(p->pos.x, p->pos.z), feet = p->pos.y - g;
                        if (oldy - terrainH(oldx, oldz) < -2.0f) { underground++; break; }   // already inside the terrain: not a wall problem
                        if (feet > b->hi - 1.3f || feet + 2.0f < b->lo) continue;         // above it / under it
                        float dx = p->pos.x - b->x, dz = p->pos.z - b->z;
                        float lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
                        float dx0 = oldx - b->x, dz0 = oldz - b->z;
                        float lx0 = dx0 * b->c + dz0 * b->s, lz0 = dx0 * b->s - dz0 * b->c;
                        bool embedded = fabsf(lx) < b->hx - 0.05f && fabsf(lz) < b->hz - 0.05f;
                        bool crossX = (lx0 > 0) != (lx > 0) && fabsf(lz) < b->hz && fabsf(lx0) < b->hx + 3 && oldy - g < b->hi - 1.3f;
                        bool crossZ = (lz0 > 0) != (lz > 0) && fabsf(lx) < b->hx && fabsf(lz0) < b->hz + 3 && oldy - g < b->hi - 1.3f;
                        if (embedded || crossX || crossZ) {
                            failed = true;
                            if (air && replays++ < 1) {                                       // replay this exact trial with the maths printed
                                Rider save = *p; *p = initR; dbgBox = b; printf("  --- replay of the first airborne failure ---\n");
                                for (int t2 = 0; t2 <= t; t2++) { if (t2 >= t - 3) printf("      tick %d: pos y-above-ground %.2f vel %.1f,%.1f,%.1f\n", t2, p->pos.y - terrainH(p->pos.x, p->pos.z), p->vel.x, p->vel.y, p->vel.z); stepRider(p, 0, initIn, SIM_DT); }
                                dbgBox = NULL; *p = save;
                            }
                            if (shown < 6) {
                                shown++;
                                printf("  FAIL: box kind %d (hx %.1f hz %.1f) speed %.0f air %d strafe %+.0f crouch %d jump %d  start (%.1f,%.1f) t=%d  %s\n", b->kind, b->hx, b->hz, speed, air,
                                       in.strafe, in.crouch, in.jump, px0, pz0, t, embedded ? "embedded" : crossX ? "crossed x" : "crossed z");
                                printf("        lx %.2f -> %.2f   lz %.2f -> %.2f   height above ground %.2f (box band %.1f..%.1f)  vel (%.1f, %.1f, %.1f)  grounded %d  yaw-of-box %.2f\n",
                                       lx0, lx, lz0, lz, feet, b->lo, b->hi, p->vel.x, p->vel.y, p->vel.z, p->grounded, atan2f(b->s, b->c));
                                if (shown <= 3) for (int q = (ntr > 6 ? ntr - 6 : 0); q < ntr; q++) { float *w = tr[q % 10]; float ax = w[0] - b->x, az = w[1] - b->z;
                                    printf("          tick -%d: lx %+.2f lz %+.2f  vlx %+.1f vlz %+.1f  h %.2f grounded %.0f\n", ntr - 1 - q, ax * b->c + az * b->s, ax * b->s - az * b->c,
                                           w[2] * b->c + w[3] * b->s, w[2] * b->s - w[3] * b->c, w[4], w[5]); }
                            }
                        }
                    }
                }
                int kd = B.kind == 2 ? 3 : (B.hx >= 5 ? 0 : (B.hz > 10 ? 1 : 2));     // 0 backstop, 1 straight tunnel wall, 2 curved tunnel wall, 3 post
                st[kd][bucket].runs++; if (failed) st[kd][bucket].fail++;
            }
        }
    }
    const char *kn[4] = {"backstop wall", "straight tunnel", "curved tunnel", "canopy post"};
    long total = 0, bad = 0;
    // ---- spires (cylinders)
    long sruns = 0, sfail = 0;
    for (int cell = 0; cell < 24; cell++) {
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(cell * KL + 100)); buildPillars(-(cell * KL + 100));
        for (int pi = 0; pi < npil; pi++) {
            Pillar P = pil[pi];
            for (int trial = 0; trial < 40; trial++) {
                float speed = 30 + 140 * (trial / 39.0f), ang = frand(0, 6.2832f), off = frand(-1.2f, 1.2f);
                Vector3 dir = V3(-cosf(ang), 0, -sinf(ang));                                  // heading at the spire, slightly off-centre
                Vector3 start = V3(P.x + cosf(ang) * 35 - dir.z * off, 0, P.z + sinf(ang) * 35 + dir.x * off);
                bool bad = false;
                for (int k = 0; k < npil; k++) if (k != pi && fabsf(start.x - pil[k].x) < 5 && fabsf(start.z - pil[k].z) < 5) bad = true;
                if (bad) continue;
                Rider *p = freshRider(0, V3(start.x, terrainH(start.x, start.z) + 0.02f, start.z), mul(dir, speed), 0, true);
                p->yaw = atan2f(dir.x, -dir.z);
                bool failed = false;
                for (int t = 0; t < 120 && !failed; t++) {
                    Vector3 before = p->pos;
                    stepRider(p, 0, (Input){1, 0, false, false, false}, SIM_DT);
                    float dxn = p->pos.x - P.x, dzn = p->pos.z - P.z, dxo = before.x - P.x, dzo = before.z - P.z;
                    bool inBand = p->pos.y < P.base + P.h - 1.0f && before.y < P.base + P.h - 1.0f && p->pos.y > P.base - 4;   // (flying over the top is fine)
                    if (inBand && (sqrtf(dxn * dxn + dzn * dzn) < P.r - 0.05f || (dxn * dxo + dzn * dzo < 0 && sqrtf(dxo * dxo + dzo * dzo) < P.r + 3 && fabsf(dxn * dzo - dzn * dxo) / (sqrtf(dxo * dxo + dzo * dzo) + 1e-3f) < P.r))) failed = true;
                    if (sqrtf(dxn * dxn + dzn * dzn) > 60 && t > 10) break;
                }
                sruns++; if (failed) { sfail++; if (sfail <= 6) printf("  spire FAIL speed %.0f off %.2f pillar r %.1f h %.1f base %.1f\n", speed, off, P.r, P.h, P.base); }
            }
        }
    }
    bad += sfail; total += sruns;
    printf("  rock spires      %ld/%ld failed\n", sfail, sruns);
    for (int k = 0; k < 4; k++) {
        printf("  %-16s", kn[k]);
        for (int b = 0; b < 5; b++) { printf("  %3.0f m/s: %2ld/%-4ld", buckets[b], st[k][b].fail, st[k][b].runs); total += st[k][b].runs; bad += st[k][b].fail; }
        printf("\n");
    }
    printf("  (columns: failures / runs)  total %ld failures of %ld runs -> %s   [%ld runs tunnelled into the terrain first and were not counted]\n", bad, total, bad == 0 ? "PASSED" : "FAILED", underground);
}

// Riders dropped onto every roof / wall top (and spire) at high fall and glide speeds must end up ON it, never inside or
// underneath it.
static void runTopsTest(void) {
    printf("landing-on-top stress test (roof tops, wall tops, spires)\n");
    SetRandomSeed(11); numBots = 1; focus = -1; headless = true;
    newMatch();
    long runs[2] = {0, 0}, fails[2] = {0, 0}; int shown = 0;
    for (int cell = 0; cell < 24; cell++) {
        nbox = 0; boxCellLo = 1 << 30;
        ensureObstacles(-(cell * KL + 100));
        for (int bi = 0; bi < nbox; bi++) {
            Box B = boxes[bi];
            if (B.kind == 2) continue;                                              // posts are tiny: covered by the wall test
            for (int trial = 0; trial < 30; trial++) {
                float lx = frand(-0.6f, 0.6f) * B.hx, lz = frand(-0.7f, 0.7f) * B.hz;
                float wx = B.x + lx * B.c + lz * B.s, wz = B.z + lx * B.s - lz * B.c;
                float top = terrainH(wx, wz) + boxTopOff(&B, lx);
                float fall = 10 + 120 * (trial / 29.0f), glide = frand(0, 70), ga = frand(0, 6.28f);
                Rider *p = freshRider(0, V3(wx, top + frand(3, 25), wz), V3(cosf(ga) * glide, -fall, sinf(ga) * glide), ga, false);
                bool failed = false;
                for (int t = 0; t < 150 && !failed; t++) {
                    stepRider(p, 0, (Input){0, 0, false, false, false}, SIM_DT);
                    for (int k = 0; k < nbox && !failed; k++) {
                        Box *b = &boxes[k]; if (b->kind == 2) continue;
                        float dx = p->pos.x - b->x, dz = p->pos.z - b->z;
                        float qx = dx * b->c + dz * b->s, qz = dx * b->s - dz * b->c;
                        if (fabsf(qx) > b->hx - 0.15f || fabsf(qz) > b->hz - 0.15f) continue;
                        float tp = terrainH(p->pos.x, p->pos.z) + boxTopOff(b, qx);
                        if (p->pos.y < tp - 1.5f && p->pos.y + 2.0f > terrainH(p->pos.x, p->pos.z) + b->lo + 0.05f) {
                            failed = true;
                            if (shown++ < 8) printf("  FAIL: kind %d (hx %.1f hz %.1f lo %.1f) fall %.0f m/s glide %.0f m/s -> feet %.2f m below its top (t=%d) at local (%.2f, %.2f) grounded %d vel (%.1f,%.1f,%.1f) landed-on-box-index %d (this=%d)\n", b->kind, b->hx, b->hz, b->lo, fall, glide, tp - p->pos.y, t, qx, qz, p->grounded, p->vel.x, p->vel.y, p->vel.z, bi, k);
                        }
                    }
                }
                runs[B.kind == 1]++; if (failed) fails[B.kind == 1]++;
            }
        }
    }
    printf("  wall tops: %ld/%ld failed   roof tops: %ld/%ld failed -> %s\n", fails[0], runs[0], fails[1], runs[1], (fails[0] + fails[1]) == 0 ? "PASSED" : "FAILED");
}

// ---------------------------------------------------------------- wire format (transport comes later)
// Explicit little-endian byte layout, bounds-checked on read: a server must survive garbage from the internet.
typedef struct { uint8_t *p; int n, cap; bool bad; } Buf;
static void w8(Buf *b, uint32_t v) { if (b->n + 1 > b->cap) { b->bad = true; return; } b->p[b->n++] = (uint8_t)v; }
static void w16(Buf *b, uint32_t v) { w8(b, v & 255); w8(b, v >> 8); }
static void w32(Buf *b, uint32_t v) { w16(b, v & 65535); w16(b, v >> 16); }
static void wf(Buf *b, float f) { uint32_t u; memcpy(&u, &f, 4); w32(b, u); }
static uint32_t r8(Buf *b) { if (b->n + 1 > b->cap) { b->bad = true; return 0; } return b->p[b->n++]; }
static uint32_t r16(Buf *b) { uint32_t lo = r8(b); return lo | (r8(b) << 8); }
static uint32_t r32(Buf *b) { uint32_t lo = r16(b); return lo | (r16(b) << 16); }
static float rf(Buf *b) { uint32_t u = r32(b); float f; memcpy(&f, &u, 4); if (!isfinite(f)) { b->bad = true; return 0; } return f; }

enum { BTN_BRAKE = 1, BTN_JUMP = 2, BTN_CROUCH = 4, BTN_FIRE = 8 };
// client -> server, every tick: 19 bytes
static void packCmd(Buf *b, uint32_t tick, const UserCmd *c) {
    w32(b, tick);
    w8(b, (uint32_t)(int8_t)lroundf(Clamp(c->in.fwd, -1, 1) * 127)); w8(b, (uint32_t)(int8_t)lroundf(Clamp(c->in.strafe, -1, 1) * 127));
    w8(b, (c->in.brake ? BTN_BRAKE : 0) | (c->in.jump ? BTN_JUMP : 0) | (c->in.crouch ? BTN_CROUCH : 0) | (c->fire ? BTN_FIRE : 0));
    wf(b, c->yaw); wf(b, c->pitch); wf(b, c->viewTick);
}
static bool unpackCmd(Buf *b, uint32_t *tick, UserCmd *c) {
    *tick = r32(b);
    c->in.fwd = (int8_t)r8(b) / 127.0f; c->in.strafe = (int8_t)r8(b) / 127.0f;
    uint32_t k = r8(b);
    c->in.brake = k & BTN_BRAKE; c->in.jump = k & BTN_JUMP; c->in.crouch = k & BTN_CROUCH; c->fire = k & BTN_FIRE;
    c->yaw = rf(b); c->pitch = rf(b); c->viewTick = rf(b);
    if (b->bad) return false;
    c->yaw = fmodf(c->yaw, 2 * PI);                          // finite but silly values (1e10 rad) are tamed, not trusted
    c->pitch = Clamp(c->pitch, -1.55f, 1.55f);
    c->viewTick = Clamp(c->viewTick, 0.0f, 4.0e9f);
    return true;
}
// server -> clients, ~20-30 times a second: 8 header bytes + 53 per rider (+4 for the per-client input ack added when sending)
static void packSnapshot(Buf *b, uint32_t tick) {
    w32(b, tick); w8(b, (uint32_t)NR); w8(b, over ? 1 : 0); w8(b, (uint32_t)(int8_t)winner); w8(b, 0);
    for (int i = 0; i < NR; i++) {
        const Rider *r = &R[i];
        wf(b, r->pos.x); wf(b, r->pos.y); wf(b, r->pos.z); wf(b, r->vel.x); wf(b, r->vel.y); wf(b, r->vel.z);
        wf(b, r->yaw); wf(b, r->pitch);
        w8(b, (r->alive ? 1 : 0) | (r->grounded ? 2 : 0) | (r->voted ? 4 : 0) | (r->isHum ? 8 : 0));
        w8(b, r->aimAt < 0 ? 255 : (uint32_t)r->aimAt);
        w16(b, (uint32_t)(int16_t)r->kills); w16(b, (uint32_t)(int16_t)r->deaths);
        wf(b, r->respawn); wf(b, r->cd); wf(b, r->jumpLock);
        w8(b, (uint32_t)roundf(Clamp(r->alone, 0, 1) * 255.0f));
        w8(b, (uint32_t)roundf(Clamp(r->bankT / BANK_CAP, 0, 1) * 255.0f));
        w8(b, (uint32_t)roundf(Clamp(r->bankOff / BANK_RESET, 0, 1) * 255.0f));
    }
}
static bool unpackSnapshot(Buf *b, uint32_t *tick, Rider *out, int *n, bool *isOver, int *win) {
    *tick = r32(b);
    int cnt = (int)r8(b);
    *isOver = r8(b) & 1; *win = (int8_t)r8(b); r8(b);
    if (cnt < 1 || cnt > MAXR) return false;
    for (int i = 0; i < cnt; i++) {
        Rider *r = &out[i];
        r->pos.x = rf(b); r->pos.y = rf(b); r->pos.z = rf(b);      // one at a time: C leaves argument order unspecified
        r->vel.x = rf(b); r->vel.y = rf(b); r->vel.z = rf(b);
        r->yaw = rf(b); r->pitch = rf(b);
        uint32_t f = r8(b); r->alive = f & 1; r->grounded = f & 2; r->voted = f & 4; r->isHum = f & 8;
        { uint32_t a = r8(b); r->aimAt = a < MAXR ? (int)a : -1; }
        r->kills = (int16_t)r16(b); r->deaths = (int16_t)r16(b);
        r->respawn = rf(b); r->cd = rf(b); r->jumpLock = rf(b);
        r->alone = r8(b) / 255.0f;
        r->bankT = r8(b) / 255.0f * BANK_CAP;
        r->bankOff = r8(b) / 255.0f * BANK_RESET;
    }
    *n = cnt;
    return !b->bad;
}
static void runNetTest(void) {
    printf("wire format round trip\n");
    SetRandomSeed(12345); numBots = 15; focus = -1; headless = autoplay = true;
    newMatch();
    for (int t = 0; t < 60 * 30; t++) simTick(SIM_DT);
    uint8_t mem[2048];
    Buf w = {mem, 0, sizeof mem, false};
    packSnapshot(&w, simTickNo);
    printf("  snapshot of %d riders: %d bytes (budget ~1200 to stay under one UDP packet)\n", NR, w.n);
    Rider copy[MAXR]; memset(copy, 0, sizeof copy);
    uint32_t tick; int n, win; bool ov;
    Buf rd = {mem, 0, w.n, false};
    bool ok = unpackSnapshot(&rd, &tick, copy, &n, &ov, &win);
    int bad = 0;
    for (int i = 0; i < NR; i++)
        if (memcmp(&copy[i].pos, &R[i].pos, sizeof(Vector3)) || memcmp(&copy[i].vel, &R[i].vel, sizeof(Vector3)) ||
            copy[i].alive != R[i].alive || copy[i].grounded != R[i].grounded || copy[i].kills != R[i].kills || copy[i].yaw != R[i].yaw || copy[i].alone != R[i].alone) bad++;
    printf("  snapshot: unpack %s, tick %u (expected %u), %d riders, %d mismatching -> %s\n", ok ? "ok" : "FAILED", tick, simTickNo, n, bad, (ok && !bad && n == NR && tick == simTickNo) ? "PASSED" : "FAILED");
    UserCmd c = {{1.0f, -0.5f, true, true, false}, 1.234f, -0.5f, true, 321.5f}, c2;
    Buf cw = {mem, 0, sizeof mem, false};
    packCmd(&cw, 4242, &c);
    Buf cr = {mem, 0, cw.n, false};
    bool ok2 = unpackCmd(&cr, &tick, &c2);
    bool same = ok2 && tick == 4242 && fabsf(c2.in.fwd - 1.0f) < 0.01f && fabsf(c2.in.strafe + 0.5f) < 0.01f && c2.in.brake && c2.in.jump && !c2.in.crouch && c2.fire && c2.yaw == c.yaw && c2.pitch == c.pitch && c2.viewTick == 321.5f;
    printf("  input command: %d bytes -> %s\n", cw.n, same ? "PASSED" : "FAILED");
    // hostile input: truncated packets and NaN must be rejected, never crash
    int rejected = 0;
    for (int len = 0; len < w.n; len += 37) { Buf t = {mem, 0, len, false}; Rider tmp[MAXR]; if (!unpackSnapshot(&t, &tick, tmp, &n, &ov, &win)) rejected++; }
    uint8_t nan[19]; memcpy(nan, mem, 0); Buf cn = {nan, 0, sizeof nan, false};
    packCmd(&cn, 1, &c); float qn = NAN; memcpy(nan + 7, &qn, 4);
    Buf cnr = {nan, 0, sizeof nan, false};
    bool nanRejected = !unpackCmd(&cnr, &tick, &c2);
    printf("  truncated snapshots rejected: %d, NaN yaw rejected: %s -> %s\n", rejected, nanRejected ? "yes" : "NO", (rejected > 0 && nanRejected) ? "PASSED" : "FAILED");
}

// ---------------------------------------------------------------- server and test client (ENet, UDP)
// Channel 0 = reliable (welcome), channel 1 = unreliable (inputs up, snapshots down).
// The server owns the simulation. A joining player takes over a bot slot; leaving hands it back to the bot AI.
#define PROTO_VERSION 11
#define DEFAULT_PORT  27960
#define SNAP_EVERY    3            // one snapshot per 3 ticks = 20 per second
enum { MSG_WELCOME = 1, MSG_CMD = 2, MSG_SNAP = 3, MSG_EVENT = 4, MSG_AUTH = 5, MSG_BOTS = 6, MSG_RULES = 7, MSG_NAME = 8, MSG_NAMES = 9, MSG_VOTE = 10, MSG_MUSIC_INFO = 11, MSG_MUSIC_GET = 12, MSG_MUSIC_DATA = 13, MSG_MUSIC_NOW = 14 };   // music (server -> client, on channel 2): INFO = n, then n x u32 file size. GET (client -> server) = track u8, offset u32. DATA = track u8, offset u32, up to 16 KB of the .flac file. NOW (server -> client) = current track u8, next track u8, position ms u32, track length ms u32: the server runs one shared playlist clock and every client follows it. Old clients/servers never send or understand these.
enum { RM_CHUNK = 16384 };
#define MUSIC_CHANNEL 2   // MSG_VOTE: client -> server, no body: "R" online toggles your vote to restart the match   // MSG_NAME: client -> server, the name it wants. MSG_NAMES: server -> all, NR x (NAME_MAX+1) bytes   // MSG_BOTS: 1 byte, both ways: a client asks for N bots; the server tells everyone the count
// Why the server dropped you (travels in the ENet disconnect data)
enum { KICK_VERSION = 1, KICK_FULL = 2, KICK_TOO_MANY = 3, KICK_PASSWORD = 4, KICK_IDLE = 5, KICK_FLOOD = 6 };
static const char *dcText(unsigned why) {
    switch (why) {
        case KICK_VERSION: return "Game version mismatch: you need the latest build";
        case KICK_FULL: return "The server is full";
        case KICK_TOO_MANY: return "Too many connections from your address";
        case KICK_PASSWORD: return "Wrong or missing password";
        case KICK_IDLE: return "Dropped for being idle";
        case KICK_FLOOD: return "Dropped for sending too much data";
        default: return "The server refused the connection";
    }
}

static volatile sig_atomic_t stopRequested = 0;
static void onSignal(int sig) { (void)sig; stopRequested = 1; }

static void sendMsg(ENetPeer *p, uint8_t type, const uint8_t *body, int n, bool reliable) {
    uint8_t tmp[1500];
    if (n + 1 > (int)sizeof tmp) return;
    tmp[0] = type; if (n) memcpy(tmp + 1, body, n);
    ENetPacket *pk = enet_packet_create(tmp, n + 1, reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    if (pk) enet_peer_send(p, reliable ? 0 : 1, pk);
}

// ---- network music --------------------------------------------------------------------------------------------------------
// Only the server needs the .flac files. A client with no music of its own downloads the server's tracks over the game connection
// (channel 2, pulled in 16 KB chunks at ~2.4 Mbit/s so it never hogs the line), keeps the current and the next track in memory,
// and feeds the same decoder / ring buffer / playlist as local files. Nothing is written to disk. Nothing is sent unless asked for.
typedef struct { uint8_t *data; uint32_t size, have, pos, reqOff; int track; double lastProgress; } RBuf;
static RBuf rbCur, rbNxt;
static uint32_t rmSize[MAXTRACKS]; static uint64_t rmHash[MAXTRACKS];
static bool rmHaveHash = false;
static int rmN = 0;
// Disk cache: finished downloads are kept in music-cache/ (next to your settings) under a name made from the server's content hash,
// so the same track is never downloaded twice - not in the next match, not the next day, not from another server that has the same file.
#define CACHE_DIR "music-cache"
#define CACHE_MAX_BYTES (1500ull << 20)
static uint64_t fnv64(const uint8_t *p, size_t n, uint64_t h) { for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static const char *rmCachePath(int track) { return TextFormat(CACHE_DIR "/%016llx-%u.flac", (unsigned long long)rmHash[track], rmSize[track]); }
static void mkdirOne(const char *p) {
#ifdef _WIN32
    (void)p;                                                     // (raylib's MakeDirectory below)
#endif
#if defined(RAYLIB_VERSION_MAJOR) && (RAYLIB_VERSION_MAJOR > 5 || (RAYLIB_VERSION_MAJOR == 5 && RAYLIB_VERSION_MINOR >= 5))
    MakeDirectory(p);
#elif !defined(_WIN32)
    mkdir(p, 0755);
#endif
}
static unsigned long long cacheBytes(void) {
    unsigned long long t = 0; FilePathList fl = LoadDirectoryFiles(CACHE_DIR);
    for (unsigned i = 0; i < fl.count; i++) t += (unsigned long long)GetFileLength(fl.paths[i]);
    UnloadDirectoryFiles(fl); return t;
}
static bool rbLoadFromCache(void *dst, int track) {              // true if the cached copy exists, has the right size and hash
    if (!rmHaveHash) return false;
    const char *path = rmCachePath(track);
    if (!FileExists(path) || (uint32_t)GetFileLength(path) != rmSize[track]) return false;
    FILE *f = fopen(path, "rb"); if (!f) return false;
    bool ok = fread(dst, 1, rmSize[track], f) == rmSize[track]; fclose(f);
    return ok && fnv64((const uint8_t *)dst, rmSize[track], 14695981039346656037ull) == rmHash[track];
}
static void rbStoreToCache(const RBuf *b) {
    if (!rmHaveHash || FileExists(rmCachePath(b->track))) return;
    if (fnv64(b->data, b->size, 14695981039346656037ull) != rmHash[b->track]) return;     // not what the server advertised: don't keep it
    if (cacheBytes() + b->size > CACHE_MAX_BYTES) return;                                  // (the cache never grows past 1.5 GB)
    mkdirOne(CACHE_DIR);
    const char *final = rmCachePath(b->track), *tmp = TextFormat("%s.part", final);
    FILE *f = fopen(tmp, "wb"); if (!f) return;
    bool ok = fwrite(b->data, 1, b->size, f) == b->size; ok = fclose(f) == 0 && ok;
    if (ok) rename(tmp, final); else remove(tmp);
}
static double rmAllow = 0.0, rmLastT = 0.0;
// ---- synced music: the server runs ONE playlist clock (track, position) and every client plays exactly that, so all players hear the same
// song at the same moment. A client uses its own copy of a track when it has an identical file (matched by size + content hash), else the
// cache, else downloads it. Without a server clock (old server, --no-music) clients just shuffle their own files as before.
static double nowS(void) { return (double)enet_time_get() / 1000.0; }
static bool rmPending = false, syncGotNow = false, syncResync = false, syncCheck = false; static double rmInfoT = 0, syncRetryAt = 0;
static int syncCur = -1, syncNext = -1, syncPrev = -1, headTrack = -1; static uint32_t syncDurMs = 0; static double syncT0 = 0;
static char locPath[MAXTRACKS][512]; static int locN = 0; static uint32_t locSz[MAXTRACKS]; static uint64_t locHash[MAXTRACKS]; static bool locHashed[MAXTRACKS];
static bool rbLoadLocal(void *dst, int track) {                  // an identical file among the player's own .flac files?
    for (int i = 0; i < locN; i++) {
        if (!locSz[i]) locSz[i] = (uint32_t)GetFileLength(locPath[i]);
        if (locSz[i] != rmSize[track] || (locHashed[i] && locHash[i] != rmHash[track])) continue;
        FILE *f = fopen(locPath[i], "rb"); if (!f) continue;
        bool ok = fread(dst, 1, rmSize[track], f) == rmSize[track]; fclose(f);
        if (!ok) continue;
        locHash[i] = fnv64((const uint8_t *)dst, rmSize[track], 14695981039346656037ull); locHashed[i] = true;
        if (locHash[i] == rmHash[track]) return true;
    }
    return false;
}
static void rbFree(RBuf *b) { free(b->data); memset(b, 0, sizeof *b); b->track = -1; }
static bool rbInit(RBuf *b, int track) {
    rbFree(b);
    if (track < 0 || track >= rmN || rmSize[track] < 1024) return false;
    b->data = (uint8_t *)malloc(rmSize[track]); if (!b->data) return false;
    b->size = rmSize[track]; b->track = track; b->lastProgress = GetTime();
    if (rmHaveHash && locN > 0 && rbLoadLocal(b->data, track)) { b->have = b->size; TraceLog(LOG_INFO, "MUSIC: server track %d is identical to one of your own files (no download)", track + 1); }
    else if (rbLoadFromCache(b->data, track)) { b->have = b->size; TraceLog(LOG_INFO, "MUSIC: server track %d from the local cache (no download)", track + 1); }
    else if (syncOn) TraceLog(LOG_INFO, "MUSIC: server track %d: no identical local copy, downloading it", track + 1);
    return true;
}
static size_t rbRead(void *u, void *out, size_t n) { RBuf *b = (RBuf *)u; size_t avail = b->pos < b->have ? b->have - b->pos : 0, k = n < avail ? n : avail; memcpy(out, b->data + b->pos, k); b->pos += (uint32_t)k; return k; }
static drflac_bool32 rbSeek(void *u, int off, drflac_seek_origin origin) {
    RBuf *b = (RBuf *)u; if (origin == DRFLAC_SEEK_END) return DRFLAC_FALSE;
    long long p = origin == DRFLAC_SEEK_SET ? off : (long long)b->pos + off;
    if (p < 0 || p > (long long)b->size) return DRFLAC_FALSE;
    b->pos = (uint32_t)p; return DRFLAC_TRUE;
}
static drflac_bool32 rbTell(void *u, drflac_int64 *cur) { *cur = ((RBuf *)u)->pos; return DRFLAC_TRUE; }
#define RM_START_BYTES (400 * 1024)                              // the header (with the cover art, ~100 KB) must have arrived before the decoder opens
#define RM_SAFE_BYTES (256 * 1024)                               // the decoder never reads closer than this to the end of what has arrived
static bool rbReadyToOpen(const RBuf *b) { return b->data && (b->have >= b->size || b->have >= RM_START_BYTES); }
static bool musicRemoteSafe(void) { return rbCur.data && (rbCur.have >= rbCur.size || rbCur.have >= rbCur.pos + RM_SAFE_BYTES); }
static int rmTakeNext(void) {                                    // the next track of the shuffle (a new round starts when it runs out)
    if (orderPos >= nTracks) musicShuffle();
    return trackOrder[orderPos++];
}
static bool rmOpenCur(void) {                                    // open the decoder on rbCur
    drflac *f = drflac_open(rbRead, rbSeek, rbTell, &rbCur, NULL);
    if (!f || f->channels < 1 || f->channels > 8) { if (f) drflac_close(f); return false; }
    if (mFlac) drflac_close(mFlac);
    mFlac = f; lastTrack = rbCur.track; headTrack = rbCur.track; headPos = 0;
    if (!mStreamOk || mRate != f->sampleRate) mNextRate = f->sampleRate;
    return true;
}
static int syncWantedNext(int t) { return t == syncCur ? syncNext : t == syncPrev ? syncCur : -1; }   // which track follows t in the server's playlist (as far as we know)
static bool musicRemoteNext(void) {
    if (syncOn) { int w = syncWantedNext(rbCur.track); if (w < 0 || rbNxt.track != w) return false; }
    if (!rbReadyToOpen(&rbNxt)) return false;                    // still downloading: the ring plays out, then silence until it arrives
    drflac *old = mFlac; mFlac = NULL;
    if (old) drflac_close(old);
    rbFree(&rbCur); rbCur = rbNxt; memset(&rbNxt, 0, sizeof rbNxt); rbNxt.track = -1;
    if (!rmOpenCur()) { rbFree(&rbCur); return false; }          // (a broken file: the tick picks another)
    TraceLog(LOG_INFO, "MUSIC: next track (server track %d)", lastTrack + 1);
    return true;
}
static void rmRequest(ENetPeer *peer, RBuf *b) {
    uint8_t m[6] = {MSG_MUSIC_GET, (uint8_t)b->track, (uint8_t)b->reqOff, (uint8_t)(b->reqOff >> 8), (uint8_t)(b->reqOff >> 16), (uint8_t)(b->reqOff >> 24)};
    ENetPacket *pk = enet_packet_create(m, sizeof m, ENET_PACKET_FLAG_RELIABLE);
    if (pk) enet_peer_send(peer, MUSIC_CHANNEL, pk);
}
static ENetPeer *rmPeer = NULL;                                  // set while connected to a server that offers music
static void rmPump(RBuf *b) {
    if (!b->data || b->have >= b->size) return;
    double now = GetTime();
    if (b->reqOff > b->have && now - b->lastProgress > 0.7) { b->reqOff = b->have; b->lastProgress = now; }      // a chunk was dropped (server busy): ask again
    while (b->reqOff < b->size && b->reqOff - b->have < 6u * RM_CHUNK && rmAllow >= RM_CHUNK) {
        rmRequest(rmPeer, b); rmAllow -= RM_CHUNK; b->reqOff += RM_CHUNK;
    }
}
static void syncStop(void) {                                     // drop the decoder and the stream (the downloaded data stays); the next tick re-joins at the server's position
    if (mFlac) { drflac_close(mFlac); mFlac = NULL; }
    if (mStreamOk) { SetAudioStreamCallback(mStream, NULL); StopAudioStream(mStream); UnloadAudioStream(mStream); mStreamOk = false; }
    atomic_store(&mWr, 0); atomic_store(&mRd, 0); mNextRate = 0; headTrack = -1; headPos = 0; mVolSet = -1.0f; syncDebt = 0;
}
static double syncServerPos(void) { return nowS() - syncT0; }    // seconds into the server's current track
static void syncOpenTick(void) {                                 // (re)join the server's playlist: open its current track and seek to where the server is now
    if (mFlac || !syncGotNow || mPaused || nowS() < syncRetryAt) return;
    if (mStreamOk) syncStop();
    if (!rbCur.data || rbCur.track != syncCur) {
        if (rbNxt.data && rbNxt.track == syncCur) { rbFree(&rbCur); rbCur = rbNxt; memset(&rbNxt, 0, sizeof rbNxt); rbNxt.track = -1; }
        else if (!rbInit(&rbCur, syncCur)) { syncRetryAt = nowS() + 1.0; return; }
    }
    double dur = syncDurMs / 1000.0, pos = syncServerPos() + 0.03;
    if (dur > 4 && pos > dur - 2.0) return;                      // the server is about to change track: the next message takes over
    if (rbCur.have < rbCur.size) {                               // still downloading: wait until the part we need to seek into has arrived
        double need = RM_START_BYTES + 1.15 * fmin(1.0, (pos + 5.0) / fmax(dur, 1.0)) * rbCur.size + RM_SAFE_BYTES;
        if (rbCur.have < (need < rbCur.size ? need : rbCur.size)) return;
    }
    rbCur.pos = 0;
    if (!rmOpenCur()) { rbFree(&rbCur); syncRetryAt = nowS() + 1.0; return; }
    long long frame = pos > 0.3 ? (long long)(pos * mFlac->sampleRate) : 0;
    if (frame > 0 && !drflac_seek_to_pcm_frame(mFlac, (drflac_uint64)frame)) { drflac_close(mFlac); mFlac = NULL; syncRetryAt = nowS() + 1.0; return; }
    headTrack = rbCur.track; headPos = frame;
    unsigned r = mNextRate; mNextRate = 0;
    atomic_store(&mWr, 0); atomic_store(&mRd, 0);
    musicOn = true; musicFill(40); musicStartStream(r); musicOn = mStreamOk;
    TraceLog(LOG_INFO, "MUSIC: joined the server's playlist: track %d at %.1f s", syncCur + 1, (double)frame / mFlac->sampleRate);
}
static void syncCorrect(void) {                                  // after each server message: is the decode head where the server's clock says it should be?
    syncCheck = false;
    if (!syncOn || !syncGotNow || !mFlac || !mStreamOk || mRate == 0 || headTrack < 0) return;
    if (headTrack != syncCur && headTrack != syncNext && headTrack != syncPrev) { syncResync = true; return; }
    if (headTrack != syncCur) return;                            // finishing the previous track / already into the next one: the server's clock will catch up
    double dur = syncDurMs / 1000.0, buffered = (double)(atomic_load(&mWr) - atomic_load(&mRd)) / mRate;
    double err = syncServerPos() + buffered - (double)headPos / mRate + (double)syncDebt / mRate;
    if (dur > 10) { if (err > dur / 2) err -= dur; else if (err < -dur / 2) err += dur; }      // (a one-track playlist wraps around)
    if (getenv("SLOPE_MUSICDBG")) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); fprintf(stderr, "MUSICDBG wall=%.3f track=%d playing=%.3f err_ms=%+.0f\n", ts.tv_sec + ts.tv_nsec / 1e9, syncCur + 1, (double)headPos / mRate - buffered, err * 1000); }
    if (fabs(err) < 0.08) return;
    if (fabs(err) > 2.5) { TraceLog(LOG_INFO, "MUSIC: %.1f s out of step with the server: re-joining", err); syncResync = true; return; }
    if (err > 0) {                                               // behind: skip ahead (the correction reaches your ears when the buffered audio has played)
        static float skipBuf[MUS_CHUNK * 8]; long long left = (long long)(err * mRate);
        while (left > 0 && musicRemoteSafe()) { int k = (int)(left < MUS_CHUNK ? left : MUS_CHUNK); int g = (int)drflac_read_pcm_frames_f32(mFlac, (drflac_uint64)k, skipBuf); if (g <= 0) break; left -= g; headPos += g; }
    } else syncDebt += (long long)(-err * mRate);                // ahead: a moment of silence
}
static void startUnsyncedRemote(void) {                          // old servers: the downloaded tracks are shuffled locally (no shared clock)
    rmPending = false; nTracks = rmN;
    mRng = (unsigned)time(NULL) * 2654435761u ^ (unsigned)(GetTime() * 1e6) ^ 0x9e3779b9u; if (!mRng) mRng = 1;
    for (int i = 0; i < 8; i++) mRand();
    if (!mRing) mRing = (float *)calloc((size_t)MUS_RING * 2, sizeof(float));
    if (!mRing) { rmN = nTracks = 0; return; }
    atomic_store(&mWr, 0); atomic_store(&mRd, 0); mNextRate = 0; lastTrack = -1; musicShuffle();
    mRemote = true; rmAllow = 4.0 * RM_CHUNK; rmLastT = 0;
}
static void enterSync(void) {                                    // the server has a shared clock: stop our own shuffle and follow it
    rmPending = false; locN = 0;
    if (nTracks > 0 && !mRemote) { for (int i = 0; i < nTracks; i++) { snprintf(locPath[i], sizeof locPath[0], "%.511s", trackPath[i]); locSz[i] = 0; locHashed[i] = false; } locN = nTracks; }
    musicClose();                                                // our own playlist (if any) is put away; it comes back when you leave the server
    nTracks = rmN; mPaused = true;
    mRing = (float *)calloc((size_t)MUS_RING * 2, sizeof(float));
    if (!mRing) { rmN = nTracks = 0; return; }
    atomic_store(&mWr, 0); atomic_store(&mRd, 0); mNextRate = 0; lastTrack = -1; mVolSet = -1.0f;
    mRemote = true; syncOn = true; musicOn = true; rmAllow = 4.0 * RM_CHUNK; rmLastT = 0; syncRetryAt = 0;
    TraceLog(LOG_INFO, "MUSIC: the server runs a shared playlist (%d tracks, %s)", rmN, locN ? "using your identical local files where you have them" : "downloading what you don't have");
}
static void musicRemoteTick(void) {                              // main thread, every frame while connected
    if (rmPending && nTracks == 0 && nowS() - rmInfoT > 2.0) startUnsyncedRemote();      // an older server without the shared clock
    if (!mRemote || !rmPeer || rmN <= 0) return;
    double now = GetTime(); float dt = rmLastT > 0 ? (float)(now - rmLastT) : 0.0f; rmLastT = now; if (dt > 0.25f) dt = 0.25f;
    rmAllow += dt * 300000.0; if (rmAllow > 4.0 * RM_CHUNK) rmAllow = 4.0 * RM_CHUNK;                      // ~2.4 Mbit/s
    if (syncOn) {
        if (syncResync) { syncResync = false; syncStop(); }
        if (syncCheck) syncCorrect();
        if (!mPaused) {
            syncOpenTick();
            rmPump(&rbCur);
            int w = mFlac ? syncWantedNext(rbCur.track) : -1;
            if (w >= 0 && rbCur.data && rbCur.have >= rbCur.size && (!rbNxt.data || rbNxt.track != w)) rbInit(&rbNxt, w);   // prefetch the track the server plays next
            rmPump(&rbNxt);
        }
        return;
    }
    if (!rbCur.data && !mFlac) { if (!rbInit(&rbCur, rmTakeNext())) return; }
    rmPump(&rbCur);
    if (rbCur.data && rbCur.have >= rbCur.size && !rbNxt.data && mFlac && rbCur.pos > rbCur.size / 3) rbInit(&rbNxt, rmTakeNext());   // prefetch the next track once a third of this one has played (the download takes ~45% of a track's length)
    rmPump(&rbNxt);
    if (!mFlac && rbReadyToOpen(&rbCur) && rbCur.pos == 0) {     // first track (or a replacement): open it and start the stream
        if (!rmOpenCur()) { rbFree(&rbCur); return; }
        unsigned r = mNextRate; mNextRate = 0;
        musicOn = true; musicFill(40); mPaused = true; mGain = 0.0f; musicStartStream(r); musicOn = mStreamOk;
        if (musicOn) TraceLog(LOG_INFO, "MUSIC: streaming from the server, %d tracks, starting with track %d", rmN, lastTrack + 1);
    }
}
static void musicRemoteOnInfo(const uint8_t *d, int len) {
    if (mRemote || rmPending || len < 1) return;
    if (!audioOK || (autoplay && !getenv("SLOPE_MUSIC"))) return;
    int n = d[0]; if (n < 1 || n > MAXTRACKS) return;
    int stride = len == 1 + 12 * n ? 12 : len == 1 + 4 * n ? 4 : 0;                // 12: size + content hash (cacheable); 4: size only (older server)
    if (!stride || (nTracks > 0 && stride != 12)) return;        // (own music + an old server: keep our own shuffle)
    rmHaveHash = stride == 12;
    for (int i = 0; i < n; i++) {
        const uint8_t *q = d + 1 + i * stride;
        uint32_t sz = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24; if (sz > 160u * 1024 * 1024) sz = 0; rmSize[i] = sz;
        rmHash[i] = 0; if (stride == 12) for (int k = 0; k < 8; k++) rmHash[i] |= (uint64_t)q[4 + k] << (8 * k);
    }
    rmN = n; rbFree(&rbCur); rbFree(&rbNxt); syncGotNow = false; syncPrev = -1; syncCur = syncNext = -1;
    if (stride == 12) { rmPending = true; rmInfoT = nowS(); return; }          // the server's clock message follows right behind
    startUnsyncedRemote();
}
static void musicRemoteOnNow(const uint8_t *d, int len, ENetPeer *peer) {
    if (len < 10 || (!rmPending && !syncOn)) return;
    int cur = d[0], nxt = d[1]; uint32_t pos = (uint32_t)d[2] | (uint32_t)d[3] << 8 | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 24, dur = (uint32_t)d[6] | (uint32_t)d[7] << 8 | (uint32_t)d[8] << 16 | (uint32_t)d[9] << 24;
    if (cur >= rmN || nxt >= rmN || dur < 1000) return;
    double rtt = peer ? peer->roundTripTime / 1000.0 : 0.0, t0 = nowS() - (pos / 1000.0 + rtt * 0.5);
    if (!syncGotNow) syncT0 = t0;
    else if (cur != syncCur) { syncPrev = syncCur; syncT0 = t0; }
    else syncT0 = fabs(t0 - syncT0) < 0.25 ? syncT0 * 0.7 + t0 * 0.3 : t0;       // (smoothed: a message that was held up in the queue must not jerk the music)
    syncCur = cur; syncNext = nxt; syncDurMs = dur; syncGotNow = true; syncCheck = true;
    if (rmPending) enterSync();
}
static void musicRemoteOnData(const uint8_t *d, int len) {
    if (!mRemote || len < 6) return;
    int t = d[0]; uint32_t off = (uint32_t)d[1] | (uint32_t)d[2] << 8 | (uint32_t)d[3] << 16 | (uint32_t)d[4] << 24; int n = len - 5;
    RBuf *b = rbCur.data && rbCur.track == t ? &rbCur : rbNxt.data && rbNxt.track == t ? &rbNxt : NULL;
    if (!b || off != b->have || (uint64_t)off + (uint64_t)n > b->size) return;                              // (replies arrive in order; anything else is stale)
    memcpy(b->data + off, d + 5, (size_t)n); b->have += (uint32_t)n; b->lastProgress = GetTime();
    if (b->have == b->size) rbStoreToCache(b);                   // finished: keep it for next time
}
static void musicRemoteStop(void) {                              // disconnected: forget the server's music (and free its memory)
    rmPending = false; rmN = 0;
    if (!mRemote) return;
    bool hadOwn = locN > 0;
    syncOn = false; syncGotNow = false; syncResync = syncCheck = false; syncCur = syncNext = syncPrev = -1; headTrack = -1;
    musicClose();                                                // (clears mRemote, frees the ring, stops the stream)
    rbFree(&rbCur); rbFree(&rbNxt); nTracks = 0; rmPeer = NULL; mFlac = NULL; locN = 0;
    if (hadOwn) { mPaused = true; musicInit(); }                 // back to your own shuffle
}
static bool noMusicSrv = false;
static int musicKbps = 12000, musicPeerKbps = 3200;               // server-wide and per-player ceilings for music traffic (--music-kbps N)
static int srvN = 0; static uint32_t srvSize[MAXTRACKS]; static uint64_t srvHash[MAXTRACKS]; static unsigned long long peerMusicBytes[MAXR];
static double srvTok = 0, peerTok[MAXR]; static enet_uint32 srvTokT = 0, peerTokT[MAXR];
static void serveMusic(ENetPeer *peer, int slot, const uint8_t *d) {   // a client asked for one 16 KB piece of a track
    int t = d[1]; uint32_t off = (uint32_t)d[2] | (uint32_t)d[3] << 8 | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 24;
    if (t >= srvN || off >= srvSize[t] || slot < 0 || slot >= MAXR) return;
    enet_uint32 now = enet_time_get();
    srvTok = fmin(8.0 * RM_CHUNK, srvTok + (double)(now - srvTokT) * musicKbps * 0.125); srvTokT = now;
    peerTok[slot] = fmin(4.0 * RM_CHUNK, peerTok[slot] + (double)(now - peerTokT[slot]) * musicPeerKbps * 0.125); peerTokT[slot] = now;
    uint32_t n = srvSize[t] - off; if (n > RM_CHUNK) n = RM_CHUNK;
    if (srvTok < n || peerTok[slot] < n) return;                       // over the cap: dropped, the client asks again later
    FILE *f = fopen(trackPath[t], "rb"); if (!f) return;
    static uint8_t buf[6 + RM_CHUNK];
    size_t got = 0;
    if (fseek(f, (long)off, SEEK_SET) == 0) got = fread(buf + 6, 1, n, f);
    fclose(f);
    if (got == 0) return;
    buf[0] = MSG_MUSIC_DATA; buf[1] = (uint8_t)t; buf[2] = (uint8_t)off; buf[3] = (uint8_t)(off >> 8); buf[4] = (uint8_t)(off >> 16); buf[5] = (uint8_t)(off >> 24);
    ENetPacket *pk = enet_packet_create(buf, got + 6, ENET_PACKET_FLAG_RELIABLE);
    if (pk) { enet_peer_send(peer, MUSIC_CHANNEL, pk); srvTok -= (double)got; peerTok[slot] -= (double)got; peerMusicBytes[slot] += got; }
}

static ENetPeer *slotPeer[MAXR];
// The server's shared playlist clock: one track at a time, in a shuffled order; every player is told (track, next track, position) and follows it.
static uint32_t srvDurMs[MAXTRACKS]; static int srvCur = -1, srvNxt = -1, srvLastPick = -1; static enet_uint32 srvT0 = 0, srvNowAt = 0; static bool peerMusic[MAXR];
static uint32_t flacDurMs(const char *path) {                    // from the FLAC STREAMINFO block: total samples / sample rate (0 if it isn't a readable .flac)
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    uint8_t h[42]; size_t k = fread(h, 1, sizeof h, f); fclose(f);
    if (k < 42 || memcmp(h, "fLaC", 4) != 0 || (h[4] & 0x7f) != 0) return 0;
    const uint8_t *b = h + 8;                                    // STREAMINFO: 20 bits sample rate at byte 10, 36 bits total samples from bit 4 of byte 13
    uint64_t rate = ((uint64_t)b[10] << 12) | ((uint64_t)b[11] << 4) | (b[12] >> 4);
    uint64_t total = ((uint64_t)(b[13] & 0x0f) << 32) | ((uint64_t)b[14] << 24) | ((uint64_t)b[15] << 16) | ((uint64_t)b[16] << 8) | b[17];
    if (rate < 8000 || total == 0) return 0;
    return (uint32_t)(total * 1000 / rate);
}
static int srvPick(void) {                                       // next track of the shuffle; a new round never starts with the track that just played
    if (orderPos >= nTracks) { lastTrack = srvLastPick; musicShuffle(); }
    return srvLastPick = trackOrder[orderPos++];
}
static void srvSendNow(ENetPeer *p) {
    uint8_t b[10]; uint32_t pos = enet_time_get() - srvT0, dur = srvDurMs[srvCur];
    b[0] = (uint8_t)srvCur; b[1] = (uint8_t)srvNxt;
    for (int k = 0; k < 4; k++) { b[2 + k] = (uint8_t)(pos >> (8 * k)); b[6 + k] = (uint8_t)(dur >> (8 * k)); }
    sendMsg(p, MSG_MUSIC_NOW, b, 10, true);
}
static void srvMusicTick(void) {                                 // advance the clock (gapless: a track starts exactly when the last one ends) and tell everyone on a change, plus every 5 s
    if (srvN <= 0 || srvCur < 0) return;
    enet_uint32 now = enet_time_get(); bool changed = false;
    while (now - srvT0 >= srvDurMs[srvCur]) { srvT0 += srvDurMs[srvCur]; srvCur = srvNxt; srvNxt = srvPick(); changed = true; }
    if (changed) logLine("music: now playing track %d of %d (%u s)", srvCur + 1, srvN, srvDurMs[srvCur] / 1000);
    if (changed || now - srvNowAt > 5000) { srvNowAt = now; for (int i = 0; i < NR; i++) if (human[i] && slotPeer[i] && peerMusic[i]) srvSendNow(slotPeer[i]); }
}

#include "packaging/icon_data.h"                                 // the window icon (PNG data)
#include "updater.h"                                            // UPDATER: in-game self-update for release builds (see updater.h)
#include "lan.h"                                                // LAN party: servers started with --lan announce themselves, the Multiplayer screen finds them
static bool lanMode = false;

// ---- server hardening ----
static char serverPassword[48] = "";          // empty = open server
static int maxPerIp = 3;                      // simultaneous connections from one address (a household behind one NAT shares it)
static enet_uint32 nameAt[MAXR], voteAt[MAXR];
static uint32_t lastCmdTick[MAXR]; static enet_uint32 lastCmdAt[MAXR], pktWin[MAXR]; static int pktCount[MAXR];
static enet_uint32 pendingSince[MAXR];
static struct { enet_uint32 host, until; } bans[8];

static void logLine(const char *fmt, ...) {   // timestamped, flushed (so `tail -f` on a log file works)
    char ts[32]; time_t t = time(NULL); struct tm tmv; localtime_r(&t, &tmv); strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
    printf("[%s] ", ts);
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
}
static const char *peerIp(const ENetPeer *p) {
    static char buf[4][48]; static int n; char *b = buf[n++ & 3];
    if (enet_address_get_host_ip(&p->address, b, 48) != 0) snprintf(b, 48, "?");
    return b;
}
static bool ipBanned(enet_uint32 host) { enet_uint32 now = enet_time_get(); for (int i = 0; i < 8; i++) if (bans[i].host == host && (int32_t)(bans[i].until - now) > 0) return true; return false; }
static void banIp(enet_uint32 host, enet_uint32 ms) {
    enet_uint32 now = enet_time_get(); int pick = 0;
    for (int i = 0; i < 8; i++) { if (bans[i].host == host) { pick = i; break; } if ((int32_t)(bans[i].until - now) <= 0) pick = i; }
    bans[pick].host = host; bans[pick].until = now + ms;
}
static void broadcastNames(void) {
    uint8_t body[MAXR * (NAME_MAX + 1)]; int n = 0;
    for (int s2 = 0; s2 < NR; s2++) { memset(body + n, 0, NAME_MAX + 1); memcpy(body + n, nameTab[s2], strlen(nameTab[s2])); n += NAME_MAX + 1; }
    for (int k = 0; k < NR; k++) if (human[k] && slotPeer[k]) sendMsg(slotPeer[k], MSG_NAMES, body, n, true);
}
static void freeName(int slot) { nameTab[slot][0] = 0; R[slot].name = defName(slot); R[slot].voted = false; }
static void admitPeer(ENetPeer *peer) {
    int slot = -1;
    for (int i = 0; i < NR && slot < 0; i++) if (!human[i]) slot = i;
    if (slot < 0) { logLine("%s refused: server full", peerIp(peer)); peer->data = NULL; enet_peer_disconnect_now(peer, KICK_FULL); return; }
    enet_peer_timeout(peer, 32, 3000, 6000);
    enet_peer_throttle_configure(peer, 5000, 2, 0);                         // never throttle (drop) snapshots because the line is busy with music: game packets are tiny
    enet_uint32 now = enet_time_get();
    human[slot] = true; peer->data = (void *)(intptr_t)(slot + 1); slotPeer[slot] = peer;
    memset(&cmds[slot], 0, sizeof(UserCmd)); lastCmdTick[slot] = 0; lastCmdAt[slot] = now; pktWin[slot] = now; pktCount[slot] = 0;
    R[slot].kills = R[slot].deaths = R[slot].streak = 0;
    spawnRider(slot, arenaZ(slot));
    uint8_t body[3] = {(uint8_t)slot, (uint8_t)NR, PROTO_VERSION};
    sendMsg(peer, MSG_WELCOME, body, 3, true);
    { uint8_t bb = (uint8_t)Clamp((float)botTarget, 0, (float)(NR - 1)); sendMsg(peer, MSG_BOTS, &bb, 1, true); }
    if (srvN > 0 && peer->channelCount > MUSIC_CHANNEL) {                  // the track list (sizes); the client pulls the data itself
        uint8_t mi[1 + 12 * MAXTRACKS]; mi[0] = (uint8_t)srvN;
        for (int i = 0; i < srvN; i++) { uint8_t *q = mi + 1 + i * 12; for (int k = 0; k < 4; k++) q[k] = (uint8_t)(srvSize[i] >> (8 * k)); for (int k = 0; k < 8; k++) q[4 + k] = (uint8_t)(srvHash[i] >> (8 * k)); }
        peerMusicBytes[slot] = 0;
        sendMsg(peer, MSG_MUSIC_INFO, mi, 1 + 12 * srvN, true); peerTok[slot] = 4.0 * RM_CHUNK; peerTokT[slot] = enet_time_get();
        peerMusic[slot] = true; srvSendNow(peer);                          // and where the shared playlist is right now
    } else peerMusic[slot] = false;
    { uint8_t rl = (uint8_t)((wOff ? 1 : 0) | (xmasOn ? 2 : 0)); sendMsg(peer, MSG_RULES, &rl, 1, true); }      // game rules the client must predict with (bit 0: W off), and the look (bit 1: Christmas decorations; older clients ignore it)
    freeName(slot); nameAt[slot] = 0; broadcastNames();
    logLine("%s joined as %s (slot %d)", peerIp(peer), R[slot].name, slot);
}
static void kickPeer(ENetPeer *peer, unsigned why, const char *what) {   // disconnect_now raises no DISCONNECT event, so tidy up here
    int slot = (int)(intptr_t)peer->data - 1;
    if (slot >= 0) { human[slot] = false; slotPeer[slot] = NULL; freeName(slot); broadcastNames(); }
    logLine("%s dropped%s%s: %s", peerIp(peer), slot >= 0 ? " " : "", slot >= 0 ? R[slot].name : "", what);
    peer->data = NULL;
    enet_peer_disconnect_now(peer, why);
}

static int runServer(int port, int slots, float maxSecs) {
    if (enet_initialize() != 0) { fprintf(stderr, "enet_initialize failed\n"); return 1; }
    signal(SIGINT, onSignal); signal(SIGTERM, onSignal);
    headless = true; focus = -1; serverMode = true; freeBots = true;
    numBots = (int)Clamp((float)slots, 2, MAXR) - 1;
    botTarget = noBots ? 0 : NR - 1;
    SetRandomSeed((unsigned)time(NULL));
    newMatch();
    ENetAddress addr; addr.host = ENET_HOST_ANY; addr.port = (enet_uint16)port;
    ENetHost *host = enet_host_create(&addr, (size_t)NR, 3, 0, 0);      // channels: 0 reliable game messages, 1 snapshots/commands, 2 music
    if (host) { host->maximumPacketSize = 24 * 1024; host->maximumWaitingData = 64 * 1024; }   // real packets from clients are < 100 bytes; the limit also caps OUR packets (music chunks are 16 KB): bound what a peer can make us buffer
    if (!host) { fprintf(stderr, "could not listen on UDP port %d (already in use?)\n", port); return 1; }
    if (!noMusicSrv) {                                           // music for the players: every .flac next to the server (or in music/) is offered to clients that have none of their own
        musicScan(); srvN = 0; unsigned long long total = 0;
        for (int i = 0; i < nTracks; i++) { unsigned long long sz = (unsigned long long)GetFileLength(trackPath[i]); if (sz < 1024 || sz > 400ull * 1024 * 1024) continue; if (srvN != i) snprintf(trackPath[srvN], sizeof trackPath[0], "%s", trackPath[i]); srvSize[srvN] = (uint32_t)sz; total += sz;
            uint64_t h = 14695981039346656037ull; FILE *hf = fopen(trackPath[srvN], "rb"); static uint8_t hb[1 << 20];      // content hash: lets clients recognise a file they already have
            if (hf) { size_t k; while ((k = fread(hb, 1, sizeof hb, hf)) > 0) h = fnv64(hb, k, h); fclose(hf); }
            srvHash[srvN++] = h; }
        srvTok = 8.0 * RM_CHUNK; srvTokT = enet_time_get();
        if (srvN > 0) {                                          // the shared playlist clock starts on a random track
            nTracks = srvN; for (int i = 0; i < srvN; i++) { srvDurMs[i] = flacDurMs(trackPath[i]); if (srvDurMs[i] < 1000) { srvDurMs[i] = 240000; logLine("music: could not read the length of %s, assuming 4 min", GetFileName(trackPath[i])); } }
            mRng = (unsigned)time(NULL) * 2654435761u ^ 0x9e3779b9u; if (!mRng) mRng = 1; for (int i = 0; i < 8; i++) mRand();
            orderPos = nTracks; srvLastPick = -1; srvCur = srvPick(); srvNxt = srvPick(); srvT0 = srvNowAt = enet_time_get();
        }
        if (srvN) logLine("music: offering %d tracks (%llu MB) to players without their own; traffic capped at %d kbit/s total, %d per player", srvN, total >> 20, musicKbps, musicPeerKbps);
    }
    if (lanMode) {
        if (lanServerOpen()) {
            char ips[6][24]; int n = lanLocalIPs(ips, 6);
            logLine("LAN game: players open Slope Shooter -> Multiplayer; it finds this server by itself (or they type the address below)");
            for (int i = 0; i < n; i++) logLine("  this computer: %s%s", ips[i], port == DEFAULT_PORT ? "" : TextFormat(":%d", port));
            if (n == 0) logLine("  (no network address found: are you connected to the LAN?)");
        } else logLine("LAN discovery is unavailable (UDP port %d is in use): players must type this computer's address", LAN_PORT);
    }
    if (wOff) logLine("rule: W does nothing (--no-w)");
    if (xmasOn) logLine("option: Christmas decorations on for everyone (--xmas)");
    logLine("slope-shooter server: UDP port %d, %d slots (%s), protocol %d, password %s, max %d connections per address", port, NR, botTarget == 0 ? "no bots: only humans play" : "humans take bot slots", PROTO_VERSION, serverPassword[0] ? "required" : "none", maxPerIp);
    enet_uint32 housekeepAt = 0;
    enet_uint32 start = enet_time_get(), last = start, statAt = start;
    double acc = 0, simMs = 0; long ticksDone = 0; float overT = 0;
    while (!stopRequested && (maxSecs <= 0 || (enet_time_get() - start) / 1000.0f < maxSecs)) {
        ENetEvent ev;
        while (enet_host_service(host, &ev, 1) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                ev.peer->data = NULL;
                int same = 0;
                for (size_t k = 0; k < host->peerCount; k++) { ENetPeer *q = &host->peers[k]; if (q != ev.peer && q->state == ENET_PEER_STATE_CONNECTED && q->address.host == ev.peer->address.host) same++; }
                if (ev.data != PROTO_VERSION) { logLine("%s refused: protocol version mismatch", peerIp(ev.peer)); enet_peer_disconnect_now(ev.peer, KICK_VERSION); continue; }
                if (ipBanned(ev.peer->address.host)) { logLine("%s refused: temporarily blocked (bad password)", peerIp(ev.peer)); enet_peer_disconnect_now(ev.peer, KICK_PASSWORD); continue; }
                if (same >= maxPerIp) { logLine("%s refused: already has %d connections", peerIp(ev.peer), same); enet_peer_disconnect_now(ev.peer, KICK_TOO_MANY); continue; }
                if (serverPassword[0]) { pendingSince[ev.peer - host->peers] = enet_time_get(); enet_peer_timeout(ev.peer, 32, 3000, 6000); }   // waits for MSG_AUTH
                else admitPeer(ev.peer);
            } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                int slot = (int)(intptr_t)ev.peer->data - 1;
                const uint8_t *d = ev.packet->data; int len = (int)ev.packet->dataLength;
                if (slot >= 0) {
                    enet_uint32 now2 = enet_time_get();
                    if (now2 - pktWin[slot] > 1000) { pktWin[slot] = now2; pktCount[slot] = 0; }
                    if (++pktCount[slot] > 400) { enet_packet_destroy(ev.packet); kickPeer(ev.peer, KICK_FLOOD, "more than 400 packets in a second"); continue; }   // honest clients send ~60
                } else if (serverPassword[0] && !ev.peer->data && len >= 1 && d[0] == MSG_AUTH) {
                    size_t want = strlen(serverPassword), got = (size_t)len - 1;
                    unsigned diff = (unsigned)(got ^ want);                  // compare in constant time
                    for (size_t i = 0; i < want; i++) diff |= (unsigned)((i < got ? d[1 + i] : 0) ^ (uint8_t)serverPassword[i]);
                    if (diff == 0) admitPeer(ev.peer);
                    else { banIp(ev.peer->address.host, 10000); kickPeer(ev.peer, KICK_PASSWORD, "wrong password (address blocked for 10 s)"); }
                }
                if (slot >= 0 && len == 6 && d[0] == MSG_MUSIC_GET && srvN > 0 && ev.peer->channelCount > MUSIC_CHANNEL) serveMusic(ev.peer, slot, d);
                if (slot >= 0 && len == 1 && d[0] == MSG_VOTE && enet_time_get() - voteAt[slot] > 300) {      // "R": vote to restart (press again to withdraw)
                    voteAt[slot] = enet_time_get();
                    R[slot].voted = !R[slot].voted;
                    logLine("%s %s the restart vote", R[slot].name, R[slot].voted ? "voted for" : "withdrew from");
                }
                if (slot >= 0 && len >= 2 && len <= 40 && d[0] == MSG_NAME && enet_time_get() - nameAt[slot] > 1000) {      // (one change a second at most)
                    char want[NAME_MAX + 1]; cleanName(want, (const char *)d + 1, len - 1);
                    for (int tries = 0; want[0] && tries < 8; tries++) {                    // nobody else may already be called that
                        bool clash = false;
                        for (int k = 0; k < NR; k++) if (k != slot && R[k].name && !strcasecmp(R[k].name, want) && (human[k] || R[k].alive || !noBots)) clash = true;
                        if (!clash) break;
                        int l = (int)strlen(want); if (l >= NAME_MAX) l = NAME_MAX - 1; want[l] = '_'; want[l + 1] = 0;
                    }
                    if (want[0] && strcmp(want, nameTab[slot])) {
                        char old[NAME_MAX + 1]; snprintf(old, sizeof old, "%s", R[slot].name);
                        memcpy(nameTab[slot], want, sizeof want); R[slot].name = nameTab[slot]; nameAt[slot] = enet_time_get();
                        logLine("%s (%s) is now called %s", old, peerIp(ev.peer), want);
                        broadcastNames();
                    }
                }
                if (slot >= 0 && len == 2 && d[0] == MSG_BOTS) {
                    int want = (int)Clamp((float)d[1], 0, (float)(NR - 1));
                    if (want != botTarget) {
                        botTarget = want;
                        logLine("%s (%s) set the bot count to %d", R[slot].name, peerIp(ev.peer), want);
                        uint8_t bb = (uint8_t)want;
                        for (int k = 0; k < NR; k++) if (human[k] && slotPeer[k]) sendMsg(slotPeer[k], MSG_BOTS, &bb, 1, true);
                    }
                }
                if (slot >= 0 && len >= 2 && len <= 64 && d[0] == MSG_CMD) {
                    Buf b = {(uint8_t *)d + 1, 0, len - 1, false};
                    uint32_t tick; UserCmd c;
                    if (unpackCmd(&b, &tick, &c) && (int32_t)(tick - lastCmdTick[slot]) > 0) {   // newest wins, stale/duplicate dropped
                        lastCmdTick[slot] = tick; lastCmdAt[slot] = enet_time_get(); cmds[slot] = c;
                    }
                }
                enet_packet_destroy(ev.packet);
            } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                int slot = (int)(intptr_t)ev.peer->data - 1;
                if (slot >= 0) { human[slot] = false; slotPeer[slot] = NULL; ev.peer->data = NULL; freeName(slot); broadcastNames(); logLine("%s (%s) left, slot %d %s", R[slot].name, peerIp(ev.peer), slot, botTarget == 0 ? "is empty again" : "goes back to the bots"); if (peerMusicBytes[slot]) logLine("  (sent %.1f MB of music to that player)", peerMusicBytes[slot] / 1048576.0); }
            }
        }
        enet_uint32 now = enet_time_get();
        srvMusicTick();
        if (lanMode) { int nh = 0; for (int i = 0; i < NR; i++) if (human[i]) nh++; static char hn[64]; if (!hn[0]) { gethostname(hn, sizeof hn - 1); hn[16] = 0; if (!hn[0]) snprintf(hn, sizeof hn, "Slope Shooter"); } lanServe(port, nh, NR, serverPassword[0] != 0, hn); }
        if (now - housekeepAt > 250) {
            housekeepAt = now;
            for (size_t k = 0; k < host->peerCount; k++) {
                ENetPeer *p = &host->peers[k];
                if (p->state != ENET_PEER_STATE_CONNECTED) continue;
                int sl = (int)(intptr_t)p->data - 1;
                if (sl < 0 && now - pendingSince[k] > 5000) kickPeer(p, KICK_PASSWORD, "no password sent within 5 s");
                else if (sl >= 0 && now - lastCmdAt[sl] > 15000) kickPeer(p, KICK_IDLE, "sent no input for 15 s");
            }
        }
        acc += (now - last) / 1000.0; last = now;
        if (acc > 0.25) acc = 0.25;                              // stalled: don't try to catch up
        while (acc >= SIM_DT) {
            acc -= SIM_DT;
            for (int i = 0; i < NR; i++) if (human[i] && now - lastCmdAt[i] > 500) { cmds[i].in = (Input){0, 0, false, false, false}; cmds[i].fire = false; }   // client went quiet
            enet_uint32 t0 = enet_time_get();
            for (int i = 0; i < NR; i++) prevPos[i] = R[i].pos;
            simTick(SIM_DT);
            simMs += enet_time_get() - t0; ticksDone++;
            {   // restart vote: more than half of the human players
                int nh = 0, votes = 0;
                for (int i = 0; i < NR; i++) if (human[i]) { nh++; if (R[i].voted) votes++; }
                if (nh > 0 && votes * 2 > nh) { logLine("match restarted by vote (%d of %d players)", votes, nh); newMatch(); overT = 0; }
            }
            if (over && (overT += SIM_DT) > 8.0f) { newMatch(); overT = 0; printf("new match\n"); }
            if (evCnt) {                                              // this tick's shots and kills, reliably
                uint8_t body[1200]; body[0] = (uint8_t)evCnt; memcpy(body + 1, evBuf, evLen);
                for (size_t k = 0; k < host->peerCount; k++) {
                    ENetPeer *p = &host->peers[k];
                    if (p->state == ENET_PEER_STATE_CONNECTED && p->data) sendMsg(p, MSG_EVENT, body, evLen + 1, true);
                }
                evLen = evCnt = 0;
            }
            if (simTickNo % SNAP_EVERY == 0) {
                uint8_t body[1400]; Buf w = {body, 0, sizeof body, false};
                packSnapshot(&w, simTickNo);
                if (!w.bad) for (size_t k = 0; k < host->peerCount; k++) {
                    ENetPeer *p = &host->peers[k];
                    if (p->state != ENET_PEER_STATE_CONNECTED || !p->data) continue;
                    uint8_t mine[1400]; memcpy(mine, body, w.n);            // same snapshot for everyone + "last input of yours I applied"
                    Buf a = {mine, w.n, sizeof mine, false};
                    w32(&a, lastCmdTick[(int)(intptr_t)p->data - 1]);
                    sendMsg(p, MSG_SNAP, mine, a.n, false);
                }
            }
        }
        if (now - statAt >= 10000) {
            int nh = 0; for (int i = 0; i < NR; i++) nh += human[i];
            printf("[%4.0fs] %d human(s), %d bot(s), %.1f ticks/s, sim %.3f ms/tick, human shots %ld (%ld lag-compensated)\n", (now - start) / 1000.0f, nh, (int)fminf((float)botTarget, (float)(NR - nh)), ticksDone / ((now - statAt) / 1000.0), ticksDone ? simMs / ticksDone : 0, lagShots, lagShotsComp);
            fflush(stdout); statAt = now; ticksDone = 0; simMs = 0;
        }
    }
    for (size_t k = 0; k < host->peerCount; k++) if (host->peers[k].state == ENET_PEER_STATE_CONNECTED) enet_peer_disconnect_now(&host->peers[k], 0);
    if (paranoid) logLine("paranoid: %ld rider-ticks checked against every wall, roof, post, spire and the ground: %ld violations", paranoidTicks, paranoidBad);
    enet_host_flush(host); enet_host_destroy(host); enet_deinitialize();
    printf("server stopped\n");
    return 0;
}

// Headless scripted client for testing the server: connects, drives straight down the slope, shoots now and then.
// Fuzzer: joins like a normal client, then sprays malformed / hostile packets at the server and reconnects now and then.
// Pass = this client survived and a normal test client afterwards still works (checked by the caller).
static uint64_t fzs = 88172645463325252ull;
static uint32_t fzr(void) { fzs ^= fzs << 13; fzs ^= fzs >> 7; fzs ^= fzs << 17; return (uint32_t)(fzs >> 11); }
static int runFuzzClient(const char *hostName, int port, float secs) {
    if (enet_initialize() != 0) return 1;
    fzs ^= (uint64_t)time(NULL) * 2654435761u;
    ENetAddress addr; addr.port = (enet_uint16)port;
    if (enet_address_set_host(&addr, hostName) != 0) { fprintf(stderr, "cannot resolve %s\n", hostName); return 1; }
    long sent = 0, bytes = 0, connects = 0, refused = 0, kicked = 0;
    enet_uint32 start = enet_time_get();
    static uint8_t buf[70000];
    while ((enet_time_get() - start) / 1000.0f < secs) {
        ENetHost *host = enet_host_create(NULL, 1, 2, 0, 0);
        ENetPeer *peer = enet_host_connect(host, &addr, 2, (fzr() % 10 == 0) ? fzr() : PROTO_VERSION);   // sometimes a bogus protocol value
        ENetEvent ev;
        if (!(enet_host_service(host, &ev, 1500) > 0 && ev.type == ENET_EVENT_TYPE_CONNECT)) { refused++; enet_peer_reset(peer); enet_host_destroy(host); continue; }
        connects++;
        if (getenv("SLOPE_PASSWORD")) sendMsg(peer, MSG_AUTH, (const uint8_t *)getenv("SLOPE_PASSWORD"), (int)strlen(getenv("SLOPE_PASSWORD")), true);
        enet_uint32 until = enet_time_get() + 600 + fzr() % 2500;
        while (enet_time_get() < until && (enet_time_get() - start) / 1000.0f < secs) {
            for (int k = 0; k < 20; k++) {
                int kind = (int)(fzr() % 8), n;
                if (kind == 6 && fzr() % 16) kind = 4;                                                                   // very large packets are rare (keeps a LAN run to a few MB/s)
                switch (kind) {
                    case 0: n = (int)(fzr() % 1400); for (int i = 0; i < n; i++) buf[i] = (uint8_t)fzr(); break;            // pure noise
                    case 1: n = 1 + (int)(fzr() % 80); buf[0] = MSG_CMD; for (int i = 1; i < n; i++) buf[i] = (uint8_t)fzr(); break;
                    case 2: n = 20; buf[0] = MSG_CMD; memset(buf + 1, 0xFF, n - 1); break;                                   // all-ones: NaN floats, max ticks
                    case 3: n = 20; buf[0] = MSG_CMD; memset(buf + 1, 0x00, n - 1); break;
                    case 4: n = 1 + (int)(fzr() % 4000); buf[0] = (uint8_t)fzr(); for (int i = 1; i < n; i++) buf[i] = (uint8_t)fzr(); break;   // oversize, fragmented
                    case 5: n = 1; buf[0] = (uint8_t)fzr(); break;                                                           // type byte only
                    case 6: n = 60000 + (int)(fzr() % 9000); buf[0] = MSG_CMD; for (int i = 1; i < n; i += 7) buf[i] = (uint8_t)fzr(); break;   // very large
                    default: n = 0; break;                                                                                   // empty
                }
                ENetPacket *pk = enet_packet_create(buf, (size_t)n, (fzr() & 3) == 0 ? ENET_PACKET_FLAG_RELIABLE : 0);
                if (pk) { enet_peer_send(peer, (fzr() & 1) ? 1 : 0, pk); sent++; bytes += n; }
            }
            while (enet_host_service(host, &ev, 25) > 0) {
                if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
                else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) { kicked++; until = 0; }
            }
        }
        if (fzr() & 1) enet_peer_disconnect(peer, 0); else enet_peer_reset(peer);                                     // polite or abrupt
        for (int i = 0; i < 5; i++) enet_host_service(host, &ev, 10);
        enet_host_destroy(host);
    }
    printf("fuzz client: %ld packets (%.1f MB) in %d connections, %ld refused, %ld kicked by the server\n", sent, bytes / 1e6, (int)connects, refused, kicked);
    enet_deinitialize();
    return 0;
}

// The course repeats every LOOPL metres: terrain and obstacles must match exactly one lap on, and riders on other laps
// must still be seen, shot and spawned around correctly.

// ---------------------------------------------------------------- --test-gap: how long are players left with nobody in sight?
// N players ride the real server simulation (human[] riders, same physics, same open-course help). The "players" are
// the bot brain (it steers round the obstacles) with human habits layered on: how much of the time they tuck/crouch
// (that is what makes a skilled rider faster), mistakes (short braking), and an optional trickle of shots.
// Output: one line per run, see the header printed by the shell script that drives it.
static int runGapTest(int N, float secs, int algo, int mute, int spread, int fire, int seed) {
    SetRandomSeed((unsigned)seed); numBots = N - 1; focus = -1; headless = true; serverMode = true; freeBots = true; noBots = true;
    aloneAlgo = algo; aloneMute = mute != 0;
    { const char *e; if ((e = getenv("SLOPE_AS"))) aloneS = (float)atof(e); if ((e = getenv("SLOPE_AR"))) aloneR = (float)atof(e);
      if ((e = getenv("SLOPE_BOOST"))) aloneBoost = (float)atof(e);
      if ((e = getenv("SLOPE_PUSH"))) alonePush = (float)atof(e);
      if ((e = getenv("SLOPE_CAP"))) aloneCap = (float)atof(e);
      if ((e = getenv("SLOPE_TTC"))) aloneTTC = (float)atof(e);
      if ((e = getenv("SLOPE_DV"))) aloneDV = (float)atof(e); }
    simNoFire = fire == 0; simFireMul = fire == 1 ? 4.0f : 1.0f; paranoid = true;      // (every rider is checked against every solid after every tick)
    newMatch();
    for (int i = 0; i < NR; i++) { human[i] = true; memset(&cmds[i], 0, sizeof cmds[i]); }
    for (int i = 0; i < NR; i++) spawnRider(i, i == 0 ? 0.0f : R[0].pos.z);      // players join one after another, next to whoever is there
    static const float lo[6] = {0.88f, 0.60f, 0.30f, 0.0f, 0.85f, 0.85f}, hi[6] = {1.0f, 1.0f, 1.0f, 0.5f, 1.0f, 1.0f}, brk[6] = {0.004f, 0.02f, 0.04f, 0.04f, 0.015f, 0.03f};
    // profiles 4 and 5: cautious riders who ease off (stop tucking) once they are going faster than they are comfortable with: that is what keeps real players from hitting walls at 100 m/s
    static const float cLo[6] = {0, 0, 0, 0, 55, 45}, cHi[6] = {0, 0, 0, 0, 100, 70};
    float cp[MAXR], cT[MAXR], bT[MAXR], bRate[MAXR], stuck[MAXR] = {0}; bool cOn[MAXR]; long unstuck = 0, upTicks = 0; float upMax = 0;
    float comfort[MAXR];
    for (int i = 0; i < NR; i++) { comfort[i] = spread >= 4 ? frand(cLo[spread], cHi[spread]) : 1e9f; cp[i] = frand(lo[spread], hi[spread]); cT[i] = 0; cOn[i] = true; bT[i] = 0; bRate[i] = frand(0, 1) * brk[spread]; }
    const float dt = 1.0f / 60.0f, warm = 25.0f;
    long ticks = (long)(secs / dt), wt = (long)(warm / dt);
    double aliveT = 0, blindT = 0, nearSum = 0, spdSum = 0, aloneSum = 0, buffT = 0; long ep5 = 0, ep10 = 0, epN = 0; float longest = 0;
    float blind[MAXR] = {0}; static float epLen[100000]; long nEp = 0;
    static long spdHist[220], nearHist[80]; long sampN = 0;
    int sgn[MAXR][MAXR]; memset(sgn, 0, sizeof sgn); long passes = 0;
    for (long t = 0; t < ticks; t++) {
        for (int i = 0; i < NR; i++) {
            Rider *r = &R[i];
            if (!r->alive) { cmds[i].fire = false; continue; }
            cT[i] -= dt; if (cT[i] <= 0) { cT[i] = frand(0.5f, 3.0f); cOn[i] = frand(0, 1) < cp[i]; }
            bT[i] -= dt; if (bT[i] < -1.0e3f) bT[i] = 0;
            if (bT[i] <= 0 && frand(0, 1) < bRate[i] * dt) bT[i] = frand(0.3f, 1.6f);
            if (Vector3Length(r->vel) < 4) stuck[i] += dt; else stuck[i] = 0;
            if (stuck[i] > 3.0f) { stuck[i] = 0; unstuck++; spawnRider(i, arenaZ(i)); }           // a player who is wedged restarts next to the others
            Input in = thinkBot(i, dt);
            in.crouch = cOn[i] && Vector3Length(r->vel) < comfort[i] * (1 + aloneBoost * r->alone * 0.6f); in.brake = bT[i] > 0; in.jump = false; in.strafe = 0;
            cmds[i].in = in; cmds[i].yaw = r->yaw; cmds[i].pitch = 0; cmds[i].fire = false; cmds[i].viewTick = 0;
        }
        simTick(dt);
        if (over) { over = false; winner = -1; for (int i = 0; i < NR; i++) R[i].kills = R[i].deaths = R[i].streak = 0; }
        if (getenv("SLOPE_GAPTRACE") && t % 120 == 0) {
            printf("t=%5.1f", t * dt);
            for (int i = 0; i < NR; i++) printf(" | z%7.0f x%5.1f v%5.1f a%.2f %s%s", R[i].pos.z, R[i].pos.x, Vector3Length(R[i].vel), R[i].alone, cOn[i] ? "C" : "-", R[i].grounded ? "g" : "^");
            printf("\n");
        }
        for (int i = 0; i < NR; i++) if (R[i].alive && R[i].alone > 0.04f && R[i].vel.z > 15) { upTicks++; if (R[i].vel.z > upMax) upMax = R[i].vel.z; }   // helped riders moving UP the hill
        if (t < wt) continue;
        sampN++;
        for (int i = 0; i < NR; i++) {
            Rider *r = &R[i];
            if (!r->alive) { if (blind[i] > 0) { epLen[nEp < 100000 ? nEp++ : nEp - 1] = blind[i]; blind[i] = 0; } continue; }
            float dn = 1e9f; bool seen = false;
            for (int j = 0; j < NR; j++) {
                if (j == i || !R[j].alive) continue;
                float dx = R[j].pos.x - r->pos.x, dz = wrapZ(R[j].pos.z - r->pos.z), d = sqrtf(dx * dx + dz * dz);
                if (d < dn) dn = d;
                if (d <= VIEW_FRONT * backK(dz, d)) seen = true;
                if (j > i) { int sg = dz > 10 ? 1 : dz < -10 ? -1 : 0; if (sg && fabsf(dz) < 100 && fabsf(dx) < 100) { if (sgn[i][j] && sgn[i][j] != sg) passes++; sgn[i][j] = sg; } }
            }
            aliveT += dt; float sp = Vector3Length(r->vel); spdSum += sp; aloneSum += r->alone; if (r->alone > 0.04f) buffT += dt;
            spdHist[(int)fminf(sp, 219)]++; if (dn < 1e8f) { nearSum += dn; nearHist[(int)fminf(dn / 10, 79)]++; }
            if (!seen) { blindT += dt; blind[i] += dt; if (blind[i] > longest) longest = blind[i]; }
            else if (blind[i] > 0) { epLen[nEp < 100000 ? nEp++ : nEp - 1] = blind[i]; blind[i] = 0; }
        }
    }
    for (int i = 0; i < NR; i++) if (blind[i] > 0) epLen[nEp < 100000 ? nEp++ : nEp - 1] = blind[i];
    for (long k = 0; k < nEp; k++) { if (epLen[k] > 5) ep5++; if (epLen[k] > 10) ep10++; epN++; }
    // 95th percentile of blind spells (over spells >= 1 s)
    static float sp1[100000]; long m = 0; for (long k = 0; k < nEp; k++) if (epLen[k] >= 1.0f) sp1[m++] = epLen[k];
    for (long x = 1; x < m; x++) { float v = sp1[x]; long y = x - 1; while (y >= 0 && sp1[y] > v) { sp1[y + 1] = sp1[y]; y--; } sp1[y + 1] = v; }
    float p95 = m ? sp1[(long)(m * 0.95f)] : 0;
    long tot = 0, c = 0; for (int k = 0; k < 220; k++) tot += spdHist[k];
    int p99 = 0; for (int k = 0; k < 220; k++) { c += spdHist[k]; if (c >= tot * 0.99) { p99 = k; break; } }
    long ntot = 0, nc = 0; for (int k = 0; k < 80; k++) ntot += nearHist[k];
    int far100 = 0; for (int k = 10; k < 80; k++) nc += nearHist[k]; far100 = ntot ? (int)(100.0 * nc / ntot + 0.5) : 0;
    (void)sampN; (void)epN;
    double mins = aliveT / 60.0;
    printf("N=%d algo=%d mute=%d spread=%d fire=%d seed=%d | blind %.2f%%  spells>5s %.2f/h  >10s %.2f/h  longest %.1fs  p95 %.1fs | near mean %.0fm  >100m %d%% | speed mean %.1f p99 %d m/s | helped %.0f%% mean %.2f | passes %.2f/min/rider | unstuck %ld | solidity violations %ld | helped-uphill ticks %ld (max %.0f m/s)\n",
           N, algo, mute, spread, fire, seed, aliveT > 0 ? 100.0 * blindT / aliveT : 0, mins > 0 ? ep5 / (mins / 60.0) : 0, mins > 0 ? ep10 / (mins / 60.0) : 0, longest, p95,
           ntot ? nearSum / ntot : 0, far100, aliveT > 0 ? spdSum / (aliveT * 60.0) : 0, p99, aliveT > 0 ? 100.0 * buffT / aliveT : 0, aliveT > 0 ? aloneSum / (aliveT * 60.0) : 0, mins > 0 ? passes / mins / N : 0, unstuck, paranoidBad, upTicks, upMax);
    return 0;
}

static int runLoopTest(void) {
    printf("loop test (course repeats every %.0f m = %d cells)\n", LOOPL, NCELL);
    SetRandomSeed(3); numBots = 1; focus = -1; headless = true;
    int bad = 0;
    float worst = 0;
    for (int n = 0; n < 20000; n++) {
        float x = frand(-60, 60), z = frand(-5000, 3000);
        for (int k = 1; k <= 3; k += 2) {
            float d = fabsf(terrainH(x, z - k * LOOPL) - (terrainH(x, z) - SLOPE * k * LOOPL));
            if (d > worst) worst = d;
        }
    }
    printf("  terrain one and three laps on: worst height mismatch %.5f m -> %s\n", worst, worst < 0.03f ? "ok" : "FAIL");
    if (worst >= 0.03f) bad++;
    int mism = 0, totalBoxes = 0;
    for (int cell = 0; cell < NCELL; cell++) {
        Box ref[400]; int nref;
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(cell * KL + 100));
        nref = nbox < 400 ? nbox : 400; memcpy(ref, boxes, sizeof(Box) * nref);
        for (int lap = 1; lap <= 3; lap += 2) {
            nbox = 0; boxCellLo = 1 << 30; ensureObstacles(-(cell * KL + 100) - lap * LOOPL);
            // (cells at the window edge belong to neighbouring cells of the lap, which wrap too, so counts match as well)
            if (nbox != nref) { mism++; continue; }
            for (int i = 0; i < nref; i++) {
                Box *b = &boxes[i], *r = &ref[i];
                if (fabsf(b->x - r->x) > 1e-3f || fabsf(b->z - (r->z - lap * LOOPL)) > 1e-2f || b->hx != r->hx || b->hz != r->hz ||
                    fabsf(b->s - r->s) > 1e-5f || b->lo != r->lo || b->hi != r->hi || b->kind != r->kind) { mism++; break; }
            }
        }
        totalBoxes += nref;
    }
    printf("  obstacles: %d boxes over the lap, laps 2 and 4 identical in %d windows -> %s\n", totalBoxes, NCELL * 2 - mism, mism ? "FAIL" : "ok");
    if (mism) bad++;
    // a shot at a rider who is on a different lap
    int shots = 0, hits = 0;
    newMatch();
    for (int trial = 0; trial < 60; trial++) {
        int lapGap = 2 + trial % 3;
        float z0 = -300 - trial * 37.0f, x0 = frand(-20, 20);
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(z0);
        Rider *a = &R[0], *b = &R[1];
        a->alive = b->alive = true; a->grounded = b->grounded = true;
        a->pos = V3(x0, terrainH(x0, z0) + 0.02f, z0);
        float bx = x0 + frand(-6, 6), bz = z0 - 25 - frand(0, 20) - lapGap * LOOPL;
        b->pos = V3(bx, terrainH(bx, bz) + 0.02f, bz);
        Vector3 eye = add(a->pos, V3(0, 1.7f, 0)), img = nearImg(b->pos, a->pos);
        Vector3 to = sub(add(img, V3(0, 1.1f, 0)), eye); float d = Vector3Length(to);
        if (fabsf(img.z - (bz + lapGap * LOOPL)) > 0.01f) { bad++; printf("  image wrong\n"); break; }
        if (rayWorld(eye, mul(to, 1 / d), d) < d - 0.001f) continue;                      // a wall in the way: not a fair test
        shots++;
        fireShot(0, eye, mul(to, 1 / d), eye);
        if (!b->alive) hits++;
    }
    printf("  shots at a rider %d-%d laps away (clear line): %d/%d hit -> %s\n", 2, 4, hits, shots, hits == shots && shots > 20 ? "ok" : "FAIL");
    if (hits != shots || shots <= 20) bad++;
    // rebase keeps the rider exactly where it was relative to the ground
    newMatch(); R[0].alive = true; R[0].grounded = true;
    float zr = -12.5f * LOOPL, xr = 10;
    R[0].pos = V3(xr, terrainH(xr, zr) + 0.02f, zr); prevPos[0] = R[0].pos; human[0] = true;
    float rel0 = R[0].pos.y - terrainH(R[0].pos.x, R[0].pos.z);
    simTick(SIM_DT);
    float rel1 = R[0].pos.y - terrainH(R[0].pos.x, R[0].pos.z);
    bool reb = R[0].pos.z > -4 * LOOPL;
    printf("  coordinate rebase: z now %.0f, height above ground %.3f -> %.3f -> %s\n", R[0].pos.z, rel0, rel1, reb && fabsf(rel1 - rel0) < 0.3f ? "ok" : "FAIL");
    if (!reb || fabsf(rel1 - rel0) >= 0.3f) bad++;
    // friction easing: distance to the nearest other rider, the short way round the loop
    {
        newMatch(); R[0].alive = R[1].alive = true; for (int i = 0; i < MAXR; i++) human[i] = true;
        struct { float dz; float lap; float want; } q[] = {{100, 0, 0}, {200, 0, 0}, {400, 0, 0.5f}, {600, 0, 1}, {2000, 0, 0.5f - 0.5f + 0}, {40 + LOOPL, 0, 0}, {-100 - 3 * LOOPL, 0, 0}};
        bool ok = true;
        for (int k = 0; k < 7; k++) {
            R[0].pos = V3(0, 0, -500); R[1].pos = V3(0, 0, -500 - q[k].dz); computeAlone();
            float dd = wrapZ(R[0].pos.z - R[1].pos.z);                         // only the rider BEHIND (uphill of) the other one is helped
            float want = dd > 0 ? smooth01((fabsf(dd) - ALONE_START) / ALONE_RANGE) : 0.0f;
            if (R[1].alone != 0 && dd > 0) { ok = false; printf("    gap %.0f: the leader got a buff (%.3f)\n", q[k].dz, R[1].alone); }
            if (k == 3 && want < 0.99f) { ok = false; printf("    600 m behind should be fully buffed\n"); }
            if (fabsf(R[0].alone - want) > 0.01f) { ok = false; printf("    gap %.0f: got %.3f want %.3f\n", q[k].dz, R[0].alone, want); }
        }
        R[1].alive = false; computeAlone(); if (R[0].alone != 0) ok = false;
        printf("  friction easing with distance (wraps round the loop, nobody else = none) -> %s\n", ok ? "ok" : "FAIL");
        if (!ok) bad++;
        // bots never get the open-course buff, however far they are from everyone
        {
            newMatch(); for (int i = 0; i < MAXR; i++) human[i] = false; human[0] = true;
            R[0].alive = R[1].alive = true; R[0].pos = V3(0, 0, -500); R[1].pos = V3(0, 0, -1500);
            computeAlone();
            bool okb = R[0].alone > 0.9f && R[1].alone == 0;
            R[0].pos = V3(0, 0, -1500); R[1].pos = V3(0, 0, -500); computeAlone();
            okb = okb && R[1].alone == 0 && R[0].alone == 0;       // (the human is now the one ahead: nobody is helped, and the bot never is)
            printf("  only real players are buffed (a bot 1000 m behind gets nothing): %s\n", okb ? "ok" : "FAIL");
            if (!okb) bad++;
            for (int i = 0; i < MAXR; i++) human[i] = true;
        }
        // dying: respawn behind (uphill of) the killer; five kills in a row is a streak, and dying ends it
        {
            numBots = 3; newMatch(); int behind = 0, tot = 0;
            for (int t = 0; t < 200; t++) {
                for (int i = 0; i < NR; i++) R[i].alive = i < 4;
                R[1].pos = V3(frand(-20, 20), 0, -500 - 300 * (t % 5)); R[1].pos.y = terrainH(R[1].pos.x, R[1].pos.z);
                over = false; R[1].kills = 0; R[0].streak = 0; killRider(0, 1); R[0].respawn = 0;
                simTick(SIM_DT); if (!R[0].alive) continue;
                tot++; if (wrapZ(R[0].pos.z - R[1].pos.z) > 0) behind++;
            }
            over = false; R[2].kills = R[3].kills = 0; R[2].streak = 0; for (int q = 0; q < 5; q++) { R[3].alive = true; killRider(3, 2); }
            bool msg5 = bannerT > 0 && strstr(banner, "IS ON A 5 KILL STREAK"); int feedHas = 0;
            for (int q = 0; q < 5; q++) { R[3].alive = true; killRider(3, 2); }       // five more: a message at 10 as well
            bool msg10 = bannerT > 0 && strstr(banner, "IS ON A 10 KILL STREAK"); for (int q = 0; q < 6; q++) if (feedLife[q] > 0 && strstr(feed[q], "KILL STREAK")) feedHas++;
            int msgs4 = 0; (void)msgs4;
            bannerT = 0; R[2].streak = 5; R[3].alive = true; killRider(3, 2); R[2].streak = 5;                 // (the 6th kill: no message)
            bool streakOk = msg5 && msg10 && feedHas == 0 && bannerT <= 0 && R[3].streak == 0; R[2].alive = true; killRider(2, 3); streakOk = streakOk && R[2].streak == 0 && R[3].streak == 1;
            bool ok2 = tot > 150 && behind == tot && streakOk;
            printf("  respawn behind the killer: %d of %d; 5-kill streak counts and death resets it: %s -> %s\n", behind, tot, streakOk ? "yes" : "NO", ok2 ? "ok" : "FAIL");
            if (!ok2) bad++;
        }
        // pack-median rule: the leader and anyone level with / ahead of the middle of the pack gets nothing, riders far behind it get help
        // that grows with the distance, and nothing is ever outside 0..1
        {
            numBots = 7; newMatch(); int viol = 0, cases = 0, helped = 0;
            for (int t = 0; t < 6000; t++) {
                int n = 2 + t % 7;
                for (int i = 0; i < NR; i++) { human[i] = true; R[i].alive = i < n; R[i].pos = V3(frand(-30, 30), 0, frand(-1500, 0)); }
                computeAlone();
                int lead = -1;
                for (int i = 0; i < n; i++) {
                    float dz[MAXR]; int m = 0; for (int j = 0; j < n; j++) if (j != i) dz[m++] = wrapZ(R[i].pos.z - R[j].pos.z);
                    for (int x = 1; x < m; x++) { float v = dz[x]; int y = x - 1; while (y >= 0 && dz[y] > v) { dz[y + 1] = dz[y]; y--; } dz[y + 1] = v; }
                    float med = m & 1 ? dz[m / 2] : 0.5f * (dz[m / 2 - 1] + dz[m / 2]);
                    float want = med > 0 ? smooth01((med - ALONE_START) / ALONE_RANGE) : 0.0f;
                    cases++; if (R[i].alone > 0) helped++;
                    if (R[i].alone < 0 || R[i].alone > 1 || fabsf(R[i].alone - want) > 0.01f || (i == lead)) viol++;
                }
            }
            printf("  pack-median help: %d riders in %d random packs of 2-8 (%d helped): %d wrong (leader helped / out of range / not the median rule) -> %s\n", cases, 6000, helped, viol, viol ? "FAIL" : "ok");
            if (viol) bad++;
            // the push: more help = more speed, never past the cap, and none at all with no help
            newMatch(); human[0] = true; R[0].alive = true; R[0].grounded = true; R[0].pos = V3(0, 0, -500); R[0].pos.y = terrainH(0, -500) + 0.02f;
            float vEnd[2];
            for (int a2 = 0; a2 < 2; a2++) {
                R[0].pos = V3(0, 0, -500); R[0].pos.y = terrainH(0, -500) + 0.02f; R[0].vel = V3(0, 0, -30); R[0].alone = (float)a2;
                for (int k = 0; k < 600; k++) { R[0].alone = (float)a2; Input in = {1, 0, false, false, true}; stepRider(&R[0], 0, in, SIM_DT); }
                vEnd[a2] = Vector3Length(R[0].vel);
            }
            // a rider thrown UPHILL (bounced off a wall at speed) with full help must be slowed and turned back down, never accelerated up
            float vUp[3] = {0, 0, 0};
            for (int k2 = 0; k2 < 3; k2++) {
                R[0].pos = V3(0, 0, -500); R[0].pos.y = terrainH(0, -500) + 0.02f; R[0].vel = V3(0, 0, 90); R[0].alone = 1; R[0].grounded = (k2 != 1);
                float worst = 0;
                for (int k = 0; k < 360; k++) { R[0].alone = 1; Input in = {1, 0, false, false, k2 == 2}; stepRider(&R[0], 0, in, SIM_DT); if (R[0].vel.z > worst) worst = R[0].vel.z; }
                vUp[k2] = worst;
            }
            bool okUp = vUp[0] <= 90.01f && vUp[1] <= 90.01f && vUp[2] <= 90.01f;
            printf("  thrown uphill at 90 m/s with full help: uphill speed never above %.0f / %.0f / %.0f m/s (ground, air, crouched) -> %s\n", vUp[0], vUp[1], vUp[2], okUp ? "ok" : "FAIL");
            if (!okUp) bad++;
            bool okp = vEnd[1] > vEnd[0] * 1.08f && vEnd[1] < aloneCap + 40;
            printf("  help changes speed: %.0f m/s without, %.0f m/s with full help after 10 s (cap %.0f) -> %s\n", vEnd[0], vEnd[1], aloneCap, okp ? "ok" : "FAIL");
            if (!okp) bad++;
        }
    }
    printf("loop test: %s\n", bad ? "FAILED" : "PASSED");
    return bad ? 1 : 0;
}

// Top speed on open snow for different inputs (straight line, steering with the mouse only), from three starting lanes.
static int runSpeedTest(void) {
    printf("speed test: 120 s down the slope from 3 lanes (air drag k=%.4f); km/h over the last 90 s: average / highest\n", airK);
    SetRandomSeed(5); numBots = 1; focus = -1; headless = true; newMatch();
    struct { const char *name; Input in; } cases[] = {
        {"nothing held",     {0, 0, false, false, false}},
        {"W (tuck)",         {1, 0, false, false, false}},
        {"crouch",           {0, 0, false, false, true}},
        {"W + crouch",       {1, 0, false, false, true}},
        {"W+crouch ALONE",   {1, 0, false, false, true}},
        {"nothing ALONE",    {0, 0, false, false, false}},
    };
    for (int c = 0; c < 6; c++) {
        double sum = 0; long n = 0; float peak = 0;
        for (int lane = -1; lane <= 1; lane++) {
            float zs = -400, xs = lane * 18.0f;
            nbox = 0; boxCellLo = 1 << 30; npil = 0;
            Rider *p = freshRider(0, V3(xs, terrainH(xs, zs) + 0.02f, zs), V3(0, 0, -10), 0, true);
            for (int t = 1; t <= 120 * 60; t++) {
                p->yaw = 0; p->alone = c >= 4 ? 1.0f : 0.0f;
                stepRider(p, 0, cases[c].in, SIM_DT);
                if (t > 30 * 60) { float v = Vector3Length(p->vel) * 3.6f; sum += v; n++; if (v > peak) peak = v; }
            }
        }
        printf("  %-14s  %4.0f / %4.0f\n", cases[c].name, sum / n, peak);
    }
    return 0;
}

// Riding up the banked walls and trying to stay there: the banks must let go in the end.
static int runBankTest(void) {
    printf("bank test: a rider steers to hold x = 55 on the bank for 60 s (strafing into the wall)\n");
    SetRandomSeed(9); numBots = 1; focus = -1; headless = true; newMatch();
    int bad = 0;
    for (int side = -1; side <= 1; side += 2) for (int crouch = 0; crouch <= 1; crouch++) {
        float zs = -600;
        nbox = 0; boxCellLo = 1 << 30; npil = 0;
        Rider *p = freshRider(0, V3(side * 52.0f, terrainH(side * 52.0f, zs) + 0.02f, zs), V3(0, 0, -30), 0, true);
        int onBank = 0, total = 0, lateOn = 0, late = 0;
        for (int t = 1; t <= 60 * 60; t++) {
            float ax = fabsf(p->pos.x);
            p->yaw = side * Clamp((55.0f - ax) * -0.06f, -0.5f, 0.7f) * -1.0f;      // steer to keep x near 55: out when inside it, in when outside
            Input in = {1, (float)side, false, false, crouch != 0};
            stepRider(p, 0, in, SIM_DT);
            ax = fabsf(p->pos.x);
            total++; if (ax > BANK_X) onBank++;
            if (t > 30 * 60) { late++; if (ax > BANK_X) lateOn++; }
            if (p->pos.z < -9000) break;
        }
        float all = total ? 100.0f * onBank / total : 0, last = late ? 100.0f * lateOn / late : 0;
        bool ok = last < 90.0f;                                   // (this rider re-climbs the instant it is pushed off; a person needs a few seconds each time)
        printf("  %s wall%s: on the bank %.0f%% of the time overall, %.0f%% of the last 30 s -> %s\n",
               side < 0 ? "left " : "right", crouch ? " (crouching)" : "", all, last, ok ? "ok" : "FAIL");
        if (!ok) bad++;
    }
    {   // fall off after a long stay and ride back: the timer must have started again
        float zs = -600; nbox = 0; boxCellLo = 1 << 30; npil = 0;
        Rider *p = freshRider(0, V3(52.0f, terrainH(52.0f, zs) + 0.02f, zs), V3(0, 0, -30), 0, true);
        for (int t = 0; t < 10 * 60; t++) {                          // ten seconds holding the bank
            p->yaw = Clamp((55.0f - fabsf(p->pos.x)) * 0.06f, -0.5f, 0.7f);
            stepRider(p, 0, (Input){1, 1, false, false, true}, SIM_DT);
        }
        float held = p->bankT;
        int t = 0;
        while (t < 30 * 60 && (fabsf(p->pos.x) > BANK_X || p->bankOff < BANK_RESET)) {     // ride to the middle and stay a little while
            p->yaw = Clamp(-p->pos.x * 0.05f, -0.6f, 0.6f);
            stepRider(p, 0, (Input){1, 0, false, false, false}, SIM_DT); t++;
        }
        bool ok = held > 5 && p->bankT == 0;
        printf("  after %.1f s on the bank (timer %.1f s) then %.1f s away from it: timer now %.1f -> %s\n", 10.0f, held, t / 60.0f, p->bankT, ok ? "ok (fresh start)" : "FAIL");
        if (!ok) bad++;
    }
    printf("bank test: %s\n", bad ? "FAILED" : "PASSED");
    return bad ? 1 : 0;
}

// ---------------------------------------------------------------- solidity checks (online readiness)
// Is this rider somewhere it must never be? (inside a wall / post / spire / roof, below the ground, outside the canyon.)
// The tolerances are a few cm: collision leaves riders ~2 mm outside a face.
static float solidSlack = 0;           // test only: grow every solid by this much (used to keep test starts well clear of surfaces)
static const char *solidViolation(const Rider *r) {
    float x = r->pos.x, y = r->pos.y, z = r->pos.z;
    if (!isfinite(x + y + z + r->vel.x + r->vel.y + r->vel.z)) return "NaN or infinite state";
    float g = terrainH(x, z);
    if (y < g - 0.08f) return "below the terrain";
    if (fabsf(x) > CLAMP_X + 0.01f) return "outside the canyon wall";
    for (int i = 0; i < npil; i++) {
        float dx = x - pil[i].x, dz = z - pil[i].z, rr = pil[i].r + 0.7f - 0.05f + solidSlack;
        if (dx * dx + dz * dz < rr * rr && y < pil[i].base + pil[i].h - 0.05f && y > pil[i].base - 4) return "inside a spire";
    }
    float feet = y, head = y + 2.0f;
    for (int i = 0; i < nbox; i++) {
        const Box *b = &boxes[i];
        float dx = x - b->x, dz = z - b->z;
        if (dx * dx + dz * dz > (b->rad + RR + 2) * (b->rad + RR + 2)) continue;
        float lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
        float ex = b->hx + RR - 0.02f + solidSlack, ez = b->hz + RR - 0.02f + solidSlack;
        if (fabsf(lx) >= ex || fabsf(lz) >= ez) continue;
        float yb = g + b->lo, yt = g + boxTopOff(b, lx);
        if (b->lo > 1.5f) { if (!(feet >= yt - 1.2f || head <= yb + 0.02f)) return "inside a roof / ceiling"; }
        else if (feet < yt - 1.2f - 0.02f && head > yb + 0.02f) return b->kind == 2 ? "inside a post" : "inside a wall";
    }
    return NULL;
}

// Did the move a -> b (feet positions, one tick) pass THROUGH something solid without either end being inside it?
// (The end-of-tick check can't see a rider who skipped over a thin wall or a roof in one step.)
static const char *sweepViolation(Vector3 a, Vector3 b) {
    float mx = b.x - a.x, mz = b.z - a.z, len2 = mx * mx + mz * mz;
    for (int i = 0; i < npil; i++) {
        float rr = pil[i].r + 0.7f - 0.3f, ax = a.x - pil[i].x, az = a.z - pil[i].z, bx = b.x - pil[i].x, bz = b.z - pil[i].z;
        if (ax * ax + az * az < rr * rr || bx * bx + bz * bz < rr * rr || len2 < 1e-9f || ax * bx + az * bz >= 0) continue;   // (a pass ends on the far side; a graze doesn't)
        float t = Clamp(-(ax * mx + az * mz) / len2, 0, 1), cx = ax + mx * t, cz = az + mz * t;
        float ym = a.y + (b.y - a.y) * t;
        if (a.y >= pil[i].base + pil[i].h - 0.05f) continue;                          // fell onto the top and slid off: not a pass through
        if (cx * cx + cz * cz < rr * rr && ym < pil[i].base + pil[i].h - 0.05f && ym > pil[i].base - 4) return "went through a spire";
    }
    float ga = terrainH(a.x, a.z), gb = terrainH(b.x, b.z);
    for (int i = 0; i < nbox; i++) {
        const Box *k = &boxes[i];
        float ex = k->hx + RR - 0.3f, ez = k->hz + RR - 0.3f;
        float dax = a.x - k->x, daz = a.z - k->z, dbx = b.x - k->x, dbz = b.z - k->z;
        float reach = k->rad + RR + 1;
        if ((dax * dax + daz * daz > reach * reach) && (dbx * dbx + dbz * dbz > reach * reach) && len2 < 30 * 30) continue;
        float lax = dax * k->c + daz * k->s, laz = dax * k->s - daz * k->c, lbx = dbx * k->c + dbz * k->s, lbz = dbx * k->s - dbz * k->c;
        bool inA = fabsf(lax) < ex && fabsf(laz) < ez, inB = fabsf(lbx) < ex && fabsf(lbz) < ez;
        if (k->lo > 1.5f && inA && inB) {                                           // vertically through a ceiling / roof
            float ybA = ga + k->lo, ytA = ga + boxTopOff(k, lax), ybB = gb + k->lo, ytB = gb + boxTopOff(k, lbx);
            if (a.y + 2.0f <= ybA + 0.02f && b.y >= ytB - 1.2f) return "went up through a ceiling";
            if (a.y >= ytA - 1.2f && b.y + 2.0f <= ybB + 0.02f) return "went down through a roof";
        }
        if (inA || inB) continue;
        float ddx = lbx - lax, ddz = lbz - laz, tmin = -1e9f, tmax = 1e9f; bool hit = true;
        float ps[2] = {lax, laz}, ds[2] = {ddx, ddz}, es[2] = {ex, ez};
        for (int q = 0; q < 2; q++) {
            if (fabsf(ds[q]) < 1e-7f) { if (fabsf(ps[q]) >= es[q]) hit = false; continue; }
            float t1 = (-es[q] - ps[q]) / ds[q], t2 = (es[q] - ps[q]) / ds[q];
            if (t1 > t2) { float tt = t1; t1 = t2; t2 = tt; }
            if (t1 > tmin) tmin = t1;
            if (t2 < tmax) tmax = t2;
        }
        if (!hit) continue;
        float t0 = fmaxf(tmin, 0.0f), t1c = fminf(tmax, 1.0f);
        if (t1c - t0 < 1e-4f) continue;                                             // no real pass through the inside
        float tc = 0.5f * (t0 + t1c), yc = a.y + (b.y - a.y) * tc, gc = ga + (gb - ga) * tc;
        float lxc = lax + ddx * tc, yb = gc + k->lo, yt = gc + boxTopOff(k, lxc);
        if (k->lo <= 1.5f && (a.y + 1.0f >= ga + boxTopOff(k, lax) - 1.2f || b.y >= gb + boxTopOff(k, lbx) - 1.2f)) continue;   // mantled over the top (the game's 1.2 m step-up)
        if (k->lo > 1.5f && inB && b.y + 2.0f <= gb + k->lo + 0.05f) continue;                    // came in at the corner and the head bump put us under it: resolved
        if (k->lo > 1.5f && a.y >= ga + boxTopOff(k, lax) - 1.2f) continue;           // was standing on it (within the step-up) and ran off the side
        if (k->lo > 1.5f) { if (!(yc >= yt - 1.2f || yc + 2.0f <= yb + 0.02f) && b.y < gb + boxTopOff(k, lbx) - 1.2f) return "went through the edge of a roof"; }
        else if (yc < yt - 1.2f - 0.02f && yc + 2.0f > yb + 0.02f) return k->kind == 2 ? "went through a post" : "went through a wall";
    }
    return NULL;
}

typedef struct { const char *what; int count; float speed; float ang; int tick; char info[200]; } SolidFail;

// Random riders from every direction at every speed, ground and air, random inputs; every tick is checked.
static int runSolidTest(int scenarios) {
    printf("solidity fuzz: %d random rides from every angle and speed (obstacle windows rebuilt as in the real game)\n", scenarios);
    SetRandomSeed(getenv("SLOPE_SEED") ? (unsigned)atoi(getenv("SLOPE_SEED")) : 2024); numBots = 1; focus = -1; headless = true; newMatch();
    static const float speeds[] = {0, 8, 20, 35, 50, 70, 90, 120, 150, 180, 220, 260};
    int nsp = (int)(sizeof speeds / sizeof speeds[0]);
    SolidFail fails[24]; int nf = 0; long ticks = 0, skipped = 0, bad = 0;
    long perSpeedRuns[16] = {0}, perSpeedBad[16] = {0};
    for (int sc = 0; sc < scenarios; sc++) {
        float zc = -(frand(0, 1) * 8 * KL * 16 / 8 + 100);                    // anywhere in several laps' worth of course
        zc = -frand(100, 6000);
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(zc); buildPillars(zc);
        // pick what we aim at
        float tx, tz; int what = GetRandomValue(0, 9);
        if (what < 5 && nbox > 0) { Box *b = &boxes[GetRandomValue(0, nbox - 1)]; tx = b->x + frand(-b->hx, b->hx); tz = b->z + frand(-b->hz, b->hz); }
        else if (what < 7 && npil > 0) { Pillar *q = &pil[GetRandomValue(0, npil - 1)]; tx = q->x; tz = q->z; }
        else if (what < 8) { tx = (GetRandomValue(0, 1) ? 1 : -1) * frand(38, 62); tz = zc + frand(-60, 60); }   // the banks
        else { tx = frand(-40, 40); tz = zc + frand(-80, 80); }                // anywhere on the course (kickers, bumps)
        float ang = frand(0, 6.2832f), dist = frand(6, 90);
        float sx = Clamp(tx + cosf(ang) * dist, -CLAMP_X + 0.5f, CLAMP_X - 0.5f), sz = tz + sinf(ang) * dist;
        int si = GetRandomValue(0, nsp - 1); float speed = speeds[si] * frand(0.85f, 1.0f);
        bool air = GetRandomValue(0, 2) == 0;
        float gy = terrainH(sx, sz), sy = gy + 0.02f + (air ? frand(0.5f, 25) : 0);
        float hdg = atan2f(tx - sx, -(tz - sz));                                      // heading (yaw convention) towards the target
        if (GetRandomValue(0, 9) < 3) hdg = frand(0, 6.2832f); else hdg += frand(-0.5f, 0.5f);
        float vy = air ? frand(-90, 25) : 0;
        Rider *p = freshRider(0, V3(sx, sy, sz), V3(sinf(hdg) * speed, vy, -cosf(hdg) * speed), hdg, !air);
        ensureObstacles(p->pos.z); buildPillars(p->pos.z);                           // (the window where the ride starts, not where we aimed)
        solidSlack = 0.3f; bool badStart = solidViolation(p) != NULL; solidSlack = 0;
        if (badStart) { skipped++; continue; }                                       // (never start inside, or within 30 cm of, something)
        int pat = 0; float yawJit = frand(0, 0.5f); Input in = {1, 0, false, false, false};
        bool failed = false;
        for (int t = 0; t < 300 && !failed; t++) {
            if (t % 25 == 0) {                                                          // new "driver behaviour" every ~0.4 s
                pat = GetRandomValue(0, 5);
                in.fwd = GetRandomValue(0, 3) ? 1.0f : 0.0f; in.strafe = (float)GetRandomValue(-1, 1);
                in.crouch = GetRandomValue(0, 2) == 0; in.brake = GetRandomValue(0, 9) == 0;
                if (pat == 0) p->yaw = hdg; else if (pat == 1) p->yaw = frand(0, 6.2832f); else p->yaw += frand(-yawJit, yawJit);
            }
            in.jump = GetRandomValue(0, 14) == 0;
            if (pat == 2) p->yaw += 0.03f * in.strafe;                                  // carving
            if (pat == 3) p->yaw = atan2f(p->vel.x, -p->vel.z);                         // look where you are going
            ensureObstacles(p->pos.z); buildPillars(p->pos.z);
            Rider before = *p;
            stepRider(p, 0, in, SIM_DT);
            ticks++;
            const char *why = solidViolation(p);
            if (!why) why = sweepViolation(before.pos, p->pos);
            if (why) {
                failed = true; bad++; perSpeedBad[si]++;
                int k = 0; while (k < nf && strcmp(fails[k].what, why)) k++;
                if (k == nf && nf < 24) { fails[nf].what = why; fails[nf].count = 0; nf++; }
                if (k < nf) {
                    if (getenv("SLOPE_SOLIDDBG") && fails[k].count < 6 && !strcmp(why, "below the terrain")) printf("   [dbg] speed %.0f tick %d: after y %.3f terrain %.3f (gap %.3f) grounded %d (before grounded %d y %.3f terr %.3f) x %.2f z %.2f vel (%.1f,%.1f,%.1f)\n", speed, t, p->pos.y, terrainH(p->pos.x, p->pos.z), p->pos.y - terrainH(p->pos.x, p->pos.z), p->grounded, before.grounded, before.pos.y, terrainH(before.pos.x, before.pos.z), p->pos.x, p->pos.z, p->vel.x, p->vel.y, p->vel.z);
                    if (getenv("SLOPE_SOLIDDBG") && fails[k].count < 4 && (strstr(why, "went") || strstr(why, "spire") || strstr(why, "inside a wall") || strstr(why, "roof"))) {
                        if (strstr(why, "wall")) { dbgAll = true; { Rider rp = before; stepRider(&rp, 0, in, SIM_DT); } dbgAll = false; for (int q = 0; q < nbox; q++) { Box *b = &boxes[q]; float dx = before.pos.x - b->x, dz = before.pos.z - b->z, lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c; if (b->lo < 1.5f && fabsf(lx) < b->hx + RR + 4 && fabsf(lz) < b->hz + RR + 4) { Rider rp = before; dbgBox = b; printf("   [dbg] replay vs box %d (in f%.0f s%.0f j%d c%d):\n", q, in.fwd, in.strafe, in.jump, in.crouch); stepRider(&rp, 0, in, SIM_DT); dbgBox = NULL; printf("   [dbg] replay result (%.2f,%.2f,%.2f)\n", rp.pos.x, rp.pos.y, rp.pos.z); } } }
                        printf("   [dbg] %s: before (%.2f,%.2f,%.2f) -> after (%.2f,%.2f,%.2f) grounded %d->%d jumpLock %.2f\n", why, before.pos.x, before.pos.y, before.pos.z, p->pos.x, p->pos.y, p->pos.z, before.grounded, p->grounded, before.jumpLock);
                        for (int q = 0; q < nbox; q++) { Box *b = &boxes[q]; float dx = p->pos.x - b->x, dz = p->pos.z - b->z, lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
                            float dxo = before.pos.x - b->x, dzo = before.pos.z - b->z, lxo = dxo * b->c + dzo * b->s, lzo = dxo * b->s - dzo * b->c;
                            if ((fabsf(lx) < b->hx + RR + 3 && fabsf(lz) < b->hz + RR + 3) || (fabsf(lxo) < b->hx + RR + 3 && fabsf(lzo) < b->hz + RR + 3)) {
                                float g = terrainH(p->pos.x, p->pos.z), g0 = terrainH(before.pos.x, before.pos.z);
                                printf("   [dbg]   box %d kind %d lo %.1f hi %.1f crown %.2f hx %.2f hz %.2f | old l=(%.2f,%.2f) yb %.2f yt %.2f | new l=(%.2f,%.2f) yb %.2f yt %.2f\n", q, b->kind, b->lo, b->hi, b->crown, b->hx, b->hz, lxo, lzo, g0 + b->lo, g0 + boxTopOff(b, lxo), lx, lz, g + b->lo, g + boxTopOff(b, lx)); } }
                        for (int q = 0; q < npil; q++) { float dx = p->pos.x - pil[q].x, dz = p->pos.z - pil[q].z, dxo = before.pos.x - pil[q].x, dzo = before.pos.z - pil[q].z; if (dx*dx+dz*dz < 25 || dxo*dxo+dzo*dzo < 25) printf("   [dbg]   spire %d r %.2f at old d %.2f new d %.2f base %.2f h %.2f\n", q, pil[q].r, sqrtf(dxo*dxo+dzo*dzo), sqrtf(dx*dx+dz*dz), pil[q].base, pil[q].h); }
                    }
                    if (getenv("SLOPE_SOLIDDBG") && fails[k].count < 6 && strstr(why, "roof")) {
                        float g = terrainH(p->pos.x, p->pos.z);
                        for (int q = 0; q < nbox; q++) { Box *b = &boxes[q]; float dx = p->pos.x - b->x, dz = p->pos.z - b->z; float lx = dx * b->c + dz * b->s, lz = dx * b->s - dz * b->c;
                            if (fabsf(lx) < b->hx + RR && fabsf(lz) < b->hz + RR && b->lo > 1.5f) printf("   [dbg] roof box %d kind %d: l=(%.2f,%.2f) hx %.2f hz %.2f  yb %.2f yt %.2f  rider feet %.2f head %.2f ground %.2f (before: y %.2f vy %.1f grounded %d)\n", q, b->kind, lx, lz, b->hx, b->hz, g + b->lo, g + boxTopOff(b, lx), p->pos.y, p->pos.y + 2, g, before.pos.y, before.vel.y, before.grounded); }
                    }
                    if (fails[k].count++ == 0) {
                        fails[k].speed = speed; fails[k].ang = ang; fails[k].tick = t;
                        snprintf(fails[k].info, sizeof fails[k].info, "start (%.1f,%.1f,%.1f) v (%.1f,%.1f,%.1f) grounded %d -> before (%.2f,%.2f,%.2f) v (%.1f,%.1f,%.1f) after (%.2f,%.2f,%.2f) in{f%.0f s%.0f j%d c%d b%d}",
                                 sx, sy, sz, sinf(hdg) * speed, vy, -cosf(hdg) * speed, !air, before.pos.x, before.pos.y, before.pos.z, before.vel.x, before.vel.y, before.vel.z,
                                 p->pos.x, p->pos.y, p->pos.z, in.fwd, in.strafe, in.jump, in.crouch, in.brake);
                    }
                }
            }
            if (fabsf(p->pos.z - zc) > 250) break;                                      // (leave the loaded window: stop)
        }
        perSpeedRuns[si]++;
    }
    printf("  %ld rides (%ld skipped for starting inside a solid), %ld ticks checked, %ld violations\n", (long)scenarios - skipped, skipped, ticks, bad);
    printf("  violations by start speed:");
    for (int i = 0; i < nsp; i++) printf("  %.0f:%ld/%ld", speeds[i], perSpeedBad[i], perSpeedRuns[i]);
    printf("\n");
    for (int k = 0; k < nf; k++) printf("  %-28s x%d (e.g. speed %.0f, from %.0f deg, tick %d)\n    %s\n", fails[k].what, fails[k].count, fails[k].speed, fails[k].ang * 57.2958f, fails[k].tick, fails[k].info);
    printf("solidity fuzz: %s\n", bad ? "FAILED" : "PASSED");
    return bad ? 1 : 0;
}

// Two riders far apart must BOTH have obstacles loaded (the server used to load only around their average).
static int runMultiWinTest(void) {
    printf("multi-window obstacle test (riders far apart)\n");
    SetRandomSeed(1); numBots = 1; focus = -1; headless = true;
    int bad = 0;
    for (int gap = 200; gap <= 6000; gap += 400) {
        float zs[2] = {-100, -100 - (float)gap};
        float mean = (zs[0] + zs[1]) / 2;
        nbox = 0; boxCellLo = 1 << 30; ensureObstacles(mean);
        int oldNear[2] = {0, 0};
        for (int i = 0; i < nbox; i++) for (int q = 0; q < 2; q++) if (fabsf(boxes[i].z - zs[q]) < 120) oldNear[q]++;
        ensureObstaclesMulti(zs, 2);
        int near2[2] = {0, 0};
        for (int i = 0; i < nbox; i++) for (int q = 0; q < 2; q++) if (fabsf(boxes[i].z - zs[q]) < 120) near2[q]++;
        bool ok = near2[0] > 0 && near2[1] > 0;
        if (!ok) bad++;
        printf("  gap %4d m: average-only window had %d/%d boxes near the riders; per-rider windows have %d/%d (%d boxes total) %s\n",
               gap, oldNear[0], oldNear[1], near2[0], near2[1], nbox, ok ? "ok" : "FAIL");
    }
    printf("multi-window test: %s\n", bad ? "FAILED" : "PASSED");
    return bad ? 1 : 0;
}

static int runTestClient(const char *hostName, int port, float secs) {
    if (enet_initialize() != 0) return 1;
    ENetHost *host = enet_host_create(NULL, 1, 3, 0, 0);
    ENetAddress addr; addr.port = (enet_uint16)port;
    if (!host || enet_address_set_host(&addr, hostName) != 0) { fprintf(stderr, "cannot resolve %s\n", hostName); return 1; }
    uint32_t proto = getenv("SLOPE_PROTO") ? (uint32_t)atoi(getenv("SLOPE_PROTO")) : PROTO_VERSION;
    ENetPeer *peer = enet_host_connect(host, &addr, 3, proto);
    uint8_t *mbuf = NULL; uint32_t msize = 0, mhave = 0, mreq = 0; bool mdone = false; double mt0 = 0;       // SLOPE_MUSICTEST=1: download track 0 and compare it with the local file
    ENetEvent ev; bool connected = false;
    if (enet_host_service(host, &ev, 3000) > 0 && ev.type == ENET_EVENT_TYPE_CONNECT) connected = true;
    if (!connected) { printf("test client: could not connect to %s:%d\n", hostName, port); enet_peer_reset(peer); return 2; }
    if (getenv("SLOPE_PASSWORD")) sendMsg(peer, MSG_AUTH, (const uint8_t *)getenv("SLOPE_PASSWORD"), (int)strlen(getenv("SLOPE_PASSWORD")), true);
    unsigned why = 0;
    bool voted = false; int presentNow = 0, slot = -1, total = 0, snaps = 0, kills = 0; bool dropped = false; uint32_t lastTick = 0;
    Rider seen[MAXR]; memset(seen, 0, sizeof seen);
    float z0 = 0, zNow = 0; bool haveZ0 = false; double minPing = 1e9, maxPing = 0;
    enet_uint32 start = enet_time_get(), next = start; uint32_t cmdTick = 0;
    double mlast = 0, mprog = 0;
    while ((enet_time_get() - start) / 1000.0f < secs && !dropped) {
        if (mbuf && !mdone && ((double)enet_time_get() / 1000.0) - mlast >= 0.05) { mlast = ((double)enet_time_get() / 1000.0); if (mreq > mhave && mlast - mprog > 0.7) { mreq = mhave; mprog = mlast; } if (mreq < msize && mreq - mhave < 6u * RM_CHUNK) { uint8_t m[6] = {MSG_MUSIC_GET, 0, (uint8_t)mreq, (uint8_t)(mreq >> 8), (uint8_t)(mreq >> 16), (uint8_t)(mreq >> 24)}; enet_peer_send(peer, MUSIC_CHANNEL, enet_packet_create(m, 6, ENET_PACKET_FLAG_RELIABLE)); mreq += RM_CHUNK; } }      // (paced like the real client: one 16 KB chunk per 50 ms)
        while (enet_host_service(host, &ev, 1) > 0) {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                const uint8_t *d = ev.packet->data; int len = (int)ev.packet->dataLength;
                if (len >= 4 && d[0] == MSG_WELCOME) { slot = d[1]; total = d[2]; if (getenv("SLOPE_NAME")) { char nm[NAME_MAX + 1]; cleanName(nm, getenv("SLOPE_NAME"), 60); sendMsg(peer, MSG_NAME, (const uint8_t *)nm, (int)strlen(nm), true); }
                    if (getenv("SLOPE_SETBOTS")) { uint8_t nb = (uint8_t)atoi(getenv("SLOPE_SETBOTS")); sendMsg(peer, MSG_BOTS, &nb, 1, true); } }
                else if (len == 2 && d[0] == MSG_BOTS) { printf("test client: server says it runs %d bots\n", d[1]); }
                else if (len > 1 && d[0] == MSG_NAMES) { printf("test client: names:"); for (int q = 0; q < (len - 1) / (NAME_MAX + 1); q++) if (d[1 + q * (NAME_MAX + 1)]) printf(" [%d]=%.12s", q, d + 1 + q * (NAME_MAX + 1)); printf("\n"); }
                else if (len >= 5 && d[0] == MSG_MUSIC_INFO && getenv("SLOPE_MUSICTEST")) {
                    uint32_t full = (uint32_t)d[2] | (uint32_t)d[3] << 8 | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 24; msize = full < 3u << 20 ? full : 3u << 20; printf("test client: server offers %d tracks, track 0 is %u bytes (testing the first %u)\n", d[1], full, msize);
                    mbuf = (uint8_t *)malloc(msize); mt0 = ((double)enet_time_get() / 1000.0); mprog = mt0;
                }
                else if (len > 6 && d[0] == MSG_MUSIC_DATA && mbuf) {
                    uint32_t off = (uint32_t)d[2] | (uint32_t)d[3] << 8 | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 24; int n = len - 6;
                    if (off == mhave && off + (uint32_t)n <= msize) { memcpy(mbuf + off, d + 6, (size_t)n); mhave += (uint32_t)n; mprog = ((double)enet_time_get() / 1000.0); }
                    if (mhave == msize && !mdone) {
                        mdone = true; musicScan(); int same = 0;
                        if (nTracks > 0) { int ln = 0; unsigned char *lf = LoadFileData(trackPath[0], &ln); same = lf && ln >= (int)msize && memcmp(lf, mbuf, msize) == 0; if (lf) UnloadFileData(lf); }
                        if (strlen(getenv("SLOPE_MUSICTEST")) > 1) SaveFileData(getenv("SLOPE_MUSICTEST"), mbuf, (int)msize);      // (SLOPE_MUSICTEST=/some/file: keep the download so it can be compared)
                        printf("test client: music download complete: %u bytes in %.1f s (%.1f Mbit/s), identical to the local file: %s\n", msize, ((double)enet_time_get() / 1000.0) - mt0, msize * 8.0 / 1e6 / (((double)enet_time_get() / 1000.0) - mt0 + 1e-9), same ? "YES" : "NO");
                    }
                }
                else if (len == 11 && d[0] == MSG_MUSIC_NOW) { static int nn = 0; if (nn++ < 3) printf("test client: music clock: track %d, next %d, %u ms into a %u ms track\n", d[1] + 1, d[2] + 1, (unsigned)(d[3] | d[4] << 8 | d[5] << 16 | (uint32_t)d[6] << 24), (unsigned)(d[7] | d[8] << 8 | d[9] << 16 | (uint32_t)d[10] << 24)); }
                else if (len == 2 && d[0] == MSG_RULES) printf("server rules: w-off=%d christmas=%d\n", d[1] & 1, (d[1] >> 1) & 1);
                else if (len > 1 && d[0] == MSG_SNAP) {
                    Buf b = {(uint8_t *)d + 1, 0, len - 1, false};
                    uint32_t tick; int n, win; bool ov;
                    if (unpackSnapshot(&b, &tick, seen, &n, &ov, &win) && (int32_t)(tick - lastTick) > 0) {
                        lastTick = tick; snaps++; presentNow = 0; for (int q = 0; q < n; q++) if (seen[q].alive || seen[q].respawn < 1.0e8f) presentNow++;
                        if (slot >= 0 && slot < n) { zNow = seen[slot].pos.z; kills = seen[slot].kills; if (!haveZ0) { z0 = zNow; haveZ0 = true; } }
                    }
                }
                enet_packet_destroy(ev.packet);
            } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) { dropped = true; why = ev.data; }
        }
        enet_uint32 now = enet_time_get();
        if (slot >= 0 && getenv("SLOPE_VOTE") && !voted && (now - start) / 1000.0f >= (float)atoi(getenv("SLOPE_VOTE"))) { voted = true; sendMsg(peer, MSG_VOTE, NULL, 0, true); }   // (debug: vote after N seconds)
        if (now >= next && slot >= 0 && !getenv("SLOPE_SILENT")) {
            next += 16;
            float t = (now - start) / 1000.0f;
            UserCmd c = {{1.0f, 0.4f * sinf(t * 1.3f), false, fmodf(t, 3.0f) < 0.1f, false}, 0.0f, -0.25f, fmodf(t, 2.0f) < 0.05f, 0.0f};
            if (getenv("SLOPE_STRESS")) {                                         // debug: wild, aggressive driving (random yaw flicks, jumps, crouches, strafes, brakes)
                static float yaw = 0; static int pat = 0; static Input held = {1, 0, false, false, false};
                if (cmdTick % 20 == 0) { pat = GetRandomValue(0, 4); held.fwd = GetRandomValue(0, 3) ? 1.0f : 0.0f; held.strafe = (float)GetRandomValue(-1, 1); held.crouch = GetRandomValue(0, 2) == 0; held.brake = GetRandomValue(0, 12) == 0; if (pat == 0) yaw = frand(0, 6.2832f); }
                if (pat == 1) yaw += frand(-0.3f, 0.3f); else if (pat == 2) yaw += 0.04f * held.strafe; else if (pat == 3) yaw = frand(-1.5f, 1.5f);
                held.jump = GetRandomValue(0, 14) == 0;
                c.in = held; c.yaw = yaw; c.pitch = frand(-0.5f, 0.3f); c.fire = GetRandomValue(0, 30) == 0;
            }
            uint8_t body[32]; Buf w = {body, 0, sizeof body, false};
            packCmd(&w, ++cmdTick, &c);
            sendMsg(peer, MSG_CMD, body, w.n, false);
            double rtt = peer->roundTripTime; if (rtt < minPing) minPing = rtt; if (rtt > maxPing) maxPing = rtt;
        }
    }
    float used = (enet_time_get() - start) / 1000.0f;
    if (slot < 0 && dropped) { printf("test client: refused by the server: %s (code %u)\n", dcText(why), why); return 4; }
    if (slot >= 0 && dropped) printf("test client: dropped by the server: %s (code %u)\n", dcText(why), why);
    bool pass = slot >= 0 && !dropped && snaps >= used * 20 * 0.8f && haveZ0 && z0 - zNow > 30;   // (a kill + respawn can shorten the ride)
    printf("test client: slot %d of %d, %d snapshots in %.1f s (%.1f/s, expect 20), rode %.0f m downhill, kills %d, ping %.0f-%.0f ms, %s -> %s\n",
           slot, total, snaps, used, snaps / used, z0 - zNow, kills, minPing, maxPing, dropped ? "DROPPED" : "stayed connected", pass ? "PASSED" : "FAILED");
    printf("test client: %d riders shown on the scoreboard (players + bots)\n", presentNow);
    enet_peer_disconnect(peer, 0);
    for (int i = 0; i < 10; i++) enet_host_service(host, &ev, 20);
    enet_host_destroy(host); enet_deinitialize();
    return pass ? 0 : 3;
}

// ---------------------------------------------------------------- pause menu
static int menu = 0;              // 0 closed, 1 pause, 2 audio/settings, 3 title screen, 4 multiplayer (empty for now), 5 singleplayer setup
static bool fromTitle = false;    // settings were opened from the title screen (so Back returns there)
static int audioSel = 0, dragRow = -1, mouseSkip = 0, menuFocus = 0;
static bool crouchLatch = false;
static bool thirdPerson = false;          // F5: camera behind the rider (see yourself from behind)
static bool quitGame = false, needRelease = false;

static char pwBuf[48] = "";               // server password (typed each time, never saved to disk)
static bool pwFocus = false;
static char myName[NAME_MAX + 1] = "";            // the name typed on the Multiplayer screen (saved)
static bool nameFocus = false;

static char addrBuf[64] = "127.0.0.1";   // last server address typed in the Multiplayer screen

// ---- Emacs-style line editing for the text fields (address, password, name). Every field keeps a cursor.
static int curPos[3] = {-1, -1, -1};      // -1 = "at the end" until first used
static char killBuf[64] = "";             // what Ctrl+K / Ctrl+U / Ctrl+W last cut (Ctrl+Y pastes it)
static bool isWordCh(char c) { return isalnum((unsigned char)c) != 0; }
static int wordBack(const char *t, int c) { while (c > 0 && !isWordCh(t[c - 1])) c--; while (c > 0 && isWordCh(t[c - 1])) c--; return c; }
static int wordFwd(const char *t, int c) { int n = (int)strlen(t); while (c < n && !isWordCh(t[c])) c++; while (c < n && isWordCh(t[c])) c++; return c; }
static void fieldInsert(char *t, int tmax, int *c, const char *ins) {
    int n = (int)strlen(t);
    for (int k = 0; ins[k]; k++) {
        if (ins[k] < 33 || ins[k] >= 127 || n >= tmax) continue;
        memmove(t + *c + 1, t + *c, (size_t)(n - *c + 1)); t[(*c)++] = ins[k]; n++;
    }
}
static void fieldCut(char *t, int a, int b, int *c, bool keep) {      // remove [a,b)
    if (b <= a) return;
    if (keep) { int l = b - a; if (l > 63) l = 63; memcpy(killBuf, t + a, (size_t)l); killBuf[l] = 0; }
    memmove(t + a, t + b, strlen(t + b) + 1); *c = a;
}
// Returns -1 / +1 when the keys ask for the previous / next field (Ctrl+P / Ctrl+N / Up / Down), else 0.
static int fieldKeys(char *t, int tmax, int *c, bool editable) {
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL), alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
    int n = (int)strlen(t);
    if (*c < 0 || *c > n) *c = n;
    #define PRESSED(k) (IsKeyPressed(k) || IsKeyPressedRepeat(k))
    if (editable) {
        int ch;
        while ((ch = GetCharPressed()) > 0) {                                   // (Ctrl / Alt chords are commands, not text)
            if (ctrl || alt) continue;
            char one[2] = {ch >= 33 && ch < 127 ? (char)ch : 0, 0};
            if (one[0]) fieldInsert(t, tmax, c, one);
        }
    } else while (GetCharPressed() > 0) {}
    n = (int)strlen(t);
    if (PRESSED(KEY_LEFT) || (ctrl && PRESSED(KEY_B)) ) *c = (ctrl && IsKeyDown(KEY_LEFT) ) || alt ? wordBack(t, *c) : (*c > 0 ? *c - 1 : 0);
    if (PRESSED(KEY_RIGHT) || (ctrl && PRESSED(KEY_F))) *c = (ctrl && IsKeyDown(KEY_RIGHT)) || alt ? wordFwd(t, *c) : (*c < n ? *c + 1 : n);
    if (alt && PRESSED(KEY_B)) *c = wordBack(t, *c);
    if (alt && PRESSED(KEY_F)) *c = wordFwd(t, *c);
    if (IsKeyPressed(KEY_HOME) || (ctrl && IsKeyPressed(KEY_A))) *c = 0;
    if (IsKeyPressed(KEY_END) || (ctrl && IsKeyPressed(KEY_E))) *c = n;
    if (editable) {
        if (PRESSED(KEY_BACKSPACE)) { if (ctrl || alt) fieldCut(t, wordBack(t, *c), *c, c, true); else if (*c > 0) fieldCut(t, *c - 1, *c, c, false); }
        if (ctrl && PRESSED(KEY_W)) fieldCut(t, wordBack(t, *c), *c, c, true);
        if (PRESSED(KEY_DELETE) || (ctrl && PRESSED(KEY_D))) { if (ctrl && IsKeyDown(KEY_DELETE)) fieldCut(t, *c, wordFwd(t, *c), c, true); else if (*c < n) fieldCut(t, *c, *c + 1, c, false); }
        if (alt && PRESSED(KEY_D)) fieldCut(t, *c, wordFwd(t, *c), c, true);
        if (ctrl && IsKeyPressed(KEY_K)) fieldCut(t, *c, n, c, true);
        if (ctrl && IsKeyPressed(KEY_U)) fieldCut(t, 0, *c, c, true);
        if (ctrl && IsKeyPressed(KEY_Y)) fieldInsert(t, tmax, c, killBuf);
        if (ctrl && IsKeyPressed(KEY_V)) { const char *cb = GetClipboardText(); if (cb) fieldInsert(t, tmax, c, cb); }
    }
    #undef PRESSED
    if ((ctrl && IsKeyPressed(KEY_P)) || IsKeyPressed(KEY_UP)) return -1;
    if ((ctrl && IsKeyPressed(KEY_N)) || IsKeyPressed(KEY_DOWN)) return 1;
    return 0;
}
static float *volPtr(int i) { return i == 0 ? &volMaster : i == 1 ? &volAmbient : i == 2 ? &volPlayer : &volMusic; }
// ---- video / control settings (rows 3..7 of the settings screen)
enum { S_MASTER, S_AMBIENT, S_PLAYER, S_MUSIC, S_SENS, S_INVY, S_CROUCH, S_FOV, S_FPS, S_VSYNC, S_RES, S_WIN, S_SHOWFPS, S_REDUCE, S_COUNT };
static const char *const tabNames[3] = {"Audio", "Controls", "Video"};
static const int tabItems[3][7] = {{S_MASTER, S_AMBIENT, S_PLAYER, S_MUSIC, -1, -1, -1}, {S_SENS, S_INVY, S_CROUCH, -1, -1, -1, -1},
                                   {S_FOV, S_FPS, S_VSYNC, S_RES, S_WIN, S_SHOWFPS, S_REDUCE}};
static const char *const setLabels[S_COUNT] = {"Master volume", "Ambient", "Player sounds", "Music", "Mouse sensitivity", "Invert mouse Y", "Crouch",
                                               "Field of view", "FPS cap", "VSync", "Resolution", "Window", "Show FPS", "Reduce motion"};
static int setTab = 0;
static float sensMul = 1.0f;                                   // mouse sensitivity multiplier
static float fovBase = 92.0f;                                  // field of view (degrees) before the speed kick
static bool invertY = false, crouchToggle = false, showFps = true, reduceMotion = false;
static const int fpsOpts[] = {30, 60, 90, 120, 144, 165, 240, 0};   // 0 = unlimited
#define NFPS ((int)(sizeof fpsOpts / sizeof fpsOpts[0]))
static int fpsIdx = 4;
static bool vsyncOn = true;
static const int resOpts[][2] = {{960, 540}, {1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}};
#define NRES ((int)(sizeof resOpts / sizeof resOpts[0]))
static int wantW = 1280, wantH = 720;
static bool setIsSlider(int id) { return id <= S_SENS || id == S_FOV; }
static int tabCount(int t) { int n = 0; while (n < 7 && tabItems[t][n] >= 0) n++; return n; }
// Ambient and Player-sound volumes go up to 200%: 100% (the old maximum, and still the default) sits in the middle of the slider
static float volMax(int id) { return id == S_AMBIENT || id == S_PLAYER ? 2.0f : 1.0f; }
static float sliderGet(int id) { return id <= S_MUSIC ? *volPtr(id) / volMax(id) : id == S_SENS ? (sensMul - 0.1f) / 2.9f : (fovBase - 70.0f) / 50.0f; }
static void sliderSet(int id, float v) {
    v = Clamp(v, 0, 1);
    if (id <= S_MUSIC) { *volPtr(id) = v * volMax(id); if (fabsf(*volPtr(id) - 1.0f) < 0.025f) *volPtr(id) = 1.0f; }      // (a small snap to 100% so the default is easy to find)
    else if (id == S_SENS) sensMul = Clamp(roundf((0.1f + 2.9f * v) * 20.0f) / 20.0f, 0.1f, 3.0f);
    else fovBase = Clamp(roundf(70.0f + 50.0f * v), 70.0f, 120.0f);
}
static const char *setValueText(int id) {
    switch (id) {
        case S_MASTER: case S_AMBIENT: case S_PLAYER: case S_MUSIC: return TextFormat("%d%%", (int)roundf(*volPtr(id) * 100));
        case S_SENS: return TextFormat("x%.2f", sensMul);
        case S_INVY: return invertY ? "On" : "Off";
        case S_CROUCH: return crouchToggle ? "Toggle" : "Hold";
        case S_FOV: return TextFormat("%d", (int)fovBase);
        case S_FPS: return fpsOpts[fpsIdx] ? TextFormat("%d", fpsOpts[fpsIdx]) : "Unlimited";
        case S_VSYNC: return vsyncOn ? "On" : "Off";
        case S_RES: return IsWindowFullscreen() ? "(windowed only)" : TextFormat("%d x %d", GetScreenWidth(), GetScreenHeight());
        case S_WIN: return IsWindowFullscreen() ? "Fullscreen" : "Windowed";
        case S_SHOWFPS: return showFps ? "On" : "Off";
        default: return reduceMotion ? "On" : "Off";
    }
}
static const char *setHelp(int id) {
    switch (id) {
        case S_MUSIC: return nTracks ? "Background music (your .flac files)" : "Put .flac files next to the game to get a music playlist";
        case S_SENS: return "How far the view turns per mouse movement";
        case S_INVY: return "Move the mouse up to look down";
        case S_CROUCH: return "Hold: crouch while the key is down.  Toggle: press once to crouch, again to stand";
        case S_FOV: return "A wider view makes speed easier to read; a narrower one is calmer";
        case S_FPS: return "Frame rate limit (VSync may cap it at your monitor's refresh rate)";
        case S_VSYNC: return "Sync frames to the monitor: no tearing, slightly more delay";
        case S_RES: return "Window size (use Window below for fullscreen)";
        case S_REDUCE: return "No camera tilt, no landing bob, no extra field of view at speed";
        case S_SHOWFPS: return "The frame counter in the corner";
        case S_WIN: return "Same as F11";
        default: return "";
    }
}
static void applyVideo(void);
static void applyResolution(void);
static void setAdjust(int id, int dir) {                         // dir = -1 / +1: one step of whatever kind of setting this is
    if (setIsSlider(id)) { float st = id == S_FOV ? 1.0f / 50.0f : id == S_SENS ? 0.05f / 2.9f : 0.05f; sliderSet(id, roundf((sliderGet(id) + st * dir) / st) * st); return; }
    switch (id) {
        case S_INVY: invertY = !invertY; break;
        case S_CROUCH: crouchToggle = !crouchToggle; break;
        case S_FPS: fpsIdx = (fpsIdx + dir + NFPS) % NFPS; applyVideo(); break;
        case S_VSYNC: vsyncOn = !vsyncOn; applyVideo(); break;
        case S_RES: if (!IsWindowFullscreen()) {
            int cur = 0, best = 1 << 30;                               // the preset nearest the current window size, then step from it
            for (int k = 0; k < NRES; k++) { int dd = abs(resOpts[k][0] - GetScreenWidth()) + abs(resOpts[k][1] - GetScreenHeight()); if (dd < best) { best = dd; cur = k; } }
            if (best != 0 && dir > 0) cur = (cur + (resOpts[cur][0] < GetScreenWidth() ? 1 : 0)) % NRES;
            else if (best != 0 && dir < 0) cur = (cur - (resOpts[cur][0] > GetScreenWidth() ? 1 : 0) + NRES) % NRES;
            else cur = (cur + dir + NRES) % NRES;
            wantW = resOpts[cur][0]; wantH = resOpts[cur][1]; applyResolution();
        } break;
        case S_WIN: ToggleFullscreen(); break;
        case S_SHOWFPS: showFps = !showFps; break;
        case S_REDUCE: reduceMotion = !reduceMotion; break;
    }
}
static void setReset(int id) {
    switch (id) {
        case S_MASTER: case S_AMBIENT: case S_PLAYER: *volPtr(id) = 1.0f; break;
        case S_MUSIC: volMusic = 0.6f; break;
        case S_SENS: sensMul = 1.0f; break;
        case S_INVY: invertY = false; break;
        case S_CROUCH: crouchToggle = false; break;
        case S_FOV: fovBase = 92.0f; break;
        case S_FPS: fpsIdx = 4; applyVideo(); break;
        case S_VSYNC: vsyncOn = true; applyVideo(); break;
        case S_SHOWFPS: showFps = true; break;
        case S_REDUCE: reduceMotion = false; break;
        default: break;                                              // resolution / window: left as they are
    }
}
static void applyVideo(void) {
    if (!autoplay) SetTargetFPS(getenv("SLOPE_JOIN") ? 60 : fpsOpts[fpsIdx]);
    if (vsyncOn) SetWindowState(FLAG_VSYNC_HINT); else ClearWindowState(FLAG_VSYNC_HINT);
}
static void applyResolution(void) { if (!IsWindowFullscreen()) SetWindowSize(wantW, wantH); }
static void saveSettings(void) {
    if (autoplay) return;                       // debug/test runs never touch your saved settings
    FILE *f = fopen("slope-shooter.cfg", "w");
    if (f) { fprintf(f, "%.3f %.3f %.3f %s %s %.2f %d %d %d %d %d %d %d %d %d %.3f\n", volMaster, volAmbient, volPlayer, addrBuf[0] ? addrBuf : "127.0.0.1", myName[0] ? myName : "-", sensMul, fpsIdx, vsyncOn ? 1 : 0, IsWindowFullscreen() ? wantW : GetScreenWidth(), IsWindowFullscreen() ? wantH : GetScreenHeight(), (int)fovBase, invertY, crouchToggle, showFps, reduceMotion, volMusic); fclose(f); }
}
static void loadSettings(void) {
    FILE *f = fopen("slope-shooter.cfg", "r");
    if (!f) return;
    float a, b, c;
    char ad[64], nm[40] = "-";
    float sm = 1; int fi = 4, vs = 1, rw = 1280, rh = 720;
    int fv = 92, iy = 0, ct = 0, sf = 1, rm = 0;
    float mus = 0.6f;
    int got = fscanf(f, "%f %f %f %63s %39s %f %d %d %d %d %d %d %d %d %d %f", &a, &b, &c, ad, nm, &sm, &fi, &vs, &rw, &rh, &fv, &iy, &ct, &sf, &rm, &mus);
    if (got >= 16) volMusic = Clamp(mus, 0, 1);
    if (got >= 15) { fovBase = Clamp((float)fv, 70, 120); invertY = iy != 0; crouchToggle = ct != 0; showFps = sf != 0; reduceMotion = rm != 0; }
    if (got >= 6) sensMul = Clamp(sm, 0.1f, 3.0f);
    if (got >= 7) fpsIdx = (int)Clamp((float)fi, 0, NFPS - 1);
    if (got >= 8) vsyncOn = vs != 0;
    if (got >= 10) { wantW = (int)Clamp((float)rw, 640, 7680); wantH = (int)Clamp((float)rh, 360, 4320); }
    if (got >= 3) { volMaster = Clamp(a, 0, 1); volAmbient = Clamp(b, 0, 2); volPlayer = Clamp(c, 0, 2); }
    if (got >= 4) snprintf(addrBuf, sizeof addrBuf, "%s", ad);
    if (got >= 5 && strcmp(nm, "-")) cleanName(myName, nm, 39);
    fclose(f);
}
static void previewSound(void) {       // lets you hear master / player changes
    if (!audioOK) return;
    SetSoundVolume(sShot, 0.4f * volPlayer);
    PlaySound(sShot);
}
static void menuOpen(void) { menu = 1; menuFocus = 0; EnableCursor(); }
static void menuClose(void) {
    menu = 0; dragRow = -1;
    saveSettings();
    if (!autoplay) DisableCursor();
    mouseSkip = 2;                     // swallow the cursor-recentre jump
    needRelease = true;                // don't fire the railgun with the click that closed the menu
}

// ---------------------------------------------------------------- network client (joining a server)
// Local rider is always index 0 on the client (slot numbers are swapped via cidx), so all the single-player code
// (camera, HUD, audio) keeps working. Own movement is PREDICTED: we run the same stepRider the server runs, keep a
// history of sent inputs, and when a snapshot arrives we rewind to the server's state and replay the inputs it
// hasn't seen yet. Everyone else is drawn ~115 ms in the past, interpolated between snapshots.
static bool netMode = false;           // playing on a server (declared above)
static int netState = 0;               // 0 idle, 1 connecting, 2 in game
static int netSlot = 0, savedBots = 7, srvBots = 0;   // srvBots: bots the server currently runs
static char netStatus[96] = "";
static bool netStatusBad = false;
static ENetHost *cHost = NULL;
static ENetPeer *cPeer = NULL;
static enet_uint32 connectStart = 0, lastSnapMs = 0;
static uint32_t cmdSeq = 0, lastSnapTick = 0;
typedef struct { uint32_t seq; UserCmd c; } HistCmd;
static HistCmd hist[128];
typedef struct { uint32_t tick; int n; Vector3 pos[MAXR]; float yaw[MAXR], pitch[MAXR]; bool alive[MAXR], grounded[MAXR]; Vector3 vel[MAXR]; } SnapRec;
static SnapRec snapRing[32];
static int snapCount = 0;
static Vector3 errOff;                  // visual smoothing of prediction corrections
static float netPingMs = 0;
static double netErrSum = 0, netErrMax = 0; static long netErrN = 0;   // how far prediction was from the server's answer (m)
static long netEvShots = 0, netEvKills = 0;
static float netLoss = 0;               // debug: fraction of outgoing inputs to drop
static int cidx(int slot) { return slot == netSlot ? 0 : (slot == 0 ? netSlot : slot); }   // swaps 0 and netSlot (its own inverse)

static void applyNames(void) {                      // custom names onto the riders (locally, rider 0 is us and swaps places with our server slot)
    for (int s2 = 0; s2 < NR; s2++) { int i = netMode ? cidx(s2) : s2; R[i].name = nameTab[s2][0] ? nameTab[s2] : defName(s2); }
}
static void netTeardown(const char *msg, bool bad) {
    musicRemoteStop();                                           // (music downloaded from the server goes away with the connection)
    if (cPeer && netState) enet_peer_disconnect_now(cPeer, 0);
    if (cHost) { enet_host_flush(cHost); enet_host_destroy(cHost); cHost = NULL; }
    cPeer = NULL;
    if (netMode) numBots = savedBots;
    wOff = wOffLocal; xmasOn = xmasLocal;
    memset(nameTab, 0, sizeof nameTab);
    netMode = false; netState = 0; human[0] = false;
    snprintf(netStatus, sizeof netStatus, "%s", msg ? msg : ""); netStatusBad = bad;
}

static void netConnect(void) {
    static bool inited = false;
    if (!inited) { if (enet_initialize() != 0) { snprintf(netStatus, sizeof netStatus, "Networking failed to start"); netStatusBad = true; return; } inited = true; }
    char hostName[64]; snprintf(hostName, sizeof hostName, "%s", addrBuf);
    int port = DEFAULT_PORT;
    char *colon = strrchr(hostName, ':');
    if (colon) { port = atoi(colon + 1); *colon = 0; }
    if (!hostName[0]) snprintf(hostName, sizeof hostName, "127.0.0.1");
    ENetAddress addr; addr.port = (enet_uint16)port;
    cHost = enet_host_create(NULL, 1, 3, 0, 0);
    if (!cHost || enet_address_set_host(&addr, hostName) != 0) {
        if (cHost) { enet_host_destroy(cHost); cHost = NULL; }
        snprintf(netStatus, sizeof netStatus, "Can't find \"%s\"", hostName); netStatusBad = true; return;
    }
    cPeer = enet_host_connect(cHost, &addr, 3, getenv("SLOPE_PROTO") ? (uint32_t)atoi(getenv("SLOPE_PROTO")) : PROTO_VERSION);      // (SLOPE_PROTO: debug, pretend to be another version)
    netState = 1; connectStart = enet_time_get();
    snprintf(netStatus, sizeof netStatus, "Connecting to %s:%d ...", hostName, port); netStatusBad = false;
}

static void netApplyEvent(const uint8_t *d, int len) {
    int count = d[0], p = 1;
    for (int e = 0; e < count && p < len; e++) {
        if (d[p] == 1 && p + 26 <= len) {                            // shot
            int sh = cidx(d[p + 1] % MAXR); float f[6]; memcpy(f, d + p + 2, 24); p += 26;
            if (!isfinite(f[0] + f[1] + f[2] + f[3] + f[4] + f[5]) || sh >= NR) continue;
            Vector3 a = V3(f[0], f[1], f[2]), b = V3(f[3], f[4], f[5]);
            { Vector3 off = sub(nearImg(a, R[0].pos), a); a = add(a, off); b = add(b, off); }     // the shooter may be on another lap
            addBeam(a, b, R[sh].col); netEvShots++;
            for (int i = 0; i < 6; i++) emit(b, V3(frand(-5, 5), frand(0, 6), frand(-5, 5)), 0.4f, 0.15f, R[sh].col, true);
            playAt(sShot, a, sh == 0 ? 0.5f : 0.3f);
        } else if (d[p] == 2 && p + 3 <= len) {                      // kill
            int k = cidx(d[p + 1] % MAXR), v = cidx(d[p + 2] % MAXR); p += 3;
            if (k >= NR || v >= NR) continue;
            char msg[80]; snprintf(msg, 80, "%s  >>  %s", R[k].name, R[v].name); pushFeed(msg); netEvKills++;
            R[v].target = k;
            R[v].streak = 0;
            if (k != v && ++R[k].streak % STREAK_STEP == 0) streakMsg(k);
            burst(nearImg(R[v].pos, R[0].pos), R[v].col);
            if (v == 0 && audioOK) { SetSoundVolume(sDie, 0.45f * volPlayer); PlaySound(sDie); }
            if (k == 0 && v != 0) { hitMarker = 0.3f; if (audioOK) { SetSoundVolume(sKill, 0.35f * volPlayer); PlaySound(sKill); } }
        } else break;
    }
}

// Our own rider: rewind to the server's state, replay the inputs it hasn't applied yet (client-side prediction).
static void reconcileOwn(Rider *me, const Rider *sv, uint32_t ack, bool firstSnap) {
    bool wasAlive = me->alive;
    Vector3 before = me->pos;
    me->alive = sv->alive;
    me->cd = sv->cd;
    me->alone = sv->alone; me->bankT = sv->bankT; me->bankOff = sv->bankOff;
    if (!sv->alive || !wasAlive || firstSnap) { me->pos = sv->pos; me->vel = sv->vel; me->grounded = sv->grounded; me->jumpLock = sv->jumpLock; prevPos[0] = me->pos; errOff = V3(0, 0, 0); return; }
    me->pos = sv->pos; me->vel = sv->vel; me->grounded = sv->grounded; me->jumpLock = sv->jumpLock;
    float liveYaw = me->yaw, livePitch = me->pitch;
    if (cmdSeq - ack < 120) {
        replaying = true;
        for (uint32_t q = ack + 1; q <= cmdSeq; q++) {
            HistCmd *h = &hist[q & 127];
            if (h->seq != q) break;
            me->yaw = h->c.yaw; me->pitch = h->c.pitch;
            stepRider(me, 0, h->c.in, SIM_DT);
        }
        replaying = false;
    }
    me->yaw = liveYaw; me->pitch = livePitch;
    Vector3 err = sub(before, me->pos);
    { double e = Vector3Length(err); netErrSum += e; netErrN++; if (e > netErrMax) netErrMax = e; }
    if (Vector3Length(err) < 4.0f) errOff = add(errOff, err); else errOff = V3(0, 0, 0);   // small drift: glide, big jump: snap
    prevPos[0] = me->pos;
}
// The view glides from where prediction was to where it is now (errOff); never let that glide put the camera inside a wall.
static void clampErrOff(const Rider *me) {
    if (Vector3Length(errOff) < 0.001f) return;
    Rider t = *me; t.pos = add(me->pos, errOff);
    if (solidViolation(&t)) errOff = V3(0, 0, 0);
}

static void netOnSnapshot(const uint8_t *d, int len) {
    Buf b = {(uint8_t *)d, 0, len, false};
    uint32_t tick; int n, win; bool ov; Rider t[MAXR];
    memset(t, 0, sizeof t);
    if (!unpackSnapshot(&b, &tick, t, &n, &ov, &win)) return;
    uint32_t ack = r32(&b);
    if (b.bad || n != NR || (int32_t)(tick - lastSnapTick) <= 0) return;      // wrong size or out of order
    lastSnapTick = tick; lastSnapMs = enet_time_get();
    over = ov; winner = win >= 0 && win < NR ? cidx(win) : -1;
    SnapRec *sr = &snapRing[snapCount++ % 32];
    sr->tick = tick; sr->n = n;
    for (int s2 = 0; s2 < n; s2++) {
        int i = cidx(s2);
        sr->pos[i] = t[s2].pos; sr->vel[i] = t[s2].vel; sr->yaw[i] = t[s2].yaw; sr->pitch[i] = t[s2].pitch;
        sr->alive[i] = t[s2].alive; sr->grounded[i] = t[s2].grounded;
        R[i].voted = t[s2].voted; R[i].isHum = t[s2].isHum;
        if (t[s2].kills < R[i].kills) R[i].streak = 0;                  // (a new match)
        R[i].kills = t[s2].kills; R[i].deaths = t[s2].deaths; R[i].respawn = t[s2].respawn;
        R[i].aimAt = t[s2].aimAt >= 0 && t[s2].aimAt < n ? cidx(t[s2].aimAt) : -1;
        if (i != 0) { R[i].alive = t[s2].alive; R[i].grounded = t[s2].grounded; R[i].vel = t[s2].vel; R[i].cd = t[s2].cd; }
    }
    reconcileOwn(&R[0], &t[netSlot], ack, snapCount == 1);
}

// The server tick at which other riders are drawn right now (~115 ms behind our estimate of the server's clock).
static float netRenderTick(void) { return snapCount == 0 ? 0.0f : lastSnapTick + (enet_time_get() - lastSnapMs) * 0.06f - 7.0f; }

static void netInterpolate(void) {                  // place the other riders ~115 ms behind the newest snapshot
    if (snapCount == 0) return;
    float rt = netRenderTick();
    int have = snapCount < 32 ? snapCount : 32;
    // find the pair (a older, bb newer) around rt
    SnapRec *newest = &snapRing[(snapCount - 1) % 32], *a = newest, *bb = newest;
    for (int k = 1; k < have; k++) {
        SnapRec *c = &snapRing[(snapCount - 1 - k) % 32];
        if ((float)c->tick <= rt) { a = c; break; }
        bb = c; a = c;
    }
    float f = bb->tick == a->tick ? 1.0f : Clamp((rt - a->tick) / (float)(bb->tick - a->tick), 0, 1);
    for (int i = 1; i < NR; i++) {
        Vector3 p = bb->pos[i];
        float yaw = bb->yaw[i];
        if (a->alive[i] && bb->alive[i] && Vector3Distance(a->pos[i], bb->pos[i]) < 25) {
            p = Vector3Lerp(a->pos[i], bb->pos[i], f);
            yaw = a->yaw[i] + wrapPi(bb->yaw[i] - a->yaw[i]) * f;
        }
        R[i].pos = p; R[i].yaw = yaw; R[i].pitch = bb->pitch[i]; prevPos[i] = p;
    }
}

// ---------------------------------------------------------------- netcode simulation (--test-lagsim)
// A server rider and a predicting client rider in one process, joined by a simulated WAN: delay, jitter (which reorders),
// loss, clock drift between the two, and lag spikes that release a burst of packets. The client runs the real reconcile code.
// Every tick the server's rider, the client's predicted rider, and the client's camera are checked for being somewhere solid.
typedef struct { double at; uint32_t seq; UserCmd c; } PktCmd;
typedef struct { double at; uint32_t tick; Rider sv; uint32_t ack; } PktSnap;
typedef struct { float lat, jit, loss, drift, spike; const char *name; } NetCfg;

static float lagRnd(void) { return GetRandomValue(0, 100000) / 100000.0f; }

static int runLagSimTest(int perConfig) {
    printf("netcode simulation: %d rides per network condition, 25 s each; checked every tick for the server rider, the predicted rider and the camera\n", perConfig);
    SetRandomSeed(getenv("SLOPE_SEED") ? (unsigned)atoi(getenv("SLOPE_SEED")) : 777); numBots = 1; focus = -1; headless = true; newMatch();
    static const NetCfg cfgs[] = {
        {0, 0, 0, 0, 0, "ideal"},          {10, 2, 0, 0, 0, "LAN 10 ms"},      {30, 5, 0, 0, 0, "cable 30 ms"},
        {60, 15, 0.01f, 0, 0, "WAN 60 ms, 1% loss"}, {100, 30, 0.03f, 0.01f, 0, "WAN 100 ms +-30, 3% loss, clock +1%"},
        {150, 60, 0.05f, -0.015f, 0, "bad WAN 150 ms +-60, 5% loss, clock -1.5%"}, {250, 100, 0.10f, 0.02f, 0, "awful 250 ms +-100, 10% loss, clock +2%"},
        {400, 150, 0.20f, 0, 0, "terrible 400 ms +-150, 20% loss"}, {60, 10, 0.02f, 0, 700, "60 ms with a 0.7 s lag spike"},
        {120, 20, 0.02f, 0, 1500, "120 ms with a 1.5 s lag spike"}, {800, 200, 0.05f, 0, 0, "satellite 800 ms +-200"},
    };
    int ncfg = (int)(sizeof cfgs / sizeof cfgs[0]);
    static const float speeds[] = {0, 15, 35, 60, 90, 120, 160, 220};
    int totalBad = 0;
    for (int ci = 0; ci < ncfg; ci++) {
        const NetCfg *cf = &cfgs[ci];
        long srvBad = 0, cliBad = 0, camBad = 0, camRaw = 0, runs = 0, ticks = 0, snaps = 0, bigSnaps = 0;
        double errSum = 0, errMax = 0, worstSnap = 0; long errN = 0;
        char firstInfo[260] = ""; const char *firstWhat = NULL;
        for (int sc = 0; sc < perConfig; sc++) {
            // ---- a start state like the fuzz tests: aimed at something solid from a random angle at a random speed
            float zc = -frand(100, 6000);
            nbox = 0; boxCellLo = 1 << 30; multiN = -1; ensureObstacles(zc); buildPillars(zc);
            float tx, tz; int what = GetRandomValue(0, 9);
            if (what < 5 && nbox > 0) { Box *b = &boxes[GetRandomValue(0, nbox - 1)]; tx = b->x + frand(-b->hx, b->hx); tz = b->z + frand(-b->hz, b->hz); }
            else if (what < 7 && npil > 0) { Pillar *q = &pil[GetRandomValue(0, npil - 1)]; tx = q->x; tz = q->z; }
            else if (what < 8) { tx = (GetRandomValue(0, 1) ? 1 : -1) * frand(38, 62); tz = zc + frand(-60, 60); }
            else { tx = frand(-40, 40); tz = zc + frand(-80, 80); }
            float ang = frand(0, 6.2832f), dist = frand(15, 120);
            float sx = Clamp(tx + cosf(ang) * dist, -CLAMP_X + 0.5f, CLAMP_X - 0.5f), sz = tz + sinf(ang) * dist;
            float speed = speeds[GetRandomValue(0, 7)] * frand(0.85f, 1.0f);
            float hdg = atan2f(tx - sx, -(tz - sz)); if (GetRandomValue(0, 9) < 3) hdg = frand(0, 6.2832f); else hdg += frand(-0.4f, 0.4f);
            Rider S = *freshRider(0, V3(sx, terrainH(sx, sz) + 0.02f, sz), V3(sinf(hdg) * speed, 0, -cosf(hdg) * speed), hdg, true);
            ensureObstacles(S.pos.z); buildPillars(S.pos.z);
            solidSlack = 0.3f; bool badStart = solidViolation(&S) != NULL; solidSlack = 0;
            if (badStart) continue;
            Rider C = S; runs++;
            // ---- state
            memset(hist, 0, sizeof hist); cmdSeq = 0; errOff = V3(0, 0, 0);
            enum { MAXP = 4096 };
            static PktCmd up[MAXP]; static PktSnap down[MAXP]; int nup = 0, ndown = 0;
            uint32_t srvLast = 0, cliLastSnap = 0; UserCmd srvCmd; memset(&srvCmd, 0, sizeof srvCmd); srvCmd.yaw = hdg;
            bool gotFirst = false; uint32_t srvTick = 0;
            double tickMs = 1000.0 / 60.0, srvNext = 0, cliNext = 0, cliPeriod = tickMs / (1.0 + cf->drift);
            double spikeAt = cf->spike > 0 ? 3000 + lagRnd() * 6000 : -1, spikeEnd = spikeAt + cf->spike;
            int pat = 0; float yawJit = frand(0, 0.5f); Input in = {1, 0, false, false, false};
            float curYaw = hdg; uint32_t drvTick = 0;
            bool dead = false;
            for (double tm = 0; tm < 25000 && !dead; tm += 1.0) {
                // deliver what has arrived (spikes hold packets until the spike ends, then everything comes at once)
                bool held = spikeAt >= 0 && tm >= spikeAt && tm < spikeEnd;
                // -- server side
                for (int k = 0; k < nup; k++) if (up[k].at <= tm && !held) {
                    if ((int32_t)(up[k].seq - srvLast) > 0) { srvLast = up[k].seq; srvCmd = up[k].c; }
                    up[k] = up[--nup]; k--;
                }
                if (tm >= srvNext) {
                    srvNext += tickMs; srvTick++;
                    float zs[2] = {S.pos.z, C.pos.z}; ensureObstaclesMulti(zs, 2); buildPillarsMulti(zs, 2);
                    S.yaw = srvCmd.yaw; S.pitch = srvCmd.pitch;
                    Vector3 sBefore = S.pos;
                    stepRider(&S, 0, srvCmd.in, SIM_DT); ticks++;
                    const char *w = solidViolation(&S); if (!w) w = sweepViolation(sBefore, S.pos);
                    if (w) { srvBad++; dead = true; if (!firstWhat) { firstWhat = w; snprintf(firstInfo, sizeof firstInfo, "SERVER rider at (%.2f,%.2f,%.2f) v (%.0f,%.0f,%.0f) speed %.0f cfg '%s'", S.pos.x, S.pos.y, S.pos.z, S.vel.x, S.vel.y, S.vel.z, speed, cf->name); } }
                    if (srvTick % 3 == 0 && ndown < MAXP && lagRnd() >= cf->loss) {
                        PktSnap *ps = &down[ndown++]; ps->tick = srvTick; ps->sv = S; ps->ack = srvLast;
                        ps->at = tm + cf->lat + lagRnd() * cf->jit * 2 - cf->jit; if (ps->at < tm) ps->at = tm;
                    }
                }
                // -- client side
                for (int k = 0; k < ndown; k++) if (down[k].at <= tm && !held) {
                    PktSnap ps = down[k]; down[k] = down[--ndown]; k--;
                    if ((int32_t)(ps.tick - cliLastSnap) <= 0) continue;                    // out of order: ignored, as in the game
                    cliLastSnap = ps.tick; snaps++;
                    float zs[2] = {S.pos.z, C.pos.z}; ensureObstaclesMulti(zs, 2); buildPillarsMulti(zs, 2);
                    reconcileOwn(&C, &ps.sv, ps.ack, !gotFirst); gotFirst = true;
                    Vector3 d = sub(C.pos, ps.sv.pos); double e = Vector3Length(d);          // (how far the corrected state is from the server's old one is not an error)
                    (void)e;
                    const char *w = solidViolation(&C);
                    if (w) { cliBad++; dead = true; if (!firstWhat) { firstWhat = w; snprintf(firstInfo, sizeof firstInfo, "CLIENT after reconcile at (%.2f,%.2f,%.2f) v (%.0f,%.0f,%.0f) speed %.0f cfg '%s'", C.pos.x, C.pos.y, C.pos.z, C.vel.x, C.vel.y, C.vel.z, speed, cf->name); } }
                }
                if (tm >= cliNext && !dead) {
                    cliNext += cliPeriod; drvTick++;
                    // driver
                    if (drvTick % 25 == 1) {
                        pat = GetRandomValue(0, 5);
                        in.fwd = GetRandomValue(0, 3) ? 1.0f : 0.0f; in.strafe = (float)GetRandomValue(-1, 1);
                        in.crouch = GetRandomValue(0, 2) == 0; in.brake = GetRandomValue(0, 9) == 0;
                        if (pat == 0) curYaw = hdg; else if (pat == 1) curYaw = frand(0, 6.2832f); else curYaw += frand(-yawJit, yawJit);
                    }
                    in.jump = GetRandomValue(0, 14) == 0;
                    if (pat == 2) curYaw += 0.03f * in.strafe;
                    if (pat == 3) curYaw = atan2f(C.vel.x, -C.vel.z);
                    UserCmd c; memset(&c, 0, sizeof c); c.in = in; c.yaw = curYaw; c.pitch = -0.2f;
                    uint32_t seq = ++cmdSeq; hist[seq & 127] = (HistCmd){seq, c};
                    if (nup < MAXP && lagRnd() >= cf->loss) {
                        PktCmd *pc = &up[nup++]; pc->seq = seq; pc->c = c;
                        pc->at = tm + cf->lat + lagRnd() * cf->jit * 2 - cf->jit; if (pc->at < tm) pc->at = tm;
                    }
                    float zs[2] = {S.pos.z, C.pos.z}; ensureObstaclesMulti(zs, 2); buildPillarsMulti(zs, 2);
                    C.yaw = c.yaw; C.pitch = c.pitch;
                    Vector3 cBefore = C.pos;
                    stepRider(&C, 0, c.in, SIM_DT);
                    errOff = mul(errOff, expf(-12.0f * SIM_DT));
                    const char *w = solidViolation(&C); if (!w) w = sweepViolation(cBefore, C.pos);
                    if (w) { cliBad++; dead = true; if (!firstWhat) { firstWhat = w; snprintf(firstInfo, sizeof firstInfo, "CLIENT predicted at (%.2f,%.2f,%.2f) v (%.0f,%.0f,%.0f) speed %.0f cfg '%s'", C.pos.x, C.pos.y, C.pos.z, C.vel.x, C.vel.y, C.vel.z, speed, cf->name); } }
                    // camera: where the view is drawn
                    Rider cam = C; cam.pos = add(C.pos, errOff);
                    if (solidViolation(&cam)) camRaw++;
                    Vector3 keep = errOff; clampErrOff(&C);
                    cam.pos = add(C.pos, errOff);
                    if (solidViolation(&cam)) { camBad++; if (!firstWhat) { firstWhat = "camera inside a solid"; snprintf(firstInfo, sizeof firstInfo, "CAMERA at (%.2f,%.2f,%.2f) offset (%.2f,%.2f,%.2f) cfg '%s'", cam.pos.x, cam.pos.y, cam.pos.z, errOff.x, errOff.y, errOff.z, cf->name); } }
                    (void)keep;
                }
            }
            if (netErrN) { errSum += netErrSum; errN += netErrN; if (netErrMax > errMax) errMax = netErrMax; }
            netErrSum = 0; netErrN = 0; netErrMax = 0;
            (void)bigSnaps; (void)worstSnap;
        }
        int bad = (int)(srvBad + cliBad + camBad);
        printf("  %-46s %4ld rides %8ld ticks %6ld snapshots | mean correction %.3f m, worst %.1f m | violations: server %ld, predicted %ld, camera %ld (raw camera %ld) -> %s\n",
               cf->name, runs, ticks, snaps, errN ? errSum / errN : 0, errMax, srvBad, cliBad, camBad, camRaw, bad ? "FAIL" : "ok");
        if (bad) { printf("      first: %s: %s\n", firstWhat, firstInfo); totalBad += bad; }
    }
    printf("netcode simulation: %s\n", totalBad ? "FAILED" : "PASSED");
    return totalBad ? 1 : 0;
}

static void clientTick(void) {                      // one fixed step: send the input, predict our own movement
    gameTime += SIM_DT;
    Rider *me = &R[0];
    UserCmd c = cmds[0];
    c.viewTick = netRenderTick();                    // lag compensation: "this is the moment I was looking at"
    uint32_t seq = ++cmdSeq;
    hist[seq & 127] = (HistCmd){seq, c};
    if (cPeer && netState == 2 && !(netLoss > 0 && frand(0, 1) < netLoss)) {
        uint8_t body[32]; Buf w = {body, 0, sizeof body, false};
        packCmd(&w, seq, &c);
        sendMsg(cPeer, MSG_CMD, body, w.n, false);
    }
    me->cd -= SIM_DT;
    if (me->alive) {
        ensureObstacles(me->pos.z); buildPillars(me->pos.z);
        me->yaw = c.yaw; me->pitch = Clamp(c.pitch, -1.45f, 1.45f);
        stepRider(me, 0, c.in, SIM_DT);
        if (c.fire && !over && me->cd <= 0) me->cd = RAIL_CD;          // predicted; the server's snapshot is the truth
    }
}

static void netPoll(void) {
    if (!cHost) return;
    ENetEvent ev;
    while (cHost && enet_host_service(cHost, &ev, 0) > 0) {
        if (ev.type == ENET_EVENT_TYPE_CONNECT) {
            enet_peer_timeout(ev.peer, 32, 3000, 6000);
            enet_peer_throttle_configure(ev.peer, 5000, 2, 0);
            if (pwBuf[0]) sendMsg(ev.peer, MSG_AUTH, (const uint8_t *)pwBuf, (int)strlen(pwBuf), true);
        } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
            const uint8_t *d = ev.packet->data; int len = (int)ev.packet->dataLength;
            if (len >= 4 && d[0] == MSG_WELCOME && netState == 1) {
                netSlot = d[1] % MAXR; int total = d[2];
                if (total < 2 || total > MAXR || netSlot >= total) { enet_packet_destroy(ev.packet); netTeardown("Bad reply from the server", true); return; }
                savedBots = numBots; numBots = total - 1;
                newMatch();
                const char *tn = R[0].name; Color tc = R[0].col;                      // we are always index 0 locally
                R[0].name = R[netSlot].name; R[0].col = R[netSlot].col; R[netSlot].name = tn; R[netSlot].col = tc;
                for (int i = 0; i < MAXR; i++) human[i] = false;
                human[0] = true; netMode = true; netState = 2;
                cmdSeq = 0; lastSnapTick = 0; snapCount = 0; errOff = V3(0, 0, 0); memset(hist, 0, sizeof hist);
                netStatus[0] = 0; netStatusBad = false;
                memset(nameTab, 0, sizeof nameTab); applyNames();
                if (myName[0]) sendMsg(ev.peer, MSG_NAME, (const uint8_t *)myName, (int)strlen(myName), true);
                menuClose();
            } else if (netState == 2 && len > 1 && d[0] == MSG_SNAP) netOnSnapshot(d + 1, len - 1);
            else if (netState == 2 && len > 1 && d[0] == MSG_EVENT) netApplyEvent(d + 1, len - 1);
            else if (netState == 2 && len > 1 && d[0] == MSG_NAMES && (len - 1) % (NAME_MAX + 1) == 0) {
                int cnt = (len - 1) / (NAME_MAX + 1); if (cnt > MAXR) cnt = MAXR;
                for (int s2 = 0; s2 < cnt; s2++) cleanName(nameTab[s2], (const char *)d + 1 + s2 * (NAME_MAX + 1), NAME_MAX);
                applyNames();
            }
            else if (netState == 2 && len >= 2 && d[0] == MSG_MUSIC_INFO) { musicRemoteOnInfo(d + 1, len - 1); if (mRemote || rmPending) rmPeer = ev.peer; }
            else if (netState == 2 && len >= 11 && d[0] == MSG_MUSIC_NOW) musicRemoteOnNow(d + 1, len - 1, ev.peer);
            else if (netState == 2 && len > 6 && d[0] == MSG_MUSIC_DATA) musicRemoteOnData(d + 1, len - 1);
            else if (netState == 2 && len == 2 && d[0] == MSG_RULES) { wOff = d[1] & 1; xmasOn = (d[1] & 2) != 0; }
            else if (netState == 2 && len == 2 && d[0] == MSG_BOTS) srvBots = (int)Clamp((float)d[1], 0, (float)(NR - 1));
            enet_packet_destroy(ev.packet);
        } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
            bool was = netState == 2;
            netTeardown(was ? (ev.data ? dcText(ev.data) : "Lost connection to the server") : dcText(ev.data), true);
            menu = 4; if (!autoplay) EnableCursor();
            if (!was && ev.data == KICK_VERSION) {                       // UPDATER: too old for this server
                if (updAvailable()) { updState = UPD_ASK; updMsg[0] = 0; }
                else snprintf(netStatus, sizeof netStatus, "Version mismatch (this is a dev build: rebuild from source)");
            }
            return;
        }
    }
    if (cHost && netState == 1 && enet_time_get() - connectStart > 5000) netTeardown("Could not reach the server", true);
    if (cPeer && netState == 2) netPingMs = (float)cPeer->roundTripTime;
}

static int menuTop(int sh, int which) { return sh / 2 - (which == 1 ? (netMode ? 224 : 192) : which == 3 ? 215 : which == 2 ? 292 : 199); }
static Rectangle titleBtn(int i, int sw, int sh) { return (Rectangle){sw / 2 - 150.0f, menuTop(sh, 3) + 110.0f + i * 66, 300, 52}; }
static Rectangle botTrack(int sw, int sh) { return (Rectangle){sw / 2 - 130.0f, menuTop(sh, 3) + 190.0f, 260, 8}; }
static Rectangle botFree(int sw, int sh) { return (Rectangle){sw / 2 - 130.0f, menuTop(sh, 3) + 220.0f, 260, 36}; }
static Rectangle botStart(int sw, int sh) { return (Rectangle){sw / 2 - 150.0f, menuTop(sh, 3) + 262.0f, 300, 52}; }
static Rectangle botBack(int sw, int sh) { return (Rectangle){sw / 2 - 150.0f, menuTop(sh, 3) + 328.0f, 300, 52}; }
static bool botDrag = false;
static bool lanWas4 = false, lanFilled = false; static int lanSel = 0; static char lanAt[64] = "";
static Rectangle lanBtn(int sw, int sh) { return (Rectangle){sw / 2 + 170.0f - 190.0f, menuTop(sh, 3) + 132.0f, 190, 24}; }
static void lanStart(void) {
    static bool inited = false; if (!inited) { enet_initialize(); inited = true; }
    lanFilled = false; lanSel = 0; snprintf(lanAt, sizeof lanAt, "%s", addrBuf); lanScan(GetTime(), PROTO_VERSION);
}
static void lanFill(int i) {                                     // put the chosen LAN game into the address field
    if (i < 0 || i >= lanN) return;
    snprintf(addrBuf, sizeof addrBuf, "%s", lanGames[i].port == DEFAULT_PORT ? lanGames[i].ip : TextFormat("%s:%d", lanGames[i].ip, lanGames[i].port));
    snprintf(netStatus, sizeof netStatus, "%s%s: %d of %d players%s", lanGames[i].name[0] ? lanGames[i].name : lanGames[i].ip, lanGames[i].proto != PROTO_VERSION ? " (other version: Join will offer an update)" : "", lanGames[i].humans, lanGames[i].slots, lanGames[i].pw ? ", password needed" : "");
    netStatusBad = false; snprintf(lanAt, sizeof lanAt, "%s", addrBuf);
}
static Rectangle mpField(int sw, int sh) { return (Rectangle){sw / 2 - 170.0f, menuTop(sh, 3) + 160.0f, 340, 46}; }
static Rectangle mpPass(int sw, int sh) { return (Rectangle){sw / 2 - 170.0f, menuTop(sh, 3) + 236.0f, 340, 38}; }
static Rectangle mpName(int sw, int sh) { return (Rectangle){sw / 2 - 170.0f, menuTop(sh, 3) + 300.0f, 340, 34}; }
static Rectangle mpJoin(int sw, int sh) { return (Rectangle){sw / 2 - 150.0f, menuTop(sh, 3) + 362.0f, 300, 52}; }
static Rectangle mpBack(int sw, int sh) { return (Rectangle){sw / 2 - 150.0f, menuTop(sh, 3) + 422.0f, 300, 52}; }
static Rectangle botsRow(int sw, int sh, int part) {          // 0 label area, 1 minus, 2 plus (pause menu, online only)
    float y = menuTop(sh, 1) + 358.0f, x = sw / 2 - 150.0f;
    return part == 1 ? (Rectangle){x + 180, y, 36, 44} : part == 2 ? (Rectangle){x + 264, y, 36, 44} : (Rectangle){x, y, 300, 44};
}
static void askBots(int n) {
    n = (int)Clamp((float)n, 0, (float)(NR - 1));
    if (n == srvBots || !cPeer) return;
    uint8_t b = (uint8_t)n; sendMsg(cPeer, MSG_BOTS, &b, 1, true);
    srvBots = n;                                         // shown straight away; the server's reply confirms it
}
static Rectangle mainBtn(int i, int sw, int sh) { return (Rectangle){sw / 2 - 150.0f, menuTop(sh, 1) + 90.0f + i * 66, 300, 52}; }
static Rectangle audioRow(int i, int sw, int sh) { return (Rectangle){sw / 2 - 240.0f, menuTop(sh, 2) + 116.0f + i * 44, 480, 40}; }
static Rectangle tabRect(int t, int sw, int sh) { return (Rectangle){sw / 2 - 246.0f + t * 166.0f, menuTop(sh, 2) + 64.0f, 160, 34}; }
static Rectangle resetBtn(int sw, int sh) { return (Rectangle){sw / 2 - 240.0f, menuTop(sh, 2) + 116.0f + 7 * 44 + 8, 232, 44}; }
static Rectangle audioTrack(int i, int sw, int sh) { Rectangle r = audioRow(i, sw, sh); return (Rectangle){r.x + 190, r.y + 16, 200, 8}; }
static Rectangle backBtn(int sw, int sh) { return (Rectangle){sw / 2 + 8.0f, menuTop(sh, 2) + 116.0f + 7 * 44 + 8, 232, 44}; }

// "Exit to Menu": leaves the server if we're on one, abandons the match, shows the title screen.
static void goToTitle(void) {
    menuFocus = 0;
    if (netState) netTeardown("", false);
    newMatch();
    menu = 3; fromTitle = false; dragRow = -1;
    saveSettings();
    if (!autoplay) EnableCursor();
}

static void menuUpdate(int sw, int sh) {
    if (menu != 4) lanWas4 = false;
    if (!menu) return;
    Vector2 m = GetMousePosition();
    bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    if (menu == 3) {
        int act = -1;                                      // 0 singleplayer, 1 multiplayer, 2 settings, 3 exit (top to bottom)
        for (int i = 0; i < 4; i++) if (click && CheckCollisionPointRec(m, titleBtn(i, sw, sh))) act = i;
        if (IsKeyPressed(KEY_S)) act = 0;
        if (IsKeyPressed(KEY_M)) act = 1;
        if (IsKeyPressed(KEY_T)) act = 2;
        if (IsKeyPressed(KEY_E)) act = 3;
        { static Vector2 lm = {0, 0}; bool moved = m.x != lm.x || m.y != lm.y; lm = m;
          if (moved) for (int i = 0; i < 4; i++) if (CheckCollisionPointRec(m, titleBtn(i, sw, sh))) menuFocus = i;
          if (IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_TAB)) menuFocus = (menuFocus + 1) % 4;
          if (IsKeyPressed(KEY_UP)) menuFocus = (menuFocus + 3) % 4;
          if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE)) act = menuFocus; }
        if (act == 0) { menu = 5; botDrag = false; }
        else if (act == 1) menu = 4;
        else if (act == 2) { menu = 2; audioSel = 0; setTab = 0; fromTitle = true; }
        else if (act == 3) quitGame = true;
    } else if (menu == 5) {
        Rectangle t = botTrack(sw, sh);
        if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT) || IsKeyPressed(KEY_UP)) numBots = numBots < MAXBOTS ? numBots + 1 : MAXBOTS;
        if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT) || IsKeyPressed(KEY_DOWN)) numBots = numBots > 1 ? numBots - 1 : 1;
        if (click && CheckCollisionPointRec(m, (Rectangle){t.x - 14, t.y - 16, t.width + 28, t.height + 32})) botDrag = true;
        if (botDrag) {
            if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) numBots = 1 + (int)roundf(Clamp((m.x - t.x) / t.width, 0, 1) * (MAXBOTS - 1));
            else botDrag = false;
        }
        if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT) || IsKeyPressed(KEY_UP)) numBots = (int)Clamp((float)numBots + 1, 1, MAXBOTS);    // (keyboard: Left/Right or Up/Down change the bot count)
        if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT) || IsKeyPressed(KEY_DOWN)) numBots = (int)Clamp((float)numBots - 1, 1, MAXBOTS);
        if (IsKeyPressed(KEY_F) || (click && CheckCollisionPointRec(m, botFree(sw, sh)))) freeBots = !freeBots;
        if ((click && CheckCollisionPointRec(m, botStart(sw, sh))) || IsKeyPressed(KEY_S) || IsKeyPressed(KEY_ENTER)) { newMatch(); menuClose(); fromTitle = false; }
        if ((click && CheckCollisionPointRec(m, botBack(sw, sh))) || IsKeyPressed(KEY_B)) menu = 3;
    } else if (menu == 4) {                                   // multiplayer: type an address, press Enter / Join
        if (!lanWas4) { lanWas4 = true; if (netState == 0) lanStart(); }
        lanPoll(GetTime(), PROTO_VERSION);
        if (netState == 0 && !lanFilled && lanN > 0 && !strcmp(addrBuf, lanAt)) { lanFilled = true; lanSel = 0; lanFill(0); }      // found one and you haven't typed anything: ready to Join
        if (netState == 0 && ((click && CheckCollisionPointRec(m, lanBtn(sw, sh))) || IsKeyPressed(KEY_F5))) {
            if (lanN > 1 && !lanScanning(GetTime())) { lanSel = (lanSel + 1) % lanN; lanFill(lanSel); }       // several found: each press shows the next one
            else lanStart();                                                                               // none yet: look again
        }
        int fld = nameFocus ? 2 : pwFocus ? 1 : 0;                         // the field being typed in (Tab, Ctrl+N / Ctrl+P, Up / Down or a click switches)
        char *tb = fld == 2 ? myName : fld == 1 ? pwBuf : addrBuf; int tmax = fld == 2 ? NAME_MAX : fld == 1 ? 40 : 60;
        int move = IsKeyPressed(KEY_TAB) ? 1 : 0;
        if (netState == 0) {
            int req = fieldKeys(tb, tmax, &curPos[fld], true);
            if (req) move = req; 
        } else while (GetCharPressed() > 0) {}
        if (move != 0 && netState == 0) {                                // address -> password -> name (Tab wraps round; the others stop at the ends)
            int nf = fld + move;
            if (IsKeyPressed(KEY_TAB)) nf = (fld + 1) % 3; else nf = (int)Clamp((float)nf, 0, 2);
            pwFocus = nf == 1; nameFocus = nf == 2;
        }
        // a click puts the cursor where it landed
        { Rectangle fr[3] = {mpField(sw, sh), mpPass(sw, sh), mpName(sw, sh)};
          for (int q = 0; q < 3; q++) if (click && CheckCollisionPointRec(m, fr[q])) {
              pwFocus = q == 1; nameFocus = q == 2;
              char *tq = q == 2 ? myName : q == 1 ? pwBuf : addrBuf; int fs = q == 0 ? 24 : 22, best = (int)strlen(tq); float bd = 1e9f;
              for (int k = 0; k <= (int)strlen(tq); k++) {
                  char tmp[64]; memcpy(tmp, tq, (size_t)k); tmp[k] = 0;
                  int w = q == 1 ? 0 : MeasureText(tmp, fs); if (q == 1) { char st[64]; memset(st, '*', (size_t)k); st[k] = 0; w = MeasureText(st, fs); }
                  float d = fabsf(m.x - (fr[q].x + 14 + w)); if (d < bd) { bd = d; best = k; }
              }
              curPos[q] = best;
          } }
        if (netState == 0 && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || (click && CheckCollisionPointRec(m, mpJoin(sw, sh))))) netConnect();
        if (click && CheckCollisionPointRec(m, mpBack(sw, sh))) { if (netState == 1) netTeardown("", false); menu = 3; }
    } else if (menu == 1) {
        int act = -1;                                      // 0 resume, 1 audio, 2 exit to menu, 3 exit to desktop (top to bottom)
        for (int i = 0; i < 4; i++) if (click && CheckCollisionPointRec(m, mainBtn(i, sw, sh))) act = i;
        if (IsKeyPressed(KEY_R)) act = 0;
        if (IsKeyPressed(KEY_S)) act = 1;
        if (IsKeyPressed(KEY_M)) act = 2;
        if (IsKeyPressed(KEY_D)) act = 3;
        { static Vector2 lm = {0, 0}; bool moved = m.x != lm.x || m.y != lm.y; lm = m;               // keyboard focus: Up/Down/Tab move it, Enter/Space presses, hovering sets it
          if (moved) for (int i = 0; i < 4; i++) if (CheckCollisionPointRec(m, mainBtn(i, sw, sh))) menuFocus = i;
          if (IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_TAB)) menuFocus = (menuFocus + 1) % 4;
          if (IsKeyPressed(KEY_UP)) menuFocus = (menuFocus + 3) % 4;
          if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE)) act = menuFocus; }
        if (netMode) {
            if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT) || (click && CheckCollisionPointRec(m, botsRow(sw, sh, 2)))) askBots(srvBots + 1);
            if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT) || (click && CheckCollisionPointRec(m, botsRow(sw, sh, 1)))) askBots(srvBots - 1);
        }
        if (act == 0) menuClose();
        else if (act == 1) { menu = 2; audioSel = 0; setTab = 0; fromTitle = false; }
        else if (act == 2) goToTitle();
        else if (act == 3) quitGame = true;
    } else {
        // Keyboard: Up/Down move through the rows, Reset and Back; Left/Right change the value; Enter/Space press a button or flip a choice;
        // Tab / Shift+Tab / Q / E / PageUp / PageDown switch section. Mouse: hover, click, drag sliders, click a section tab.
        int nrow = tabCount(setTab), nfocus = nrow + 2, rowReset = nrow, rowBack = nrow + 1;
        static Vector2 lastM = {0, 0}; bool mouseMoved = m.x != lastM.x || m.y != lastM.y; lastM = m;
        bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        int tabMove = 0;
        if (IsKeyPressed(KEY_TAB)) tabMove = shift ? -1 : 1;
        if (IsKeyPressed(KEY_E) || IsKeyPressed(KEY_PAGE_DOWN)) tabMove = 1;
        if (IsKeyPressed(KEY_Q) || IsKeyPressed(KEY_PAGE_UP)) tabMove = -1;
        if (click) for (int t = 0; t < 3; t++) if (CheckCollisionPointRec(m, tabRect(t, sw, sh))) tabMove = t - setTab;
        if (tabMove != 0) { setTab = (setTab + tabMove + 3) % 3; if (tabMove > 1 || tabMove < -1) setTab = (int)Clamp((float)(setTab), 0, 2); audioSel = 0; dragRow = -1; nrow = tabCount(setTab); nfocus = nrow + 2; rowReset = nrow; rowBack = nrow + 1; }
        if (audioSel >= nfocus) audioSel = 0;
        if (IsKeyPressed(KEY_DOWN) || IsKeyPressedRepeat(KEY_DOWN)) audioSel = (audioSel + 1) % nfocus;
        if (IsKeyPressed(KEY_UP) || IsKeyPressedRepeat(KEY_UP)) audioSel = (audioSel + nfocus - 1) % nfocus;
        if (mouseMoved) for (int i = 0; i < nrow; i++) if (CheckCollisionPointRec(m, audioRow(i, sw, sh))) audioSel = i;
        if (mouseMoved && CheckCollisionPointRec(m, resetBtn(sw, sh))) audioSel = rowReset;
        if (mouseMoved && CheckCollisionPointRec(m, backBtn(sw, sh))) audioSel = rowBack;
        int dir = 0;
        if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT)) dir = 1;
        if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT)) dir = -1;
        bool activate = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE);
        int clickRow = -1;
        if (click) for (int i = 0; i < nrow; i++) if (CheckCollisionPointRec(m, audioRow(i, sw, sh))) { audioSel = i; clickRow = i; }
        bool doReset = false, doBack = false;
        if (click && CheckCollisionPointRec(m, resetBtn(sw, sh))) doReset = true;
        if (click && CheckCollisionPointRec(m, backBtn(sw, sh))) doBack = true;
        if (activate && audioSel == rowReset) doReset = true;
        if (activate && audioSel == rowBack) doBack = true;
        if (audioSel < nrow) {
            int id = tabItems[setTab][audioSel];
            if (clickRow >= 0 && !setIsSlider(id)) dir = (m.x < audioRow(clickRow, sw, sh).x + 240) ? -1 : 1;      // click the left / right half of a choice
            if (activate && !setIsSlider(id)) dir = 1;
            if (dir != 0) { setAdjust(id, dir); if (id <= S_PLAYER && id != S_AMBIENT) previewSound(); }
            if (click && clickRow >= 0 && setIsSlider(id)) {
                Rectangle t = audioTrack(clickRow, sw, sh);
                if (CheckCollisionPointRec(m, (Rectangle){t.x - 12, t.y - 14, t.width + 24, t.height + 28})) { dragRow = clickRow; sliderSet(id, (m.x - t.x) / t.width); }
            }
        }
        if (dragRow >= 0 && dragRow < nrow) {
            int id = tabItems[setTab][dragRow];
            if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) sliderSet(id, (m.x - audioTrack(dragRow, sw, sh).x) / audioTrack(dragRow, sw, sh).width);
            else { if (id <= S_PLAYER && id != S_AMBIENT) previewSound(); dragRow = -1; }
        } else dragRow = -1;
        if (doReset) for (int i = 0; i < nrow; i++) setReset(tabItems[setTab][i]);
        if (doBack || IsKeyPressed(KEY_B) || IsKeyPressed(KEY_BACKSPACE)) { menu = fromTitle ? 3 : 1; menuFocus = 0; saveSettings(); }
    }
    if (audioOK) SetMasterVolume(volMaster);
}

// The underlined letter is the hotkey: normally the first letter (idx 0).
static void drawLabelULAt(const char *text, int idx, int x, int y, int size, Color c) {
    DrawText(text, x, y, size, c);
    char pre[48]; snprintf(pre, sizeof pre, "%.*s", idx, text);
    char f[2] = {text[idx], 0};
    DrawRectangle(x + (idx ? MeasureText(pre, size) + (idx > 0 ? 0 : 0) : 0), y + size + 2, MeasureText(f, size), 3, c);
}
static void drawLabelUL(const char *text, int x, int y, int size, Color c) { drawLabelULAt(text, 0, x, y, size, c); }

// ---- UPDATER: the update dialog (drawn over whatever menu is open)
static Rectangle updBtn(int i, int n, int sw, int sh) { float w = 190, g = 20, x0 = sw / 2 - (n * w + (n - 1) * g) / 2; return (Rectangle){x0 + i * (w + g), sh / 2 + 52.0f, w, 46}; }
static int updButtons(const char **labels) {                      // labels for the current state; returns how many
    switch (updState) {
        case UPD_ASK: labels[0] = "Yes, update"; labels[1] = "No"; return 2;
        case UPD_RUN: labels[0] = "Cancel"; return 1;
        case UPD_READY: labels[0] = "Restart now"; labels[1] = "Later"; return 2;
        default: labels[0] = "OK"; return 1;
    }
}
static void updInput(int sw, int sh) {
    updPoll();
    const char *lb[2]; int n = updButtons(lb); int act = -1; Vector2 m = GetMousePosition(); bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    for (int i = 0; i < n; i++) if (click && CheckCollisionPointRec(m, updBtn(i, n, sw, sh))) act = i;
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_Y)) act = 0;
    if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_N)) act = n - 1;
    if (act < 0) return;
    if (updState == UPD_ASK) { if (act == 0) updStart(); else updState = UPD_NONE; }
    else if (updState == UPD_RUN) { updTouch("cancel"); updState = UPD_NONE; }
    else if (updState == UPD_READY) { if (act == 0) { updTouch("go"); quitGame = true; } else { updTouch("cancel"); updState = UPD_NONE; } }
    else updState = UPD_NONE;
}
static void updDraw(int sw, int sh) {
    if (updState == UPD_NONE) return;
    Color accent = {70, 220, 255, 255}, btn = {38, 52, 80, 255}, btnHot = {60, 90, 140, 255};
    DrawRectangle(0, 0, sw, sh, Fade(BLACK, 0.6f));
    Rectangle box = {sw / 2 - 290.0f, sh / 2 - 120.0f, 580, 240};
    DrawRectangleRec(box, (Color){20, 30, 50, 250}); DrawRectangleLinesEx(box, 2, accent);
    const char *title = updState == UPD_ASK ? "Your game is out of date" : updState == UPD_RUN ? "Updating..." : updState == UPD_READY ? "Update ready" : "Update problem";
    DrawText(title, sw / 2 - MeasureText(title, 30) / 2, (int)box.y + 20, 30, WHITE);
    const char *l1 = "", *l2 = "";
    if (updState == UPD_ASK) { l1 = "This server runs a newer version than you have."; l2 = "Download the latest version now? It takes a few seconds."; }
    else if (updState == UPD_RUN) { l1 = updMsg; l2 = "Your settings are kept."; }
    else if (updState == UPD_READY) { l1 = TextFormat("Version %s is downloaded and checked.", updMsg); l2 = "Restart to finish: the game closes and reopens by itself."; }
    else { l1 = updMsg; l2 = "You can also download the latest version from the project's GitHub releases page."; }
    DrawText(l1, sw / 2 - MeasureText(l1, 20) / 2, (int)box.y + 84, 20, (Color){220, 230, 245, 255});
    DrawText(l2, sw / 2 - MeasureText(l2, 16) / 2, (int)box.y + 116, 16, (Color){170, 190, 220, 255});
    const char *lb[2]; int n = updButtons(lb); Vector2 m = GetMousePosition();
    for (int i = 0; i < n; i++) {
        Rectangle b = updBtn(i, n, sw, sh); bool hot = CheckCollisionPointRec(m, b);
        DrawRectangleRec(b, hot ? btnHot : btn); DrawRectangleLinesEx(b, 2, hot ? accent : (Color){80, 100, 140, 255});
        DrawText(lb[i], (int)(b.x + b.width / 2) - MeasureText(lb[i], 24) / 2, (int)b.y + 10, 24, WHITE);
    }
}

static void menuDraw(int sw, int sh) {   // (drawLabelULAt is defined just above)
    if (!menu) return;
    Vector2 m = GetMousePosition();
    int cx = sw / 2;
    Color accent = {70, 220, 255, 255}, panel = {20, 30, 50, 240}, btn = {38, 52, 80, 255}, btnHot = {60, 90, 140, 255};
    DrawRectangle(0, 0, sw, sh, Fade(BLACK, menu >= 3 ? 0.62f : 0.5f));
    if (menu >= 3) {
        int top = menuTop(sh, 3), ph = menu == 3 ? 392 : menu == 5 ? 424 : menu == 4 ? 512 : 404;
        DrawRectangle(cx - 210, top, 420, ph, panel);
        DrawRectangleLinesEx((Rectangle){cx - 210.0f, (float)top, 420, (float)ph}, 2, accent);
        DrawText("SLOPE SHOOTER", cx - MeasureText("SLOPE SHOOTER", 40) / 2, top + 26, 40, WHITE);
        xmasTitle(cx, top + 6);                                      // XMAS
        if (updAvailable()) DrawText(GAME_VERSION, cx + 205 - MeasureText(GAME_VERSION, 14), top + ph - 20, 14, (Color){120, 140, 170, 255});      // UPDATER: which release this is
        DrawRectangle(cx - 60, top + 76, 120, 3, accent);
        if (menu == 3) {
            const char *labels[4] = {"Singleplayer", "Multiplayer", "Settings", "Exit"};
            int ul[4] = {0, 0, 2, 0};                  // Settings: its S is taken by Singleplayer, so T is its key
            for (int i = 0; i < 4; i++) {
                Rectangle b = titleBtn(i, sw, sh);
                bool hot = CheckCollisionPointRec(m, b) || menuFocus == i;
                DrawRectangleRec(b, hot ? btnHot : btn);
                DrawRectangleLinesEx(b, 2, hot ? accent : (Color){80, 100, 140, 255});
                drawLabelULAt(labels[i], ul[i], cx - MeasureText(labels[i], 28) / 2, (int)b.y + 11, 28, WHITE);
            }
        } else if (menu == 5) {
            DrawText("SINGLEPLAYER", cx - MeasureText("SINGLEPLAYER", 26) / 2, top + 100, 26, WHITE);
            DrawText("Bots", cx - 130, top + 146, 22, WHITE);
            const char *cnt = TextFormat("%d", numBots);
            DrawText(cnt, cx + 130 - MeasureText(cnt, 40), top + 138, 40, accent);
            Rectangle t = botTrack(sw, sh);
            float f = (numBots - 1) / (float)(MAXBOTS - 1);
            DrawRectangleRec(t, (Color){10, 16, 28, 255});
            DrawRectangle((int)t.x, (int)t.y, (int)(t.width * f), (int)t.height, accent);
            DrawCircle((int)(t.x + t.width * f), (int)(t.y + t.height / 2), 10, WHITE);
            DrawText("1", (int)t.x - 4, (int)t.y + 18, 14, (Color){170, 190, 220, 255});
            DrawText(TextFormat("%d", MAXBOTS), (int)(t.x + t.width) - MeasureText(TextFormat("%d", MAXBOTS), 14) + 4, (int)t.y + 18, 14, (Color){170, 190, 220, 255});
            { Rectangle fr = botFree(sw, sh); bool hot = CheckCollisionPointRec(m, fr);
              Rectangle bx = {fr.x, fr.y + 4, 18, 18};
              DrawRectangleRec(bx, (Color){10, 16, 28, 255}); DrawRectangleLinesEx(bx, 2, hot ? accent : (Color){80, 100, 140, 255});
              if (freeBots) DrawRectangle((int)bx.x + 4, (int)bx.y + 4, 10, 10, accent);
              drawLabelULAt("Free-roaming bots", 0, (int)fr.x + 28, (int)fr.y + 3, 20, WHITE);
              DrawText("no catch-up: they lap you, you lap them", (int)fr.x, (int)fr.y + 26, 12, (Color){170, 190, 220, 255}); }
            const char *lb[2] = {"Start", "Back"};
            for (int i = 0; i < 2; i++) {
                Rectangle b = i ? botBack(sw, sh) : botStart(sw, sh);
                bool hot = CheckCollisionPointRec(m, b);
                DrawRectangleRec(b, hot ? btnHot : btn);
                DrawRectangleLinesEx(b, 2, hot ? accent : (Color){80, 100, 140, 255});
                drawLabelUL(lb[i], cx - MeasureText(lb[i], 28) / 2, (int)b.y + 11, 28, WHITE);
            }
            { const char *hint = "Left/Right bots   F free-roaming   Enter start   Esc back"; DrawText(hint, cx - MeasureText(hint, 13) / 2, top + ph - 20, 13, (Color){150, 170, 200, 255}); }
        } else {
            DrawText("MULTIPLAYER", cx - MeasureText("MULTIPLAYER", 26) / 2, top + 96, 26, WHITE);
            DrawText("Server address", cx - 170, top + 138, 16, (Color){170, 190, 220, 255});
            {   Rectangle lb = lanBtn(sw, sh); bool hot = netState == 0 && CheckCollisionPointRec(m, lb);
                bool scanning = lanScanning(GetTime());
                const char *lt = lanN == 0 ? (scanning ? "Looking for LAN games..." : "Find LAN games (F5)") : TextFormat("LAN: %s %d/%d%s", lanGames[lanSel % lanN].name[0] ? lanGames[lanSel % lanN].name : lanGames[lanSel % lanN].ip, lanGames[lanSel % lanN].humans, lanGames[lanSel % lanN].slots, lanN > 1 ? "  next >>" : "");
                DrawRectangleRec(lb, hot ? btnHot : btn); DrawRectangleLinesEx(lb, 1, hot ? accent : (Color){80, 100, 140, 255});
                DrawText(lt, (int)(lb.x + lb.width / 2) - MeasureText(lt, 14) / 2, (int)lb.y + 5, 14, lanN ? accent : WHITE); }
            Rectangle fld = mpField(sw, sh);
            DrawRectangleRec(fld, (Color){10, 16, 28, 255});
            DrawRectangleLinesEx(fld, 2, (pwFocus || nameFocus) ? (Color){80, 100, 140, 255} : accent);
            DrawText(addrBuf, (int)fld.x + 12, (int)fld.y + 11, 24, WHITE);
            if (netState == 0 && !pwFocus && !nameFocus && ((int)(GetTime() * 2) & 1)) { char tmp[64]; int cc = (curPos[0] < 0 || curPos[0] > (int)strlen(addrBuf)) ? (int)strlen(addrBuf) : curPos[0]; memcpy(tmp, addrBuf, (size_t)cc); tmp[cc] = 0; DrawRectangle((int)fld.x + 14 + MeasureText(tmp, 24), (int)fld.y + 9, 3, 28, accent); }
            DrawText("Password (if the server has one)", cx - 170, top + 214, 14, (Color){170, 190, 220, 255});
            Rectangle pf = mpPass(sw, sh);
            DrawRectangleRec(pf, (Color){10, 16, 28, 255});
            DrawRectangleLinesEx(pf, 2, pwFocus ? accent : (Color){80, 100, 140, 255});
            char stars[48]; int pn = (int)strlen(pwBuf); for (int q = 0; q < pn; q++) stars[q] = '*'; stars[pn] = 0;
            DrawText(stars, (int)pf.x + 12, (int)pf.y + 8, 22, WHITE);
            if (netState == 0 && pwFocus && ((int)(GetTime() * 2) & 1)) { int cc = (curPos[1] < 0 || curPos[1] > pn) ? pn : curPos[1]; char tmp[48]; memcpy(tmp, stars, (size_t)cc); tmp[cc] = 0; DrawRectangle((int)pf.x + 14 + MeasureText(tmp, 22), (int)pf.y + 6, 3, 26, accent); }
            DrawText("Your name (optional)", cx - 170, top + 282, 14, (Color){170, 190, 220, 255});
            Rectangle nf = mpName(sw, sh);
            DrawRectangleRec(nf, (Color){10, 16, 28, 255});
            DrawRectangleLinesEx(nf, 2, nameFocus ? accent : (Color){80, 100, 140, 255});
            DrawText(myName, (int)nf.x + 12, (int)nf.y + 6, 22, WHITE);
            if (netState == 0 && nameFocus && ((int)(GetTime() * 2) & 1)) { char tmp[40]; int cc = (curPos[2] < 0 || curPos[2] > (int)strlen(myName)) ? (int)strlen(myName) : curPos[2]; memcpy(tmp, myName, (size_t)cc); tmp[cc] = 0; DrawRectangle((int)nf.x + 14 + MeasureText(tmp, 22), (int)nf.y + 4, 3, 26, accent); }
            if (netStatus[0]) DrawText(netStatus, cx - MeasureText(netStatus, 18) / 2, top + 340, 18, netStatusBad ? (Color){255, 120, 110, 255} : accent);
            for (int i = 0; i < 2; i++) {
                Rectangle bt = i ? mpBack(sw, sh) : mpJoin(sw, sh);
                bool hot = CheckCollisionPointRec(m, bt);
                DrawRectangleRec(bt, hot ? btnHot : btn);
                DrawRectangleLinesEx(bt, 2, hot ? accent : (Color){80, 100, 140, 255});
                const char *lb = i ? "Back" : (netState == 1 ? "Connecting..." : "Join");
                DrawText(lb, cx - MeasureText(lb, 28) / 2, (int)bt.y + 11, 28, WHITE);
            }
            const char *hint = "Enter = join   Tab = next field   F5 = find LAN games   Esc = back";
            DrawText(hint, cx - MeasureText(hint, 14) / 2, top + 482, 14, (Color){170, 190, 220, 255});
        }
    } else if (menu == 1) {
        int top = menuTop(sh, 1);
        int pH = netMode ? 448 : 384;
        DrawRectangle(cx - 210, top, 420, pH, panel);
        DrawRectangleLinesEx((Rectangle){cx - 210.0f, (float)top, 420, (float)pH}, 2, accent);
        DrawText("PAUSED", cx - MeasureText("PAUSED", 36) / 2, top + 28, 36, WHITE);
        const char *labels[4] = {"Resume", "Settings", "Exit to Menu", "Exit to Desktop"};
        int ul[4] = {0, 0, 8, 8};                      // hotkeys R, S, M, D (the M of Menu, the D of Desktop)
        for (int i = 0; i < 4; i++) {
            Rectangle b = mainBtn(i, sw, sh);
            bool hot = CheckCollisionPointRec(m, b) || menuFocus == i;
            DrawRectangleRec(b, hot ? btnHot : btn);
            DrawRectangleLinesEx(b, 2, hot ? accent : (Color){80, 100, 140, 255});
            drawLabelULAt(labels[i], ul[i], cx - MeasureText(labels[i], 28) / 2, (int)b.y + 11, 28, WHITE);
        }
        if (netMode) {                                  // server bot count (any player can change it; takes effect for everyone)
            Rectangle row = botsRow(sw, sh, 0);
            DrawText("Server bots", (int)row.x, (int)row.y + 12, 22, WHITE);
            for (int q = 1; q <= 2; q++) {
                Rectangle b = botsRow(sw, sh, q); bool hot = CheckCollisionPointRec(m, b);
                DrawRectangleRec(b, hot ? btnHot : btn);
                DrawRectangleLinesEx(b, 2, hot ? accent : (Color){80, 100, 140, 255});
                const char *g = q == 1 ? "-" : "+";
                DrawText(g, (int)(b.x + b.width / 2) - MeasureText(g, 28) / 2, (int)b.y + 8, 28, WHITE);
            }
            const char *num = TextFormat("%d", srvBots);
            DrawText(num, (int)(row.x + 240) - MeasureText(num, 26) / 2, (int)row.y + 9, 26, accent);
            const char *hint = "Left / Right arrows also work";
            DrawText(hint, cx - MeasureText(hint, 14) / 2, (int)row.y + 52, 14, (Color){170, 190, 220, 255});
        }
    } else {
        int top = menuTop(sh, 2);
        int ph = 116 + 7 * 44 + 8 + 44 + 48;
        DrawRectangle(cx - 270, top, 540, ph, panel);
        DrawRectangleLinesEx((Rectangle){cx - 270.0f, (float)top, 540, (float)ph}, 2, accent);
        { const char *tt = "SETTINGS"; DrawText(tt, cx - MeasureText(tt, 30) / 2, top + 18, 30, WHITE); }
        for (int t = 0; t < 3; t++) {                                       // the section tabs
            Rectangle tr = tabRect(t, sw, sh); bool on = t == setTab, hv = CheckCollisionPointRec(m, tr);
            DrawRectangleRec(tr, on ? Fade(accent, 0.30f) : (hv ? btnHot : btn));
            DrawRectangleLinesEx(tr, 2, on ? accent : (Color){80, 100, 140, 255});
            DrawText(tabNames[t], (int)(tr.x + tr.width / 2) - MeasureText(tabNames[t], 20) / 2, (int)tr.y + 7, 20, on ? WHITE : (Color){170, 190, 220, 255});
        }
        int nrow = tabCount(setTab);
        for (int i = 0; i < nrow; i++) {
            int id = tabItems[setTab][i];
            Rectangle row = audioRow(i, sw, sh), t = audioTrack(i, sw, sh);
            if (audioSel == i) { DrawRectangleRec(row, Fade(accent, 0.14f)); DrawRectangleLinesEx(row, 2, Fade(accent, 0.8f)); }
            DrawText(setLabels[id], (int)row.x + 14, (int)row.y + 9, 20, WHITE);
            if (setIsSlider(id)) {
                float v = sliderGet(id);
                DrawRectangleRec(t, (Color){10, 16, 28, 255});
                DrawRectangle((int)t.x, (int)t.y, (int)(t.width * v), (int)t.height, accent);
                if (volMax(id) > 1.0f) DrawRectangle((int)(t.x + t.width / volMax(id)) - 1, (int)t.y - 3, 2, (int)t.height + 6, (Color){170, 190, 220, 255});   // the 100% mark
                DrawCircle((int)(t.x + t.width * v), (int)(t.y + t.height / 2), 9, WHITE);
                const char *vt = setValueText(id);
                DrawText(vt, (int)(row.x + row.width - 14 - MeasureText(vt, 20)), (int)row.y + 9, 20, WHITE);
            } else {
                const char *val = setValueText(id);
                Color vc = (id == S_RES && IsWindowFullscreen()) ? (Color){130, 140, 160, 255} : accent;
                DrawText("<", (int)row.x + 230, (int)row.y + 9, 20, (Color){170, 190, 220, 255});
                DrawText(val, (int)(row.x + 350 - MeasureText(val, 20) / 2), (int)row.y + 9, 20, vc);
                DrawText(">", (int)(row.x + 470 - MeasureText(">", 20)), (int)row.y + 9, 20, (Color){170, 190, 220, 255});
            }
        }
        for (int q = 0; q < 2; q++) {
            Rectangle b = q ? backBtn(sw, sh) : resetBtn(sw, sh); bool foc = audioSel == nrow + q, hv = CheckCollisionPointRec(m, b);
            DrawRectangleRec(b, (foc || hv) ? btnHot : btn);
            DrawRectangleLinesEx(b, 2, (foc || hv) ? accent : (Color){80, 100, 140, 255});
            const char *lb = q ? "Back" : "Reset section";
            DrawText(lb, (int)(b.x + b.width / 2) - MeasureText(lb, 22) / 2, (int)b.y + 11, 22, WHITE);
        }
        { const char *hp = audioSel < nrow ? setHelp(tabItems[setTab][audioSel]) : audioSel == nrow ? "Put this section's settings back to their defaults" : "Save and go back";
          DrawText(hp, cx - MeasureText(hp, 14) / 2, top + ph - 42, 14, (Color){210, 225, 245, 255}); }
        const char *hint = "Up/Down select  Left/Right change  Tab/Q/E section  Enter  Esc back";
        DrawText(hint, cx - MeasureText(hint, 13) / 2, top + ph - 22, 13, (Color){150, 170, 200, 255});
    }
}

int main(int argc, char **argv) {
    int autoFrames = 0;
#ifdef _WIN32
    {   // this exe is a windowed program, so a server started from a script or a double-click has no console: give it one (or use the one it was started from)
        bool isServer = false; for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--server")) isServer = true;
        intptr_t h1 = _get_osfhandle(1);
        if (isServer && (h1 == -1 || h1 == -2)) {          // (not redirected to a file or pipe)
            if (!AttachConsole((unsigned long)-1)) AllocConsole();     // -1 = ATTACH_PARENT_PROCESS
            freopen("CONOUT$", "w", stdout); freopen("CONOUT$", "w", stderr);
        }
    }
#endif
#ifndef _WIN32
    {   // installed system-wide (e.g. by pacman: /usr/bin/slope-shooter)? Then settings, the music cache and your own .flac files live in your own folder:
        // $XDG_DATA_HOME/slope-shooter (default ~/.local/share/slope-shooter), which also becomes the working directory.
        char self[1024]; ssize_t k = readlink("/proc/self/exe", self, sizeof self - 1); self[k > 0 ? k : 0] = 0;
        if (k > 0 && (!strncmp(self, "/usr/", 5) || getenv("SLOPE_USERDIR"))) {      // (SLOPE_USERDIR=1: same behaviour for testing)
            const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME"); char dir[900] = "";
            if (xdg && xdg[0] == '/') snprintf(dir, sizeof dir, "%s/slope-shooter", xdg); else if (home && home[0]) snprintf(dir, sizeof dir, "%s/.local/share/slope-shooter", home);
            if (dir[0]) {
                for (char *p = dir + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(dir, 0755); *p = '/'; }
                mkdir(dir, 0755);
                if (chdir(dir) != 0) fprintf(stderr, "could not use %s for settings\n", dir);
            }
        }
    }
#endif
    if (argc >= 2 && !strcmp(argv[1], "--self-update")) return runSelfUpdate(argc, argv);      // UPDATER: this process is the update helper (no window)
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--xmas")) xmasOn = xmasLocal = true;      // XMAS: --xmas: a server turns the decorations on for everyone; offline it turns them on for you
    {   // dedicated server / scripted test client (no window)
        int port = DEFAULT_PORT, slots = 8; bool server = false, client = false, fuzz = false; const char *chost = "127.0.0.1"; float secs = 0;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--server")) server = true;
            else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--slots") && i + 1 < argc) slots = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--run-seconds") && i + 1 < argc) secs = (float)atof(argv[++i]);
            else if (!strcmp(argv[i], "--test-client") && i + 1 < argc) { client = true; chost = argv[++i]; }
            else if (!strcmp(argv[i], "--fuzz-client") && i + 1 < argc) { fuzz = true; chost = argv[++i]; }
            else if (!strcmp(argv[i], "--lan")) lanMode = true;                 // LAN party server: findable from the Multiplayer screen, room for 12, plenty of music bandwidth
            else if (!strcmp(argv[i], "--no-bots")) noBots = true;
            else if (!strcmp(argv[i], "--no-music")) noMusicSrv = true;
            else if (!strcmp(argv[i], "--music-kbps") && i + 1 < argc) musicKbps = (int)Clamp((float)atoi(argv[++i]), 200, 100000);
            else if (!strcmp(argv[i], "--paranoid")) paranoid = true;
            else if (!strcmp(argv[i], "--free-bots")) freeBots = true;
            else if (!strcmp(argv[i], "--no-w")) wOff = wOffLocal = true;
            else if (!strcmp(argv[i], "--password") && i + 1 < argc) snprintf(serverPassword, sizeof serverPassword, "%s", argv[++i]);
            else if (!strcmp(argv[i], "--max-per-ip") && i + 1 < argc) maxPerIp = (int)Clamp((float)atoi(argv[++i]), 1, 16);
        }
        #ifndef _WIN32
        if (server && !xmasOn) {                                   // XMAS: also on if a file called "xmas" sits next to the server binary (toggle with touch/rm + restart, no service config needed)
            char xp[600]; snprintf(xp, sizeof xp, "%s", argv[0]); char *sl = strrchr(xp, '/');
            snprintf(sl ? sl + 1 : xp, sizeof xp - (size_t)(sl ? sl + 1 - xp : 0), "xmas");
            if (access(xp, F_OK) == 0) xmasOn = xmasLocal = true;
        }
        #endif
        if (server && !serverPassword[0] && getenv("SLOPE_PASSWORD")) snprintf(serverPassword, sizeof serverPassword, "%s", getenv("SLOPE_PASSWORD"));   // (keeps it out of `ps`)
        if (server && lanMode) { if (slots == 8) slots = 12; if (maxPerIp == 3) maxPerIp = 16; if (musicKbps == 12000) musicKbps = 40000; musicPeerKbps = 8000; }
        if (server) return runServer(port, slots, secs);
        if (fuzz) return runFuzzClient(chost, port, secs > 0 ? secs : 20);
        if (client) return runTestClient(chost, port, secs > 0 ? secs : 10);
    }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--no-w")) wOff = wOffLocal = true; else if (!strcmp(argv[i], "--air-k") && i + 1 < argc) airK = (float)atof(argv[i + 1]);   // (tuning/testing only)
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-speed")) return runSpeedTest();
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-music")) {     // the playlist logic and the FLAC decoder (no sound device needed)
        int bad = 0;
        #define CHECKM(cond, what) do { if (!(cond)) { printf("  FAIL: %s\n", what); bad++; } } while (0)
        InitWindow(64, 64, "t"); SetTraceLogLevel(LOG_WARNING);
        musicScan(); printf("  %d tracks found\n", nTracks);
        if (nTracks == 0) { printf("  (no .flac files here: only the shuffle is checked)\n"); nTracks = 7; }
        int firstSeen[MAXTRACKS] = {0}, distinct = 0;
        for (int seed = 1; seed <= 400; seed++) {
            mRng = (unsigned)seed * 2654435761u | 1u; for (int k = 0; k < 8; k++) mRand();
            lastTrack = seed % nTracks; musicShuffle();
            bool seen[MAXTRACKS] = {0}; bool perm = true;
            for (int k = 0; k < nTracks; k++) { int t = trackOrder[k]; if (t < 0 || t >= nTracks || seen[t]) perm = false; else seen[t] = true; }
            CHECKM(perm, "every shuffle plays each track exactly once");
            CHECKM(nTracks < 2 || trackOrder[0] != lastTrack, "a new round never repeats the track that just played");
            if (!firstSeen[trackOrder[0]]++) distinct++;
        }
        CHECKM(nTracks < 2 || distinct >= (nTracks < 4 ? nTracks : 4), "the starting track is random (varies from run to run)");
        int real = 0; for (int k = 0; k < nTracks; k++) if (FileExists(trackPath[k])) real++;
        for (int k = 0; k < real; k++) {                                  // decode a second from the middle of every real file
            drflac *f = drflac_open_file(trackPath[k], NULL);
            CHECKM(f != NULL, "every FLAC opens"); if (!f) continue;
            static short buf[48000 * 8]; drflac_seek_to_pcm_frame(f, f->totalPCMFrameCount / 2);
            int rd = (int)drflac_read_pcm_frames_s16(f, 24000, buf); long long peak = 0;
            for (int q = 0; q < rd * (int)f->channels; q++) if (abs(buf[q]) > peak) peak = abs(buf[q]);
            printf("  %-34s %u Hz, %u ch, %d:%02d, peak %lld\n", GetFileName(trackPath[k]), f->sampleRate, f->channels, (int)(f->totalPCMFrameCount / f->sampleRate / 60), (int)(f->totalPCMFrameCount / f->sampleRate % 60), peak);
            CHECKM(rd == 24000 && peak > 50, "decodes real audio"); drflac_close(f);
        }
        if (real > 0) {                                                  // the whole path (decode -> ring -> audio callback) delivers EXACTLY the decoder's samples
            mRing = (float *)calloc((size_t)MUS_RING * 2, sizeof(float)); mFlac = drflac_open_file(trackPath[0], NULL);
            drflac *ref = drflac_open_file(trackPath[0], NULL);
            const int total = 44100 * 20; float *want = (float *)malloc((size_t)total * 2 * sizeof(float)), *have = (float *)malloc((size_t)total * 2 * sizeof(float));
            CHECKM(mRing && mFlac && ref && want && have, "ring test setup");
            if (mRing && mFlac && ref && want && have) {
                static float t2[4096 * 2]; int done = 0;
                while (done < total) { int n = (int)drflac_read_pcm_frames_f32(ref, 4096 < total - done ? 4096 : total - done, t2); if (n <= 0) break; memcpy(want + (size_t)done * 2, t2, (size_t)n * 2 * sizeof(float)); done += n; }
                int got = 0; unsigned sizes[5] = {1000, 333, 4096, 77, 2048};
                for (int step = 0; got < total; step++) {                    // a slow "game frame" fills, the audio thread drains in odd-sized pieces
                    musicFill(10);
                    for (int k = 0; k < 6 && got < total; k++) {
                        unsigned want_n = sizes[(step + k) % 5], avail = (unsigned)(atomic_load(&mWr) - atomic_load(&mRd));
                        if (want_n > avail) want_n = avail;
                        if (want_n > (unsigned)(total - got)) want_n = (unsigned)(total - got);
                        if (want_n == 0) break;
                        musicCallback(have + (size_t)got * 2, want_n); got += (int)want_n;
                    }
                }
                CHECKM(got == total && memcmp(want, have, (size_t)total * 2 * sizeof(float)) == 0, "20 s through the ring are bit-identical to a direct decode");
                CHECKM(atomic_load(&mUnderruns) == 0, "no underruns in the ring test");
            }
            free(want); free(have); if (ref) drflac_close(ref);
            if (mRing && mFlac && nTracks > 1) {                             // running off the end of a track continues straight into the next one
                atomic_store(&mWr, 0); atomic_store(&mRd, 0); mNextRate = 0; mRate = mFlac->sampleRate; mStreamOk = true;      // (pretend a stream at this rate is playing)
                int before = lastTrack = 0; orderPos = 0; musicShuffle(); lastTrack = before;
                drflac_seek_to_pcm_frame(mFlac, mFlac->totalPCMFrameCount - 5000);
                musicFill(6);
                CHECKM(lastTrack != before && atomic_load(&mWr) >= 4096 * 5, "track end rolls into the next track without a gap");
                mStreamOk = false;
            }
            musicClose();
        }
        CloseWindow();
        printf(bad ? "music test: FAILED (%d)\n" : "music test: PASSED\n", bad); return bad ? 1 : 0;
    }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-settings")) {   // the settings model (no window needed for these)
        int bad = 0;
        #define CHECKS(cond, what) do { if (!(cond)) { printf("  FAIL: %s\n", what); bad++; } } while (0)
        for (int id = 0; id < S_COUNT; id++) if (setIsSlider(id)) {                 // every slider: clamps, steps both ways, round-trips
            sliderSet(id, -5); float lo = sliderGet(id); sliderSet(id, 9); float hi = sliderGet(id);
            CHECKS(lo >= -0.001f && hi <= 1.001f && hi > lo, "slider range");
            sliderSet(id, 0.5f); float mid = sliderGet(id); setAdjust(id, 1); float up = sliderGet(id); setAdjust(id, -1); setAdjust(id, -1);
            CHECKS(up > mid && sliderGet(id) < mid, "slider steps up and down");
            setReset(id);
        }
        CHECKS(sensMul == 1.0f && fovBase == 92.0f && volMaster == 1.0f, "reset restores defaults");
        sliderSet(S_FOV, 0); CHECKS(fovBase == 70, "fov minimum"); sliderSet(S_FOV, 1); CHECKS(fovBase == 120, "fov maximum");
        sliderSet(S_SENS, 0); CHECKS(sensMul >= 0.1f, "sensitivity never reaches zero");
        bool b0 = invertY; setAdjust(S_INVY, 1); CHECKS(invertY != b0, "invert toggles"); setAdjust(S_INVY, -1); CHECKS(invertY == b0, "invert toggles back");
        for (int t = 0; t < 3; t++) { int n = tabCount(t); CHECKS(n >= 3 && n <= 7, "every tab has 3-7 rows"); for (int r = 0; r < n; r++) CHECKS(setLabels[tabItems[t][r]][0] != 0 && setValueText(tabItems[t][r]) != NULL, "every row has a label and value text"); }
        sliderSet(S_FOV, 1); sliderSet(S_SENS, 1);
        #ifdef _WIN32
        printf("(config-file checks are skipped on Windows)\n");
        #else
        char dir[256]; snprintf(dir, sizeof dir, "%s/slope-settings-test-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp"); if (!mkdtemp(dir) || chdir(dir)) { printf("  cannot make temp dir\n"); return 2; }
        FILE *f = fopen("slope-shooter.cfg", "w"); fprintf(f, "0.500 0.250 0.750 1.2.3.4:27960 Bob 2.50 2 0 1600 900 105 1 1 0 1\n"); fclose(f);
        loadSettings();
        CHECKS(volMaster == 0.5f && sensMul == 2.5f && fpsIdx == 2 && !vsyncOn && wantW == 1600 && wantH == 900 && fovBase == 105 && invertY && crouchToggle && !showFps && reduceMotion, "all 15 values load");
        f = fopen("slope-shooter.cfg", "w"); fprintf(f, "0.100 0.200 0.300 5.6.7.8:1 -\n"); fclose(f);
        invertY = false; sensMul = 1; loadSettings();
        CHECKS(volMaster == 0.1f && sensMul == 1.0f && !invertY && fovBase == 105, "an older 5-value config still loads and leaves the new settings alone");
        f = fopen("slope-shooter.cfg", "w"); fprintf(f, "9 9 9 x y -4 99 7 1 1 5 5 5 5 5\n"); fclose(f); loadSettings();
        CHECKS(volMaster == 1 && sensMul == 0.1f && fpsIdx == NFPS - 1 && wantW >= 640 && fovBase == 70, "out-of-range values are clamped");
        remove("slope-shooter.cfg"); rmdir(dir);
        #endif
        printf("settings model: %s\n", bad ? "FAILED" : "PASSED"); return bad ? 1 : 0;
    }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-edit")) {       // the pure text-editing helpers behind the Emacs-style keys
        char t[64] = "my.server-name:27960"; int c = (int)strlen(t), bad = 0;
        #define CHECK(cond, what) do { if (!(cond)) { printf("  FAIL: %s\n", what); bad++; } } while (0)
        c = wordBack(t, c); CHECK(c == 15, "word back from end -> before 27960");
        c = wordBack(t, c); CHECK(c == 10, "word back again -> before name");
        c = wordFwd(t, c); CHECK(c == 14, "word forward -> after name");
        fieldCut(t, wordBack(t, 14), 14, &c, true); CHECK(!strcmp(t, "my.server-:27960") && c == 10 && !strcmp(killBuf, "name"), "ctrl+backspace deletes the word before the cursor");
        fieldInsert(t, 60, &c, killBuf); CHECK(!strcmp(t, "my.server-name:27960") && c == 14, "yank puts it back at the cursor");
        c = 3; fieldInsert(t, 60, &c, "X Y"); CHECK(!strcmp(t, "my.XYserver-name:27960") && c == 5, "insert in the middle (spaces dropped)");
        fieldCut(t, c, (int)strlen(t), &c, true); CHECK(!strcmp(t, "my.XY") && c == 5, "kill to end of line");
        char lim[8] = "abcdef"; int lc = 2; fieldInsert(lim, 7, &lc, "XYZ"); CHECK(strlen(lim) == 7 && !strcmp(lim, "abXcdef"), "length limit respected");
        printf("edit helpers: %s\n", bad ? "FAILED" : "PASSED"); return bad ? 1 : 0;
    }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-solid")) return runSolidTest(i + 1 < argc ? atoi(argv[i + 1]) : 20000);
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-lagsim")) return runLagSimTest(i + 1 < argc ? atoi(argv[i + 1]) : 40);
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-bank")) return runBankTest();
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-gap") && i + 7 < argc)
        return runGapTest(atoi(argv[i + 1]), (float)atof(argv[i + 2]), atoi(argv[i + 3]), atoi(argv[i + 4]), atoi(argv[i + 5]), atoi(argv[i + 6]), atoi(argv[i + 7]));
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-loop")) return runLoopTest();
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-multiwin")) return runMultiWinTest();
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-phase")) { runPhaseTest(); return 0; }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-tops")) { runTopsTest(); return 0; }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-net")) { runNetTest(); return 0; }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-obstacles")) { SetRandomSeed(1); runObstacleTests(); runSplashTest(); runLagTest(); return 0; }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--test-kicker")) { for (int j = 1; j < argc; j++) { if (!strcmp(argv[j], "--old")) oldLaunch = true; if (!strcmp(argv[j], "--keep") && j + 1 < argc) launchKeep = atof(argv[j + 1]); if (!strcmp(argv[j], "--pop") && j + 1 < argc) launchPop = atof(argv[j + 1]); } SetRandomSeed(1); runKickerTests(); return 0; }
    const char *shotName = NULL;
    float headlessSecs = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless") && i + 1 < argc) { headlessSecs = (float)atof(argv[++i]); headless = autoplay = true; focus = -1; }
        else if (!strcmp(argv[i], "--bots") && i + 1 < argc) numBots = (int)Clamp((float)atoi(argv[++i]), 1, MAXBOTS);
        else if (!strcmp(argv[i], "--auto") && i + 1 < argc) { autoFrames = atoi(argv[++i]); autoplay = true; }
        else if (autoplay && !shotName) shotName = argv[i];
    }

    if (headless) {                       // server-style run: simulate only, no window, no audio, no input
        SetRandomSeed(12345);
        newMatch();
        long ticks = (long)(headlessSecs * 60.0f);
        for (long t = 0; t < ticks; t++) simTick(SIM_DT);
        printf("headless: %ld ticks (%.0f s) with %d riders, bots teleported for being stuck: %d\n", ticks, headlessSecs, NR, stuckRespawns);
        for (int i = 0; i < NR; i++) printf("  %-6s kills=%d deaths=%d z=%.0f speed=%.1f\n", R[i].name, R[i].kills, R[i].deaths, R[i].pos.z, Vector3Length(R[i].vel));
        printf("state hash: %016llx\n", (unsigned long long)simHash());
        return 0;
    }
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE);
    InitWindow(1280, 720, "SLOPE SHOOTER");
    {   // the window / taskbar icon (generated by packaging/make_icons.py)
        Image ic[3] = {LoadImageFromMemory(".png", ICON_PNG_32, (int)sizeof ICON_PNG_32), LoadImageFromMemory(".png", ICON_PNG_64, (int)sizeof ICON_PNG_64), LoadImageFromMemory(".png", ICON_PNG_128, (int)sizeof ICON_PNG_128)};
        if (ic[0].data && ic[1].data && ic[2].data) SetWindowIcons(ic, 3);
        for (int q = 0; q < 3; q++) UnloadImage(ic[q]);
    }
    SetTargetFPS(getenv("SLOPE_JOIN") ? 60 : autoplay ? 0 : 144);
    SetExitKey(KEY_NULL);
    loadSettings();
    updCleanup();                                                // UPDATER: remove leftovers of a finished update
    if (!autoplay) { applyVideo(); if (wantW != 1280 || wantH != 720) applyResolution(); }
    InitAudioDevice();
    audioOK = IsAudioDeviceReady();
    if (audioOK) SetMasterVolume(volMaster);
    musicInit();                                                 // MUSIC: starts the shuffled playlist (if there are .flac files)
    if (audioOK) {
        sShot = makeSound(0.5f, 420, 60, 0.15f, 7.0f);
        sKill = makeSound(0.3f, 220, 330, 0.0f, 6.0f);
        sDie = makeSound(0.6f, 140, 40, 0.2f, 4.5f);
        SetAudioStreamBufferSizeDefault(SLIDE_BUF);
        slideStream = LoadAudioStream(22050, 16, 1);
        slideOK = true;
        PlayAudioStream(slideStream);
        sCrunch = makeCrunch();
        sJump = makeSound(0.15f, 80, 130, 0.05f, 9.0f);
    }
    if (!autoplay) { menu = 3; EnableCursor(); }          // the game opens on the title screen
    SetRandomSeed(autoplay ? 12345 : (unsigned)GetTime() * 1000 + 7);

    if (autoplay && getenv("SLOPE_BOTS")) numBots = Clamp(atoi(getenv("SLOPE_BOTS")), 1, MAXBOTS);   // debug
    newMatch();
    if (autoplay && getenv("SLOPE_AT")) {        // debug: place the camera at "x u yawDeg pitchDeg" for screenshots
        float ax = 0, au = 0, ay = 0, ap = 0, alift = 0, aspd = 0;
        sscanf(getenv("SLOPE_AT"), "%f %f %f %f %f %f", &ax, &au, &ay, &ap, &alift, &aspd);
        ensureObstacles(-au);
        R[0].pos = V3(ax, terrainH(ax, -au) + 0.02f + alift, -au); R[0].vel = V3(0, 0, -aspd);
        if (alift > 0) R[0].grounded = false;
        R[0].yaw = ay * DEG2RAD; R[0].pitch = ap * DEG2RAD;
    }
    if (autoplay && getenv("SLOPE_MENU")) { menu = atoi(getenv("SLOPE_MENU")); fromTitle = menu == 2 && getenv("SLOPE_TITLE"); audioSel = 1; volAmbient = 0.6f; volPlayer = 0.35f; }  // debug: screenshot the menu
    if (autoplay && getenv("SLOPE_JOIN")) {          // debug: join a server straight away
        snprintf(addrBuf, sizeof addrBuf, "%s", getenv("SLOPE_JOIN"));
        if (getenv("SLOPE_PASSWORD")) snprintf(pwBuf, sizeof pwBuf, "%s", getenv("SLOPE_PASSWORD"));
        if (getenv("SLOPE_NAME")) cleanName(myName, getenv("SLOPE_NAME"), 40);
        if (getenv("SLOPE_LOSS")) netLoss = (float)atof(getenv("SLOPE_LOSS"));
        netConnect();
        for (int k = 0; k < 1000 && netState == 1; k++) { netPoll(); WaitTime(0.005); }
        printf("join %s: %s\n", addrBuf, netMode ? TextFormat("connected as slot %d", netSlot) : netStatus);
        if (!netMode) return 3;
    }
    for (int i = 1; i + 1 < argc && !autoplay; i++) if (!strcmp(argv[i], "--join")) {     // --join ADDRESS[:port]: straight into a server (the LAN host's "play" script uses this)
        snprintf(addrBuf, sizeof addrBuf, "%s", argv[i + 1]); menu = 4; lanWas4 = true; lanFilled = true; fromTitle = true; netConnect();
    }
    Camera3D cam = {0};
    cam.up = V3(0, 1, 0);
    cam.projection = CAMERA_PERSPECTIVE;
    float fov = 95, camRoll = 0, dip = 0, crouchOff = 0, introT = 12, acc = 0, alpha = 1;
    int frame = 0;
    bool menuHint = true;

    while (!WindowShouldClose() && !quitGame) {
        musicRemoteTick();
        musicUpdate(menu == 0 || menu == 1 || (menu == 2 && !fromTitle));      // MUSIC: plays only in a game (not on the title, singleplayer-setup or multiplayer screens); restart votes never touch it
        float dt = fminf(GetFrameTime(), 0.033f);
        if (autoplay) dt = 1.0f / 60.0f;
        if (menu) dt = 0;                       // menu pauses the whole simulation
        frame++;
        {   // scripted keys (debug): one key every 4 frames, starting at frame 10
            static int keys[64], nkeys = -1;
            if (nkeys < 0) {
                nkeys = 0; const char *ks = getenv("SLOPE_KEYS");
                static const struct { const char *n; int k; } names[] = {{"UP", KEY_UP}, {"DOWN", KEY_DOWN}, {"LEFT", KEY_LEFT}, {"RIGHT", KEY_RIGHT}, {"ENTER", KEY_ENTER},
                    {"TAB", KEY_TAB}, {"SPACE", KEY_SPACE}, {"Q", KEY_Q}, {"E", KEY_E}, {"B", KEY_B}, {"S", KEY_S}, {"R", KEY_R}, {"M", KEY_M}, {"D", KEY_D}, {"T", KEY_T}};
                while (ks && *ks && nkeys < 64) {
                    char tok[16] = {0}; int n = 0; while (*ks && *ks != ',' && n < 15) tok[n++] = *ks++;
                    if (*ks == ',') ks++;
                    for (size_t q = 0; q < sizeof names / sizeof names[0]; q++) if (!strcmp(tok, names[q].n)) keys[nkeys++] = names[q].k;
                }
            }
            injKey = 0;
            if (autoplay && nkeys > 0 && frame >= 10 && (frame - 10) % 4 == 0 && (frame - 10) / 4 < nkeys) injKey = keys[(frame - 10) / 4];
        }
        Rider *P = &R[0];
        int sw = GetScreenWidth(), sh = GetScreenHeight();

        if (IsKeyPressed(KEY_F11)) ToggleFullscreen();
        if (IsKeyPressed(KEY_F5)) thirdPerson = !thirdPerson;
        { static bool once = false; if (!once) { once = true; if (getenv("SLOPE_THIRD")) thirdPerson = true; } }      // (debug: start in third person)
        if (!menu && !netMode && IsKeyPressed(KEY_R)) newMatch();
        if (!menu && netMode && netState == 2 && cPeer && IsKeyPressed(KEY_R)) sendMsg(cPeer, MSG_VOTE, NULL, 0, true);      // online: vote to restart (the server counts)
        if (!menu && IsKeyPressed(KEY_F1)) menuHint = !menuHint;
        if (!autoplay && IsKeyPressed(KEY_ESCAPE) && updState == UPD_NONE) {
            if (menu == 0) menuOpen();
            else if (menu == 2) { menu = fromTitle ? 3 : 1; saveSettings(); }
            else if (menu == 4 || menu == 5) { if (netState == 1) netTeardown("", false); menu = 3; }
            else if (menu == 3) { }                 // Esc does nothing on the title screen (use Exit)
            else menuClose();
        }
        netPoll();
        if (autoplay && getenv("SLOPE_UPD")) {                    // debug: SLOPE_UPD=ask|run|ready|fail shows that dialog; =start runs the whole update (restart included)
            const char *u = getenv("SLOPE_UPD");
            if (frame == 5) { if (!strcmp(u, "start")) updStart(); else { updState = !strcmp(u, "ask") ? UPD_ASK : !strcmp(u, "run") ? UPD_RUN : !strcmp(u, "ready") ? UPD_READY : UPD_FAIL; snprintf(updMsg, sizeof updMsg, "%s", updState == UPD_RUN ? "Downloading v0.3..." : updState == UPD_READY ? "v0.3" : "The download did not match its checksum and was discarded"); } }
            if (!strcmp(u, "start") && updState == UPD_READY) { printf("update ready: %s\n", updMsg); updTouch("go"); quitGame = true; }
            if (!strcmp(u, "start") && updState == UPD_FAIL) { printf("update failed: %s\n", updMsg); quitGame = true; }
        }
        if (autoplay && netMode && getenv("SLOPE_PAUSE") && frame == 150) { menuOpen(); srvBots = 3; }   // debug: screenshot the online pause menu
        if (autoplay && netMode && getenv("SLOPE_LEAVE") && frame == 300) { goToTitle(); printf("left via Exit to Menu: menu=%d netMode=%d bots restored to %d\n", menu, netMode, numBots); }   // debug
        if (updState != UPD_NONE) updInput(sw, sh); else menuUpdate(sw, sh);      // UPDATER: the update dialog takes the input while it is open

        // ---- player input
        Input pin = {0, 0, false, false, false};
        bool zoom = false;
        if (autoplay && netMode && P->alive) {                    // debug autopilot on a server: scripted input
            float t = gameTime;
            pin = (Input){1.0f, 0.5f * sinf(t * 1.3f), false, fmodf(t, 3.0f) < 0.1f, fmodf(t, 5.0f) > 3.0f};
        } else if (!autoplay && IsCursorHidden()) {
            if (!P->alive) crouchLatch = false;
            zoom = IsMouseButtonDown(MOUSE_BUTTON_RIGHT) && P->alive;
            Vector2 md = GetMouseDelta();
            if (mouseSkip > 0) { md = (Vector2){0, 0}; mouseSkip--; }
            float sens = 0.0022f * sensMul * (zoom ? 0.4f : 1.0f);
            if (P->alive) {
                P->yaw += md.x * sens;
                P->pitch = Clamp(P->pitch - (invertY ? -md.y : md.y) * sens, -1.45f, 1.45f);
                pin.fwd = (IsKeyDown(KEY_W) ? 1.0f : 0.0f) - (IsKeyDown(KEY_S) ? 1.0f : 0.0f);
                pin.brake = IsKeyDown(KEY_S);
                // GLFW reports physical keys, so an xkb remap (e.g. Caps Lock -> Ctrl) still arrives as KEY_CAPS_LOCK
                bool crouchKey = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) ||
                                 IsKeyDown(KEY_CAPS_LOCK) || IsKeyDown(KEY_C);
                static bool crouchHeld = false;                                       // (the Toggle option: each press flips crouch)
                if (crouchKey && !crouchHeld) crouchLatch = !crouchLatch;
                crouchHeld = crouchKey;
                pin.crouch = crouchToggle ? crouchLatch : crouchKey;
                pin.strafe = (IsKeyDown(KEY_D) ? 1.0f : 0.0f) - (IsKeyDown(KEY_A) ? 1.0f : 0.0f);
                pin.jump = IsKeyDown(KEY_SPACE);
            }
        }
        // ---- fire button (the click that closed the menu must not shoot)
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) needRelease = false;
        bool wantFire = autoplay ? (netMode && P->alive && fmodf(gameTime, 2.0f) < 0.05f) : (IsCursorHidden() && !menu && !needRelease && IsMouseButtonDown(MOUSE_BUTTON_LEFT));
        // ---- simulation: fixed 60 Hz steps, however fast we render
        cmds[0] = (UserCmd){pin, P->yaw, P->pitch, wantFire, 0.0f};
        human[0] = !autoplay || netMode;
        if (!menu || netMode) {                                   // (on a server the world doesn't pause for your menu)
            int ticks = 1;
            if (!autoplay || netMode) {
                acc += fminf(GetFrameTime(), 0.1f);
                ticks = 0;
                while (acc >= SIM_DT && ticks < 6) { acc -= SIM_DT; ticks++; }
                if (ticks == 6) acc = 0;                       // fell far behind: drop the backlog instead of spiralling
            }
            for (int t = 0; t < ticks; t++) {
                for (int i = 0; i < NR; i++) prevPos[i] = R[i].pos;
                if (netMode) clientTick(); else simTick(SIM_DT);
            }
            alpha = (autoplay && !netMode) ? 1.0f : acc / SIM_DT;
            if (netMode) netInterpolate();
        }
        errOff = mul(errOff, expf(-12.0f * dt));                  // prediction corrections glide out instead of popping
        if (audioOK) {
            // slide whistle: on whenever you're riding the snow, same volume regardless of speed
            float sp_ = Vector3Length(P->vel);
            float on = (P->alive && P->grounded && !menu) ? Clamp((sp_ - 1.5f) / 4.0f, 0, 1) : 0.0f;  // only fades near a standstill
            if (menu == 2 && audioSel == 1) on = 1;          // let you hear the ambient slider while adjusting it
            updateSlide(on, Clamp(sp_ / 70.0f, 0, 1));
            float psp = Vector3Length(P->vel);
            if (pin.crouch && P->grounded && P->alive && psp > 6 && !menu) {
                SetSoundVolume(sCrunch, (0.15f + 0.01f * Clamp(psp / 60.0f, 0, 1)) * volAmbient);
                SetSoundPitch(sCrunch, 0.85f + 0.01f * Clamp(psp / 60.0f, 0, 1));
                if (!IsSoundPlaying(sCrunch)) PlaySound(sCrunch);
            } else if (IsSoundPlaying(sCrunch)) StopSound(sCrunch);
        }

        Vector3 eye = add(P->pos, V3(0, 1.7f, 0));
        Vector3 dir = V3(sinf(P->yaw) * cosf(P->pitch), sinf(P->pitch), -cosf(P->yaw) * cosf(P->pitch));
        Vector3 right = Vector3Normalize(Vector3CrossProduct(dir, V3(0, 1, 0)));
        Vector3 up = Vector3CrossProduct(right, dir);

        if (autoplay && getenv("SLOPE_TRACE") && frame % 6 == 0)
            {
            int roofs = 0;
            for (int q = 0; q < nbox; q++) { Box *bx = &boxes[q]; float ddx = P->pos.x - bx->x, ddz = P->pos.z - bx->z;
                if (bx->kind == 1 && fabsf(ddx * bx->c + ddz * bx->s) < bx->hx && fabsf(ddx * bx->s - ddz * bx->c) < bx->hz) roofs++; }
            printf("f%3d u=%.1f x=%.1f h=%.2f grounded=%d spd=%.1f nbox=%d roofsOverhead=%d fov=%.1f\n", frame, -P->pos.z, P->pos.x, P->pos.y - terrainH(P->pos.x, P->pos.z), P->grounded, Vector3Length(P->vel), nbox, roofs, fov);
        }
        // ---- fx update
        for (int i = 0; i < 900; i++) {
            Part *p = &parts[i];
            if (p->life <= 0) continue;
            p->life -= dt;
            if (p->grav) p->v.y -= 18 * dt;
            p->p = add(p->p, mul(p->v, dt));
        }
        for (int i = 0; i < 24; i++) beams[i].life -= dt;
        for (int i = 0; i < 6; i++) feedLife[i] -= dt;
        hitMarker -= dt;
        introT -= dt;

        // ---- camera
        if (!P->alive) {
            Rider *K = &R[P->target >= 0 ? P->target : 0];
            float ty = atan2f(K->pos.x - P->pos.x, -(K->pos.z - P->pos.z));
            P->yaw += wrapPi(ty - P->yaw) * fminf(1, dt * 3);
            P->pitch *= 1 - fminf(1, dt * 3);
        }
        if (landImpact > 0) { dip = reduceMotion ? 0.0f : fminf(0.45f, landImpact * 0.018f); landImpact = 0; }
        dip *= expf(-9 * dt);
        float speed = Vector3Length(P->vel);
        float targetFov = zoom ? 28.0f : fovBase + (reduceMotion ? 0.0f : Clamp(speed * 0.22f, 0, 14));
        fov += (targetFov - fov) * fminf(1, dt * 10);
        float lat = dot(P->vel, right);
        camRoll += ((reduceMotion ? 0.0f : Clamp(lat * 0.004f, -0.12f, 0.12f)) - camRoll) * fminf(1, dt * 6);
        crouchOff += ((pin.crouch ? 0.55f : 0.0f) - crouchOff) * fminf(1, dt * 12);
        if (netMode) clampErrOff(P);
        eye = add(add(rpos(0, alpha), errOff), V3(0, 1.7f - dip - crouchOff, 0));
        dir = V3(sinf(P->yaw) * cosf(P->pitch), sinf(P->pitch), -cosf(P->yaw) * cosf(P->pitch));
        if (autoplay && getenv("SLOPE_BACK")) { dir.x = -dir.x; dir.z = -dir.z; }      // debug: look straight back uphill
        right = Vector3Normalize(Vector3CrossProduct(dir, V3(0, 1, 0)));
        up = Vector3CrossProduct(right, dir);
        Vector3 camPos = eye;
        if (thirdPerson && P->alive) {                           // behind and a little above the rider, pulled in if something is in the way
            Vector3 back = Vector3Normalize(add(mul(dir, -1.0f), V3(0, 0.18f, 0)));
            float want = 5.5f, hit = rayWorld(eye, back, want + 0.4f);
            float dd = fmaxf(0.9f, fminf(want, hit - 0.4f));
            camPos = add(eye, mul(back, dd));
            float g = terrainH(camPos.x, camPos.z) + 0.5f; if (camPos.y < g) camPos.y = g;
        }
        cam.position = camPos;
        cam.target = add(camPos, dir);
        cam.up = Vector3RotateByAxisAngle(V3(0, 1, 0), dir, camRoll);
        cam.fovy = fov;

        // ---------------- draw
        BeginDrawing();
        ClearBackground(FOG);
        Vector2 hz = GetWorldToScreen(add(eye, mul(Vector3Normalize(V3(dir.x, 0.0001f, dir.z)), 5000)), cam);
        int hy = (int)Clamp(hz.y, 0, (float)sh);
        DrawRectangleGradientV(0, 0, sw, hy, (Color){60, 120, 205, 255}, FOG);

        BeginMode3D(cam);
        DrawCube(V3(eye.x, eye.y - 220, eye.z), 1800, 2, 1800, FOG);   // cloud sea far below
        drawTerrain(eye);
        drawPillars(eye);
        drawObstacles(eye);
        drawTunnels(eye);
        xmasDraw(cam, eye);                                          // XMAS: lights on tunnels and walls, tree lights and stars
        for (int i = (!P->alive || thirdPerson) ? 0 : 1; i < NR; i++) if (R[i].alive || i == 0) {
            Rider vr = R[i]; vr.pos = nearImg(rpos(i, alpha), eye);
            drawRider(&vr, eye);
        }
        drawParts();
        drawBeams();
        if (P->alive && !zoom) drawGun(eye, dir, right, up, Clamp(1 - P->cd / RAIL_CD, 0, 1), P->col);
        EndMode3D();

        // speed lines
        if (speed > 38) {
            float a = Clamp((speed - 38) / 30.0f, 0, 1) * 0.35f;
            for (int i = 0; i < 18; i++) {
                float ang = frand(0, 6.283f), r0 = frand(0.35f, 0.5f) * sh, r1 = r0 + frand(40, 120) * a * 2;
                DrawLineEx((Vector2){sw / 2 + cosf(ang) * r0 * 1.4f, sh / 2 + sinf(ang) * r0},
                           (Vector2){sw / 2 + cosf(ang) * r1 * 1.4f, sh / 2 + sinf(ang) * r1}, 2, Fade(WHITE, a));
            }
        }

        // enemy markers
        for (int i = 1; i < NR; i++) {
            Rider *e = &R[i];
            if (!e->alive || !P->alive) continue;
            Vector3 epos = nearImg(rpos(i, alpha), eye);
            Vector3 to = sub(add(epos, V3(0, 2.6f, 0)), eye);
            float d = Vector3Length(to);
            if (d > VIEW_FRONT * backK(to.z, d) || dot(to, dir) <= 0) continue;
            if (rayWorld(eye, mul(to, 1 / d), d) < d - 0.001f) continue;
            Vector2 s = GetWorldToScreen(add(epos, V3(0, 2.6f, 0)), cam);
            DrawTriangle((Vector2){s.x - 6, s.y - 10}, (Vector2){s.x, s.y}, (Vector2){s.x + 6, s.y - 10}, e->col);
            int tw = MeasureText(e->name, 14);
            DrawText(e->name, (int)s.x - tw / 2, (int)s.y - 26, 14, e->col);
            char db[16]; snprintf(db, 16, "%dm", (int)d);
            DrawText(db, (int)s.x - MeasureText(db, 10) / 2, (int)s.y - 38, 10, Fade(DARKGRAY, 0.9f));
        }

        // crosshair
        int cx = sw / 2, cy = sh / 2;
        if (P->alive) {
            Color ch = hitMarker > 0 ? RED : (Color){20, 30, 50, 230};
            DrawCircleLines(cx, cy, 2, ch);
            DrawLine(cx - 14, cy, cx - 6, cy, ch); DrawLine(cx + 6, cy, cx + 14, cy, ch);
            DrawLine(cx, cy - 14, cx, cy - 6, ch); DrawLine(cx, cy + 6, cx, cy + 14, ch);
            float fr = Clamp(1 - P->cd / RAIL_CD, 0, 1);
            DrawRing((Vector2){(float)cx, (float)cy}, 20, 22, -90, -90 + 360 * fr, 40, fr >= 1 ? Fade(P->col, 0.9f) : Fade(DARKGRAY, 0.6f));
            if (hitMarker > 0) {
                DrawLineEx((Vector2){cx - 12.0f, cy - 12.0f}, (Vector2){cx + 12.0f, cy + 12.0f}, 3, RED);
                DrawLineEx((Vector2){cx + 12.0f, cy - 12.0f}, (Vector2){cx - 12.0f, cy + 12.0f}, 3, RED);
            }
        }
        if (zoom) { DrawRing((Vector2){(float)cx, (float)cy}, sh * 0.42f, sh * 2.0f, 0, 360, 80, Fade(BLACK, 0.85f)); }

        // Arrows for enemies BEHIND you (in range): triangle on a ring round the crosshair, pointing the way they are,
        // coloured like the enemy. If that enemy is aiming at you, the arrow flashes (and grows) so you know to move.
        if (P->alive) {
            float yaw = P->yaw, fx = sinf(yaw), fz = -cosf(yaw), rx = cosf(yaw), rz = sinf(yaw);
            float ringR = fminf((float)sw, (float)sh) * 0.30f;
            for (int i = 1; i < NR; i++) {
                Rider *e = &R[i];
                if (!e->alive) continue;
                Vector3 ep = nearImg(rpos(i, alpha), eye);
                float tx = ep.x - eye.x, tz = ep.z - eye.z, dist = sqrtf(tx * tx + tz * tz);
                float rng = VIEW_FRONT * backK(tz, dist);
                if (dist > rng || dist < 0.5f) continue;
                float fwd = (tx * fx + tz * fz) / dist, side = (tx * rx + tz * rz) / dist;
                if (fwd >= 0) continue;                                     // in front of you: the normal markers show them
                static int dbgHunt = -1; if (dbgHunt < 0) dbgHunt = getenv("SLOPE_HUNT") ? 1 : 0;   // debug: pretend bot 1 is aiming at you
                bool hunting = e->aimAt == 0 || (dbgHunt && i == 1);
                float flash = hunting ? (((int)(gameTime * 8)) & 1 ? 1.0f : 0.25f) : 1.0f;
                float size = Clamp(26.0f - dist * 0.09f, 12.0f, 26.0f) * (hunting ? 1.3f : 1.0f);
                float dx = side, dy = -fwd, dl = sqrtf(dx * dx + dy * dy);   // screen direction: behind you = down
                if (dl < 0.001f) { dx = 0; dy = 1; dl = 1; }
                dx /= dl; dy /= dl;
                float rr = ringR * (0.82f + 0.28f * (1.0f - dist / rng));       // closer enemies sit further out (and don't pile up)
                Vector2 c = {cx + dx * rr, cy + dy * rr}, tip = {c.x + dx * size, c.y + dy * size};
                Vector2 base1 = {c.x - dx * size * 0.6f - dy * size * 0.5f, c.y - dy * size * 0.6f + dx * size * 0.5f};
                Vector2 base2 = {c.x - dx * size * 0.6f + dy * size * 0.5f, c.y - dy * size * 0.6f - dx * size * 0.5f};
                Color fill = Fade(e->col, 0.9f * flash), line = Fade((Color){15, 25, 45, 255}, 0.9f * flash);
                // DrawTriangle wants counter-clockwise points
                DrawTriangle(tip, base1, base2, fill);
                DrawTriangle(tip, base2, base1, fill);
                DrawTriangleLines(tip, base1, base2, line);
                if (hunting) DrawTriangleLines(tip, base2, base1, Fade(WHITE, 0.9f * flash));
            }
        }

        // speedometer
        char sb[32]; snprintf(sb, 32, "%d", (int)(speed * 3.6f));
        DrawText(sb, cx - MeasureText(sb, 44) / 2, sh - 80, 44, (Color){25, 40, 70, 255});
        DrawText("km/h", cx - MeasureText("km/h", 14) / 2, sh - 34, 14, (Color){25, 40, 70, 200});
        if (autoplay && getenv("SLOPE_ALONE")) P->alone = 0.8f;      // debug: screenshot the open-course message
        if (P->alone > 0.04f) { const char *al = TextFormat("OPEN COURSE   catch-up boost %d%%", (int)roundf(P->alone * 100)); DrawText(al, cx - MeasureText(al, 14) / 2, sh - 104, 14, Fade((Color){25, 40, 70, 255}, 0.5f + 0.5f * P->alone)); }
        DrawRectangle(cx - 100, sh - 20, 200, 6, Fade(BLACK, 0.2f));
        DrawRectangle(cx - 100, sh - 20, (int)(200 * Clamp(speed / 70.0f, 0, 1)), 6,
                      lerpCol((Color){60, 160, 255, 255}, (Color){255, 80, 60, 255}, Clamp(speed / 70.0f, 0, 1)));

        if (netMode) {                                   // restart vote status
            int nh = 0, votes = 0; for (int i = 0; i < NR; i++) if (R[i].isHum) { nh++; if (R[i].voted) votes++; }
            if (votes > 0) {
                const char *vt = TextFormat("RESTART VOTE  %d / %d   %s", votes, nh / 2 + 1, R[0].voted ? "(you voted - R to withdraw)" : "press R to vote");
                int tw = MeasureText(vt, 20);
                DrawRectangle(cx - tw / 2 - 14, 150, tw + 28, 32, Fade(BLACK, 0.7f));
                DrawText(vt, cx - tw / 2, 156, 20, (Color){70, 220, 255, 255});
            }
        }
        // scoreboard
        int order[MAXR];
        for (int i = 0; i < NR; i++) order[i] = i;
        for (int a = 0; a < NR; a++) for (int b = a + 1; b < NR; b++)
            if (R[order[b]].kills > R[order[a]].kills) { int t = order[a]; order[a] = order[b]; order[b] = t; }
        int shown = 0; for (int i = 0; i < NR; i++) if (R[i].alive || R[i].respawn < 1.0e8f) shown++;       // (slots with no rider at all are left out)
        DrawRectangle(sw - 190, 10, 180, 30 + shown * 20, Fade(BLACK, 0.35f));
        char hb[40]; snprintf(hb, 40, "FIRST TO %d", KILL_LIMIT);
        DrawText(hb, sw - 180, 16, 14, WHITE);
        for (int k = 0, row = 0; k < NR; k++) {
            Rider *r = &R[order[k]];
            if (!r->alive && r->respawn >= 1.0e8f) continue;
            if (!r->name) continue;                          // (a bot added in the setup menu, not yet in a match)
            char line[40]; snprintf(line, 40, "%-6s %2d", r->name, r->kills);
            DrawRectangle(sw - 182, 40 + row * 20, 4, 14, r->col);
            Color lineCol = order[k] == 0 ? YELLOW : WHITE;
            DrawText(line, sw - 172, 38 + row * 20, 16, lineCol);
            if (netMode && r->voted) DrawText("R", sw - 30, 38 + row * 20, 16, (Color){70, 220, 255, 255});

            row++;
        }
        // kill feed
        for (int i = 0; i < 6; i++)
            if (feedLife[i] > 0) { float fa = Clamp(feedLife[i], 0, 1); int fx = sw - 10 - MeasureText(feed[i], 14); DrawText(feed[i], fx + 1, 51 + shown * 20 + i * 18, 14, Fade((Color){40, 25, 0, 255}, fa * 0.7f)); DrawText(feed[i], fx, 50 + shown * 20 + i * 18, 14, Fade((Color){255, 215, 40, 255}, fa)); }

        { static int tdbg = 0; if (autoplay && getenv("SLOPE_TUNNEL") && ntun > 0 && tdbg < 2) {      // debug: put the rider just uphill of the first tunnel
              tdbg++; const Tunnel *T = &tuns[0]; int j = T->z[0] > T->z[T->n - 1] ? 0 : T->n - 1; float tz = T->z[j] + 30.0f;
              R[0].pos = V3(T->x[j], terrainH(T->x[j], tz) + 0.6f, tz); R[0].vel = V3(0, 0, -8); R[0].yaw = 0; prevPos[0] = R[0].pos; } }
        { static bool bdbg = false; if (autoplay && !bdbg && getenv("SLOPE_BANNER") && GetTime() > 1.0) { bdbg = true; R[0].streak = 10; streakMsg(0); } }   // debug: show the banner
        if (bannerT > 0) {                                      // streak announcement: big, centred, pops in, fades out
            bannerT -= GetFrameTime();
            float age = BANNER_T - bannerT, a = Clamp(bannerT / 0.7f, 0, 1);
            int fs = (int)(sh * 0.042f * (1.0f + 0.2f * Clamp(1.0f - age / 0.3f, 0, 1)));
            while (fs > 14 && MeasureText(banner, fs) > sw * 0.62f) fs--;                    // (keeps clear of the scoreboard on narrow windows)
            int bx = cx - MeasureText(banner, fs) / 2, by = (int)(sh * 0.27f) - fs / 2;
            DrawText(banner, bx + 3, by + 3, fs, Fade((Color){40, 20, 0, 255}, 0.8f * a));
            DrawText(banner, bx, by, fs, Fade((Color){255, 215, 40, 255}, a));
        }
        if (!P->alive && !over) {
            const char *t = TextFormat("FRAGGED BY %s", R[P->target >= 0 ? P->target : 0].name);
            DrawText(t, cx - MeasureText(t, 40) / 2, sh / 3, 40, R[P->target >= 0 ? P->target : 0].col);
            const char *t2 = TextFormat("respawn in %.1f", fmaxf(0, P->respawn));
            DrawText(t2, cx - MeasureText(t2, 20) / 2, sh / 3 + 50, 20, (Color){25, 40, 70, 255});
        }
        if (over) {
            DrawRectangle(0, sh / 3 - 20, sw, 150, Fade(BLACK, 0.55f));
            const char *t = winner == 0 ? "VICTORY" : TextFormat("%s WINS", R[winner].name);
            DrawText(t, cx - MeasureText(t, 64) / 2, sh / 3, 64, R[winner].col);
            const char *t2 = "press R for a new match";
            DrawText(t2, cx - MeasureText(t2, 22) / 2, sh / 3 + 80, 22, WHITE);
        }
        if (menuHint && introT > 0) {
            DrawRectangle(10, 10, 480, 128, Fade(BLACK, 0.4f));
            DrawText("SLOPE SHOOTER", 20, 16, 24, WHITE);
            DrawText("Mouse: steer + aim   W tuck   CTRL/CAPS crouch (faster)   S brake", 20, 48, 14, WHITE);
            DrawText("LMB: railgun (one shot, one kill)   RMB: zoom", 20, 68, 14, WHITE);
            DrawText(netMode ? "SPACE: jump   A/D + mouse in air = air-strafe   R: vote restart" : "SPACE: jump   A/D + mouse in air = air-strafe   R: restart", 20, 88, 14, WHITE);
            DrawText("ESC: menu   F5: third person   F11: fullscreen   F1: hide", 20, 108, 14, WHITE);
        }
        menuDraw(sw, sh);
        updDraw(sw, sh);                                         // UPDATER
        if (showFps) DrawFPS(10, sh - 24);
        EndDrawing();

        if (autoplay && frame >= autoFrames) {
            if (getenv("SLOPE_KEYS")) printf("ui state: menu=%d tab=%d sel=%d focus=%d sens=%.2f invert=%d crouchToggle=%d fov=%.0f fpsIdx=%d vsync=%d showFps=%d reduce=%d master=%.2f\n",
                                             menu, setTab, audioSel, menuFocus, sensMul, invertY, crouchToggle, fovBase, fpsIdx, vsyncOn, showFps, reduceMotion, volMaster);
            if (shotName) TakeScreenshot(shotName);
            break;
        }
    }
    if (autoplay) {
        printf("auto run done: t=%.1fs, bots teleported for being stuck: %d\n", gameTime, stuckRespawns);
        if (netMode) printf("prediction vs server: %ld corrections, mean error %.3f m, worst %.3f m, ping %.0f ms, input loss %.0f%%, events received: %ld shots, %ld kills\n", netErrN, netErrN ? netErrSum / netErrN : 0, netErrMax, netPingMs, netLoss * 100, netEvShots, netEvKills);
        for (int i = 0; i < NR; i++)
            printf("%-6s kills=%d deaths=%d z=%.0f speed=%.1f\n", R[i].name, R[i].kills, R[i].deaths,
                   R[i].pos.z, Vector3Length(R[i].vel));
    }
    if (netState) netTeardown("", false);
    if (!autoplay) saveSettings();
    if (audioOK) { UnloadSound(sShot); UnloadSound(sKill); UnloadSound(sDie); UnloadSound(sJump); UnloadSound(sCrunch);
        if (slideOK) UnloadAudioStream(slideStream); }
    musicClose();
    CloseAudioDevice();
    CloseWindow();
    return 0;
}

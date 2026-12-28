// christmas.h -- Christmas decorations: purely visual. Always compiled in, but only drawn when switched on.
//
//  * most ice spires are drawn as Christmas trees (same collision shape as the spire: the tree always fits INSIDE it),
//    with a twinkling string of lights and a glowing star on top
//  * tunnels get lights and holly along the ridge and eaves and an arch of lights over each entrance; walls and roofs
//    get a string along their top edges; mistletoe hangs under the square roofs
//
// HOW IT IS SWITCHED ON: start the server with --xmas. The server tells every client when it joins (bit 1 of
// MSG_RULES), so everyone on that server sees the decorations; leaving the server switches them back off.
// Offline, ./slope-shooter --xmas turns them on for you. Nothing here touches the simulation, so no protocol
// change: older clients just ignore the flag and see the normal game.
//
// TO REMOVE: delete this file and the lines marked "XMAS" in main.c (and the xmasOn bits in MSG_RULES handling).
#ifndef SLOPE_CHRISTMAS_H
#define SLOPE_CHRISTMAS_H

static bool xmasOn = false, xmasLocal = false;   // xmasOn: what is drawn now (online: the server decides); xmasLocal: the --xmas launch flag

static unsigned xmasHash(unsigned n) { n = n * 747796405u + 2891336453u; n = ((n >> ((n >> 28) + 4)) ^ n) * 277803737u; return (n >> 22) ^ n; }
static const Color XM_LIGHTS[5] = {{255, 60, 50, 255}, {70, 235, 90, 255}, {255, 215, 60, 255}, {70, 150, 255, 255}, {255, 255, 235, 255}};

// ---- bulbs are collected during the frame and drawn as camera-facing quads: a soft additive halo, then a bright core
typedef struct { Vector3 p; Color c; float size; } XmBulb;
#define XM_MAXBULBS 7000
static XmBulb xmBulbs[XM_MAXBULBS];
static int xmN;
#define XM_BULB_SCALE 2.0f                                   // bulbs are drawn this much bigger than their nominal size (the course is big)
static void xmBulb(Vector3 p, Color c, float size) { if (xmN < XM_MAXBULBS) xmBulbs[xmN++] = (XmBulb){p, c, size * XM_BULB_SCALE}; }

// A string of lights from a to b: a bulb about every `gap` metres; `phase` keeps neighbouring strings out of step.
// `last` is the previous bulb of this string (for the wire) and is updated.
static void xmString(Vector3 a, Vector3 b, float gap, unsigned phase, Vector3 cam, Vector3 *last, bool *have, int *idx) {
    float len = Vector3Distance(a, b); int n = (int)ceilf(len / gap); if (n < 1) n = 1;
    for (int k = (*have ? 1 : 0); k <= n; k++) {
        Vector3 p = Vector3Lerp(a, b, (float)k / n);
        float dx = p.x - cam.x, dz = p.z - cam.z;
        if (dx * dx + dz * dz < 150.0f * 150.0f) {
            int i = (*idx);
            double t = GetTime();
            bool lit = (((int)(t * 2.5) + (int)(phase & 7) + i) & 3) != 0;                 // a chase: one bulb in four is dark at any moment
            float tw = 0.78f + 0.22f * sinf((float)t * 5.0f + (float)(xmasHash(phase + i) & 255));
            Color c = XM_LIGHTS[(i + (int)(phase & 3)) % 5];
            if (!lit) { c.r = (unsigned char)(c.r * 0.28f); c.g = (unsigned char)(c.g * 0.28f); c.b = (unsigned char)(c.b * 0.28f); }
            else { c.r = (unsigned char)(c.r * tw); c.g = (unsigned char)(c.g * tw); c.b = (unsigned char)(c.b * tw); }
            xmBulb(p, c, lit ? 0.34f : 0.24f);
            if (*have && dx * dx + dz * dz < 110.0f * 110.0f) DrawLine3D(*last, p, (Color){20, 70, 35, 255});   // the wire
        }
        *last = p; *have = true; (*idx)++;
    }
}

// ---- Christmas trees (they replace most ice spires: same footprint and height, drawn inside the spire's collision cone)
#define XM_TREE_PERCENT 70
static bool xmasIsTree(const Pillar *p) { return (xmasHash((unsigned)(int)(p->x * 7.0f) * 73856093u ^ (unsigned)(int)(p->z * 7.0f) * 19349663u) % 100) < XM_TREE_PERCENT; }
// radius of the spire's collision cone at height y above its base (see drawPillars)
static float xmasCone(const Pillar *p, float y) {
    float r0 = p->r + 0.5f, top = p->h * 0.7f;
    if (y <= top) return r0 + (0.95f - r0) * ((y + 4.0f) / (top + 4.0f));
    return 0.95f * fmaxf(0, 1.0f - (y - top) / (p->h - top));
}
#define XM_TIERS 4
static void xmasTierSpan(const Pillar *p, int k, float *y0, float *len, float *r0) {
    *y0 = 0.9f + k * (p->h * 0.2f); *len = p->h * 0.30f - k * 0.2f; *r0 = xmasCone(p, *y0) * 0.97f;
}
static bool xmasTree(const Pillar *p, float f) {
    if (!xmasOn || !xmasIsTree(p)) return false;
    Color trunk = lerpCol((Color){95, 60, 35, 255}, FOG, f);
    DrawCylinderEx(V3(p->x, p->base - 1.0f, p->z), V3(p->x, p->base + 1.4f, p->z), 0.55f, 0.45f, 6, trunk);
    for (int k = 0; k < XM_TIERS; k++) {
        float y0, len, r0; xmasTierSpan(p, k, &y0, &len, &r0);
        Color g = k & 1 ? (Color){24, 104, 56, 255} : (Color){32, 124, 62, 255};
        g = lerpCol(g, FOG, f);
        DrawCylinderEx(V3(p->x, p->base + y0, p->z), V3(p->x, p->base + y0 + len, p->z), r0, 0.0f, 9, g);
        // snow on the upper half of each tier (a slightly fatter white cone over the green one)
        float ys = y0 + len * 0.5f, rs = r0 * 0.5f + 0.06f;
        DrawCylinderEx(V3(p->x, p->base + ys, p->z), V3(p->x, p->base + y0 + len + 0.03f, p->z), rs, 0.0f, 9, lerpCol((Color){240, 246, 255, 255}, FOG, f));
    }
    return true;
}
static void xmasTreeLights(const Pillar *p, Vector3 cam) {
    float dx = p->x - cam.x, dz = p->z - cam.z;
    if (dx * dx + dz * dz > 150.0f * 150.0f) return;
    unsigned seed = (unsigned)(int)(p->x * 7.0f) * 83492791u ^ (unsigned)(int)(p->z * 7.0f) * 2654435761u;
    // a spiral garland of lights up the tree, following the tiers
    const int N = 16;
    for (int i = 0; i < N; i++) {
        float u = (float)(i + 0.5f) / N, y = 1.2f + u * (p->h * 0.78f);
        float r = 0.0f;
        for (int k = 0; k < XM_TIERS; k++) {
            float y0, len, r0; xmasTierSpan(p, k, &y0, &len, &r0);
            if (y >= y0 && y <= y0 + len) r = fmaxf(r, r0 * (1.0f - (y - y0) / len));
        }
        if (r < 0.15f) continue;
        float ang = u * 6.2832f * 3.0f + (float)(seed & 63);
        Vector3 pos = V3(p->x + cosf(ang) * (r + 0.08f), p->base + y, p->z + sinf(ang) * (r + 0.08f));
        bool lit = (((int)(GetTime() * 2.0) + i + (int)(seed & 3)) % 3) != 0;
        Color c = XM_LIGHTS[(i + (int)(seed & 3)) % 5];
        if (!lit) { c.r = (unsigned char)(c.r * 0.3f); c.g = (unsigned char)(c.g * 0.3f); c.b = (unsigned char)(c.b * 0.3f); }
        xmBulb(pos, c, lit ? 0.38f : 0.26f);
    }
    // the star
    float pulse = 0.85f + 0.15f * sinf((float)GetTime() * 3.0f + (float)(seed & 15));
    xmBulb(V3(p->x, p->base + p->h * 0.5f + p->h * 0.5f - 0.15f, p->z), (Color){(unsigned char)(255 * pulse), (unsigned char)(225 * pulse), (unsigned char)(80 * pulse), 255}, 1.1f);
}

// ---- tunnels: ridge, both eaves, and an arch over each entrance
static Vector3 xmTunPt(const Tunnel *T, int j, float t, float u, float off) {
    int j2 = j + 1 < T->n ? j + 1 : j;
    float x = (T->x[j] + u * cosf(T->yaw[j])) * (1 - t) + (T->x[j2] + u * cosf(T->yaw[j2])) * t;
    float z = (T->z[j] + u * sinf(T->yaw[j])) * (1 - t) + (T->z[j2] + u * sinf(T->yaw[j2])) * t;
    return V3(x, terrainH(x, z) + off, z);
}
static void xmasTunnel(const Tunnel *T, int ti, Vector3 cam) {
    float nearD = 1e9f;
    for (int j = 0; j < T->n; j++) nearD = fminf(nearD, hypotf(T->x[j] - cam.x, T->z[j] - cam.z));
    if (nearD > 160.0f) return;
    const float RW = TW + 1.08f;
    // three strings along the tunnel: ridge, left eave, right eave
    static const float us[3] = {0.0f, -1.0f, 1.0f};
    for (int s = 0; s < 3; s++) {
        Vector3 last = {0}; bool have = false; int idx = 0;
        float u = us[s] * RW, off = s == 0 ? ROOF_HI + CROWN + 0.22f : ROOF_HI + 0.22f;
        for (int j = 0; j + 1 < T->n; j++)
            xmString(xmTunPt(T, j, 0, u, off), xmTunPt(T, j, 1, u, off), 3.2f, (unsigned)(ti * 5 + s * 3), cam, &last, &have, &idx);
    }
    // an arch over each end: eave - ridge - eave, drawn with a few more bulbs
    for (int e = 0; e < 2; e++) {
        int j = e ? T->n - 1 : 0;
        Vector3 last = {0}; bool have = false; int idx = 0;
        Vector3 a = xmTunPt(T, j, 0, -RW, ROOF_HI + 0.22f), m = xmTunPt(T, j, 0, 0, ROOF_HI + CROWN + 0.22f), b = xmTunPt(T, j, 0, RW, ROOF_HI + 0.22f);
        xmString(a, m, 1.4f, (unsigned)(ti * 11 + e), cam, &last, &have, &idx);
        xmString(m, b, 1.4f, (unsigned)(ti * 11 + e), cam, &last, &have, &idx);
    }
}

// ---- walls and roofs: a string along each long top edge
static void xmasBox(const Box *b, int bi, Vector3 cam) {
    float dx = b->x - cam.x, dz = b->z - cam.z;
    if (sqrtf(dx * dx + dz * dz) - b->rad > 150.0f) return;
    bool alongZ = b->hz >= b->hx;                                   // the long side
    for (int side = -1; side <= 1; side += 2) {
        Vector3 last = {0}; bool have = false; int idx = 0;
        float fixedL = side * (alongZ ? b->hx : b->hz) * 0.92f;
        float len = alongZ ? b->hz : b->hx;
        int pieces = (int)ceilf(2 * len / 12.0f); if (pieces < 1) pieces = 1;                     // follow the terrain: a point every ~12 m, then bulbs between
        for (int k = 0; k < pieces; k++) {
            float l0 = -len + 2 * len * k / pieces, l1 = -len + 2 * len * (k + 1) / pieces;
            Vector3 p0 = alongZ ? boxPt(b, fixedL, l0, boxTopOff(b, fixedL) + 0.3f) : boxPt(b, l0, fixedL, boxTopOff(b, l0) + 0.3f);
            Vector3 p1 = alongZ ? boxPt(b, fixedL, l1, boxTopOff(b, fixedL) + 0.3f) : boxPt(b, l1, fixedL, boxTopOff(b, l1) + 0.3f);
            xmString(p0, p1, 3.0f, (unsigned)(bi * 7 + (side > 0)), cam, &last, &have, &idx);
        }
    }
}

// ---- greenery: holly wreaths (tunnel walls) and mistletoe (under the square roofs). Solid little spheres, fogged with distance.
static void xmBall(Vector3 p, float r, Color c, Vector3 eye) {
    float d = Vector3Distance(p, eye), f = smooth01((d - 60.0f) / 90.0f);
    if (f >= 0.99f) return;
    DrawSphereEx(p, r, 4, 5, lerpCol(c, FOG, f));
}
static const Color XM_LEAF1 = {26, 110, 52, 255}, XM_LEAF2 = {44, 150, 70, 255}, XM_BERRY = {225, 28, 36, 255}, XM_WHITE = {246, 246, 230, 255};
// a sprig of holly: a thin branch from `p` along `dir`, glossy leaves alternating up it, and a few red berries near the base
static void xmHolly(Vector3 p, Vector3 dir, float len, int leaves, int berries, unsigned seed, Vector3 eye) {
    float d = Vector3Distance(p, eye);
    if (d > 140.0f) return;
    dir = Vector3Normalize(dir);
    Vector3 tip = add(p, mul(dir, len)), side = Vector3CrossProduct(dir, V3(0, 1, 0));
    if (Vector3Length(side) < 0.05f) side = V3(1, 0, 0);
    side = Vector3Normalize(side);
    DrawCylinderEx(p, tip, 0.07f, 0.03f, 4, lerpCol((Color){52, 70, 38, 255}, FOG, smooth01((d - 60.0f) / 90.0f)));
    for (int k = 0; k < leaves; k++) {
        unsigned h = xmasHash(seed * 131u + (unsigned)k);
        float t = (k + 1.0f) / (leaves + 0.5f), sz = 0.22f + 0.16f * ((h & 255) / 255.0f) * (1.0f - 0.4f * t);
        float sgn = (k & 1) ? 1.0f : -1.0f, reach = sz * (1.2f + ((h >> 8) & 63) / 64.0f);
        Vector3 q = add(add(p, mul(dir, len * t)), mul(side, sgn * reach));
        Color c = ((h >> 16) & 1) ? XM_LEAF1 : XM_LEAF2;
        xmBall(q, sz, c, eye);                                    // a leaf = two overlapping blobs, one further out along its pointed side
        xmBall(add(q, add(mul(side, sgn * sz * 1.1f), mul(dir, sz * 0.5f))), sz * 0.65f, c, eye);
    }
    for (int b = 0; b < berries; b++) {
        unsigned h = xmasHash(seed * 977u + (unsigned)b);
        Vector3 q = add(add(p, mul(dir, len * (0.12f + 0.08f * b))), add(mul(side, ((h & 15) - 7.5f) * 0.014f), V3(0, -0.07f - 0.02f * (b & 1), 0)));
        xmBall(q, 0.14f + 0.03f * ((h >> 8) & 3), XM_BERRY, eye);
    }
}
static float xmRand(unsigned *s) { *s = xmasHash(*s + 0x9e3779b9u); return (*s & 0xffff) / 65535.0f; }
// scatter sprigs along the ridge and both eaves with uneven spacing, size, direction and berry count
static void xmasTunnelGreens(const Tunnel *T, int ti, Vector3 eye) {
    float nearD = 1e9f;
    for (int j = 0; j < T->n; j++) nearD = fminf(nearD, hypotf(T->x[j] - eye.x, T->z[j] - eye.z));
    if (nearD > 150.0f) return;
    const float RW = TW + 1.08f;
    unsigned rs = (unsigned)(ti * 7919 + 13);
    for (int j = 0; j + 1 < T->n; j++) {
        float segL = hypotf(T->x[j + 1] - T->x[j], T->z[j + 1] - T->z[j]);
        if (segL < 0.01f) continue;
        Vector3 tg = V3((T->x[j + 1] - T->x[j]) / segL, 0, (T->z[j + 1] - T->z[j]) / segL), nrm = V3(-tg.z, 0, tg.x);
        float pos = xmRand(&rs) * 2.5f;
        while (pos < segL) {
            float t = pos / segL, r = xmRand(&rs);
            int line = r < 0.30f ? 0 : r < 0.65f ? 1 : 2;                     // ridge / left eave / right eave
            float sd = line == 1 ? -1.0f : 1.0f, u = line == 0 ? 0.0f : sd * RW;
            Vector3 p = xmTunPt(T, j, t, u, line == 0 ? ROOF_HI + CROWN + 0.2f : ROOF_HI + 0.2f);
            float oSide = line == 0 ? (xmRand(&rs) < 0.5f ? -1.0f : 1.0f) : sd;                 // which way it hangs: over the eave, or down a roof slope
            Vector3 dir = add(add(mul(nrm, oSide * (0.35f + 0.5f * xmRand(&rs))), mul(tg, (xmRand(&rs) - 0.5f) * 1.6f)), V3(0, -(0.25f + 0.8f * xmRand(&rs)), 0));
            float len = 1.3f + 2.2f * xmRand(&rs) * xmRand(&rs) + 0.4f;
            int leaves = 4 + (int)(xmRand(&rs) * 5.0f), berries = (int)(xmRand(&rs) * 4.0f);
            xmHolly(p, dir, len, leaves, berries, rs, eye);
            if (xmRand(&rs) < 0.35f)                                           // sometimes a second, shorter sprig forking off
                xmHolly(add(p, mul(tg, 0.15f)), add(dir, V3((xmRand(&rs) - 0.5f) * 1.2f, 0.2f, (xmRand(&rs) - 0.5f) * 1.2f)), len * 0.6f, 3 + (int)(xmRand(&rs) * 3.0f), (int)(xmRand(&rs) * 3.0f), rs + 1, eye);
            pos += 2.2f + 5.5f * xmRand(&rs) * xmRand(&rs) + 1.5f * xmRand(&rs);                // irregular gaps: mostly short, now and then long
        }
    }
}
// a mistletoe sprig hanging from `top`: stem, drooping leaves, white berries, red ribbon
static void xmMistletoe(Vector3 top, unsigned seed, Vector3 eye) {
    if (Vector3Distance(top, eye) > 130.0f) return;
    Vector3 end = add(top, V3(0, -1.1f, 0));
    DrawCylinderEx(top, end, 0.05f, 0.05f, 4, lerpCol((Color){70, 110, 50, 255}, FOG, smooth01((Vector3Distance(top, eye) - 60.0f) / 90.0f)));
    for (int k = 0; k < 9; k++) {                                // leaves: pairs along the lower stem, drooping outwards
        float a = 6.2831853f * k / 9 + (xmasHash(seed + k) % 100) / 100.0f, h = 0.25f + 0.85f * (k / 9.0f);
        float rr = 0.15f + 0.28f * (1.0f - h / 1.1f);
        xmBall(add(top, V3(cosf(a) * rr, -h, sinf(a) * rr)), 0.14f, (k & 1) ? XM_LEAF1 : XM_LEAF2, eye);
    }
    for (int b = 0; b < 4; b++) {                                // white berries
        float a = 6.2831853f * b / 4 + 0.7f;
        xmBall(add(top, V3(cosf(a) * 0.12f, -0.75f - 0.1f * (b & 1), sinf(a) * 0.12f)), 0.095f, XM_WHITE, eye);
    }
    xmBall(add(top, V3(0.1f, -0.12f, 0)), 0.1f, XM_BERRY, eye);  // ribbon
    xmBall(add(top, V3(-0.1f, -0.12f, 0)), 0.1f, XM_BERRY, eye);
}
static void xmasRoofGreens(const Box *b, int bi, Vector3 eye) {
    float dx = b->x - eye.x, dz = b->z - eye.z;
    if (sqrtf(dx * dx + dz * dz) - b->rad > 130.0f) return;
    static const float P[5][2] = {{0, 0}, {0.5f, 0.5f}, {-0.5f, 0.5f}, {0.5f, -0.5f}, {-0.5f, -0.5f}};
    for (int k = 0; k < 5; k++) {
        float lx = P[k][0] * b->hx, lz = P[k][1] * b->hz;
        xmMistletoe(boxPt(b, lx, lz, b->lo - 0.02f), (unsigned)(bi * 13 + k), eye);
    }
}
static void xmasGreens(Vector3 eye) {
    for (int ti = 0; ti < ntun; ti++) xmasTunnelGreens(&tuns[ti], ti, eye);
    for (int i = 0; i < nbox; i++) { const Box *b = &boxes[i]; if (b->nodraw || b->kind != 1) continue; xmasRoofGreens(b, i, eye); }
}

// Draw everything that is not part of the terrain/obstacle meshes. Call inside BeginMode3D, after drawTunnels.
static void xmasDraw(Camera3D cam3, Vector3 eye) {
    if (!xmasOn) return;
    xmN = 0;
    for (int i = 0; i < npil; i++) if (xmasIsTree(&pil[i])) xmasTreeLights(&pil[i], eye);
    for (int ti = 0; ti < ntun; ti++) xmasTunnel(&tuns[ti], ti, eye);
    for (int i = 0; i < nbox; i++) { const Box *b = &boxes[i]; if (b->nodraw || b->kind > 1) continue; xmasBox(b, i, eye); }
    xmasGreens(eye);
    // draw the collected bulbs as round sprites facing the camera: a soft additive glow (bright centre fading to black), then a solid core
    Vector3 fw = Vector3Normalize(sub(cam3.target, cam3.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(fw, cam3.up)), up = Vector3CrossProduct(right, fw);
    static const float CS[8] = {1.0f, 0.7071f, 0.0f, -0.7071f, -1.0f, -0.7071f, 0.0f, 0.7071f}, SN[8] = {0.0f, 0.7071f, 1.0f, 0.7071f, 0.0f, -0.7071f, -1.0f, -0.7071f};
    rlDrawRenderBatchActive();
    rlDisableBackfaceCulling();
    rlDisableDepthMask();
    BeginBlendMode(BLEND_ADDITIVE);                                                          // glows
    rlBegin(RL_TRIANGLES);
    int vc = 0;
    for (int i = 0; i < xmN; i++) {
        const XmBulb *b = &xmBulbs[i];
        float d = Vector3Distance(b->p, eye), fade = 1.0f - smooth01((d - 70.0f) / 80.0f), nearK = fminf(1.0f, d / 14.0f), rad = b->size * 2.2f * nearK;      // (near ones are capped, or a bulb beside the camera fills the screen)
        if (fade <= 0.02f) continue;
        if (vc > 20000) { rlEnd(); rlDrawRenderBatchActive(); rlBegin(RL_TRIANGLES); vc = 0; }
        unsigned char cr = (unsigned char)(b->c.r * 0.55f * fade), cg = (unsigned char)(b->c.g * 0.55f * fade), cb = (unsigned char)(b->c.b * 0.55f * fade);
        for (int k = 0; k < 8; k++) {
            int k2 = (k + 1) & 7;
            Vector3 e1 = add(b->p, add(mul(right, CS[k] * rad), mul(up, SN[k] * rad))), e2 = add(b->p, add(mul(right, CS[k2] * rad), mul(up, SN[k2] * rad)));
            rlColor4ub(cr, cg, cb, 255); rlVertex3f(b->p.x, b->p.y, b->p.z);
            rlColor4ub(0, 0, 0, 255); rlVertex3f(e1.x, e1.y, e1.z);
            rlColor4ub(0, 0, 0, 255); rlVertex3f(e2.x, e2.y, e2.z);
        }
        vc += 24;
    }
    rlEnd();
    rlDrawRenderBatchActive();
    EndBlendMode();
    rlEnableDepthMask();
    rlBegin(RL_TRIANGLES);                                                                   // bright cores (hexagons)
    vc = 0;
    for (int i = 0; i < xmN; i++) {
        const XmBulb *b = &xmBulbs[i];
        float d = Vector3Distance(b->p, eye), f = smooth01((d - 60.0f) / 90.0f), rad = b->size * 0.5f * fminf(1.0f, d / 14.0f);
        if (f >= 0.99f) continue;
        if (vc > 20000) { rlEnd(); rlDrawRenderBatchActive(); rlBegin(RL_TRIANGLES); vc = 0; }
        Color c = lerpCol(b->c, FOG, f);
        rlColor4ub(c.r, c.g, c.b, 255);
        for (int k = 0; k < 8; k += 1) {
            int k2 = (k + 1) & 7;
            Vector3 e1 = add(b->p, add(mul(right, CS[k] * rad), mul(up, SN[k] * rad))), e2 = add(b->p, add(mul(right, CS[k2] * rad), mul(up, SN[k2] * rad)));
            rlVertex3f(b->p.x, b->p.y, b->p.z); rlVertex3f(e1.x, e1.y, e1.z); rlVertex3f(e2.x, e2.y, e2.z);
        }
        vc += 24;
    }
    rlEnd();
    rlDrawRenderBatchActive();
    rlEnableBackfaceCulling();
}

// a little greeting over the title menu
static void xmasTitle(int cx, int y) {
    if (!xmasOn) return;
    const char *t = "MERRY CHRISTMAS";
    int w = MeasureText(t, 16), x = cx - w / 2;
    for (int i = 0; t[i]; i++) {
        char s[2] = {t[i], 0};
        DrawText(s, x, y, 16, (i & 1) ? (Color){255, 80, 70, 255} : (Color){90, 235, 110, 255});
        x += MeasureText(s, 16) + 1;
    }
}
#endif

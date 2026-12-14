// fern.cpp - cute anime "Fern" companion: live face on the LEFT half, Ollama chat on the RIGHT half.
// Build:  g++ -std=c++17 -O2 -pthread main.cpp -o fern
// Run:    ./fern              (uses model llama3.2:3b)     ./fern mia     (any other Ollama model)
// Needs:  Ollama running (ollama serve), a truecolor terminal, Linux or macOS.
// Chat:   just type and press Enter. Commands: /hair /eyes /new /quit  (PgUp/PgDn scroll, Ctrl+C exits)
// Custom personality: create a file named persona.txt next to where you run it (see DEFAULT_PERSONA below).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>
using namespace std;

// ============================ terminal ============================
static volatile sig_atomic_t running = 1;
static void onSig(int) { running = 0; }
static termios orig;
static void termInit() {
    tcgetattr(STDIN_FILENO, &orig);
    termios raw = orig;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0; raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    signal(SIGINT, onSig); signal(SIGTERM, onSig); signal(SIGPIPE, SIG_IGN);
    fputs("\033[?1049h\033[2J\033[?25l", stdout);
}
static void termRestore() {
    tcsetattr(STDIN_FILENO, TCSANOW, &orig);
    fputs("\033[0m\033[?25h\033[?1049l", stdout); fflush(stdout);
}
static int readByte() { unsigned char c; return read(STDIN_FILENO, &c, 1) == 1 ? (int)c : -1; }
static void termSize(int& c, int& r) {
    winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) { c = w.ws_col; r = w.ws_row; }
    else { c = 140; r = 40; }
}

// ============================ math / compositing ============================
struct V3 { float r, g, b; };
struct Px { V3 c; float a; };                              // color + opacity (a = 0 -> transparent)
static V3 operator*(V3 a, float s) { return {a.r * s, a.g * s, a.b * s}; }
static V3 mix(V3 a, V3 b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
static V3 rgb(int r, int g, int b) { return {r / 255.f, g / 255.f, b / 255.f}; }
static float cl(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
static float sm(float a, float b, float x) {              // smoothstep (a > b also works)
    float d = b - a;
    if (fabs(d) < 1e-6f) return x < a ? 0.f : 1.f;
    float t = cl((x - a) / d);
    return t * t * (3 - 2 * t);
}
static void over(Px& d, V3 c, float a) {
    a = cl(a);
    float na = a + d.a * (1.f - a);
    if (na < 1e-5f) return;
    d.c = mix(d.c, c, a / na);
    d.a = na;
}
static float S_ = 50;                                      // pixels per face unit (set every frame)
static float LW = 0.01f;                                   // outline width (~1 pixel)
static float aa(float d) { return cl(0.5f - d * S_); }

static float sdE(float x, float y, float cx, float cy, float rx, float ry) {
    float px = x - cx, py = y - cy;
    float k0 = sqrt(px * px / (rx * rx) + py * py / (ry * ry));
    float k1 = sqrt(px * px / (rx * rx * rx * rx) + py * py / (ry * ry * ry * ry));
    return k1 > 1e-9f ? k0 * (k0 - 1.f) / k1 : -min(rx, ry);
}
static float sdEr(float x, float y, float cx, float cy, float rx, float ry, float ang) {
    float c = cos(ang), s = sin(ang), dx = x - cx, dy = y - cy;
    return sdE(dx * c + dy * s, -dx * s + dy * c, 0, 0, rx, ry);
}
static float sdSeg(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = cl((pax * bax + pay * bay) / (bax * bax + bay * bay));
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrt(dx * dx + dy * dy);
}

// ============================ palettes ============================
struct HairPal { V3 shadow, mid, light, line; };
static const HairPal HAIRS[4] = {
    {rgb(34, 30, 86),    rgb(58, 52, 124),   rgb(150, 140, 230), rgb(12, 10, 34)},     // Fern's dark violet
    {rgb(228, 176, 80),  rgb(253, 224, 128), rgb(255, 250, 208), rgb(132, 86, 34)},    // blonde
    {rgb(222, 110, 160), rgb(255, 160, 200), rgb(255, 228, 242), rgb(132, 50, 92)},    // pink
    {rgb(150, 160, 190), rgb(214, 222, 240), rgb(255, 255, 255), rgb(70, 76, 112)},    // silver
};
struct EyePal { V3 top, mid, bot; };
static const EyePal EYES[4] = {
    {rgb(44, 36, 128),  rgb(104, 92, 214), rgb(190, 180, 255)},   // blue-purple
    {rgb(34, 44, 140),  rgb(70, 130, 235), rgb(140, 238, 255)},   // blue
    {rgb(20, 100, 90),  rgb(60, 190, 140), rgb(190, 255, 200)},   // green
    {rgb(140, 30, 60),  rgb(235, 90, 120), rgb(255, 200, 170)},   // rose
};
static int hairIdx = 0, eyeIdx = 0;
static const V3 LINE_EYE = rgb(52, 30, 56);

// ============================ poses (emotions) ============================
enum { OPEN, TILT, BROWY, BROWARCH, BROWSLOPE, SMILE, MOUTHOPEN, MOUTHW, BLUSH, ANGER, ARC, HEART, TEAR, IRIS, PUPIL, NP };
struct Pose { float p[NP]; };
static const Pose POSES[6] = {
    /* neutral   */ {{0.96f, 0.00f, -0.150f, 0.010f, 0.03f, 0.14f, 0.0f, 0.082f, 0.18f, 0, 0, 0, 0, 1.00f, 0.030f}},
    /* happy     */ {{1.00f, 0.00f, -0.172f, 0.020f, 0.00f, 1.00f, 0.0f, 0.098f, 0.42f, 0, 1, 0, 0, 1.00f, 0.030f}},
    /* sad       */ {{0.88f, -0.22f, -0.140f, 0.000f, 0.30f, -0.80f, 0.0f, 0.078f, 0.04f, 0, 0, 0, 1, 1.06f, 0.034f}},
    /* angry     */ {{0.80f, 0.16f, -0.140f, 0.000f, -0.20f, -0.35f, 0.0f, 0.078f, 0.30f, 0.4f, 0, 0, 0, 0.98f, 0.026f}},   // cute pout
    /* surprised */ {{1.22f, 0.00f, -0.205f, 0.022f, 0.00f, 0.00f, 1.3f, 0.045f, 0.10f, 0, 0, 0, 0, 0.92f, 0.020f}},
    /* love      */ {{1.00f, 0.00f, -0.172f, 0.020f, 0.00f, 1.00f, 0.0f, 0.098f, 0.48f, 0, 0, 1, 0, 1.00f, 0.030f}},
};
static int emoIndex(const string& t) {
    static const char* N[6] = {"neutral", "happy", "sad", "angry", "surprised", "love"};
    for (int i = 0; i < 6; i++) if (t == N[i]) return i;
    return -1;
}

struct Scene { float W, H, S, t, blink, gx, gy, talk, mo; float P[NP]; };

// ============================ hair (cel-shaded) ============================
static V3 hairColor(float u, float v, float ca, float sa, float dark) {
    const HairPal& H = HAIRS[hairIdx];
    float q = u * ca + v * sa, p = -u * sa + v * ca;
    float s1 = 0.5f + 0.5f * sin(q * 30.f + 2.2f * sin(p * 4.f + q * 2.f));
    float st = 0.5f + 0.5f * sin(q * 118.f + 4.f * sin(p * 9.f));
    V3 c = H.mid;
    c = mix(c, H.shadow, sm(0.42f, 0.30f, s1));
    c = mix(c, H.shadow, 0.55f * sm(0.14f, 0.05f, st));
    c = c * dark;
    float rr = (v - (-0.47f + 0.95f * u * u)) / 0.030f;                          // glossy halo band
    c = mix(c, H.light, sm(1.0f, 0.55f, fabs(rr)) * (0.55f + 0.45f * s1));
    return c;
}
static float fringe(float u) {                              // straight-cut bangs
    return -0.205f + 0.16f * u * u + 0.010f * (1.f - fabs(sin(u * 17.f + 0.6f)));
}
static float lockSd(float u, float v, float side) {          // the two chest-length strands framing the face
    float uc = side * (0.43f + 0.012f * sin(v * 6.f + (side > 0 ? 1.5f : 0.f)));
    float r = 0.042f * (1.f - 0.85f * sm(0.45f, 0.85f, v)) * sm(-0.20f, -0.02f, v);
    r = max(r, 0.002f);
    return max(fabs(u - uc) - r, -0.20f - v);
}

// ============================ skin ============================
static float sdHead(float u, float v) {
    float cy = -0.10f, ry = 0.56f;
    float t = cl((v - cy) / ry);
    return sdE(u, v, 0, cy, 0.40f * (1.f - 0.38f * t * t), ry);
}
static V3 neckCol(float v) {
    V3 c = rgb(244, 208, 190);
    return mix(c, rgb(190, 140, 128), cl(0.65f * exp(-(v - 0.42f) / 0.085f)));
}
static V3 skinBase(float u, float v, const float* P) {
    V3 s = rgb(255, 235, 222);
    float r = sqrt(u * u / 0.16f + (v + 0.10f) * (v + 0.10f) / 0.3136f);
    s = mix(s, rgb(244, 192, 176), 0.28f * pow(cl(r), 3.f));
    float fh = exp(-(u * u / 0.022f + (v + 0.33f) * (v + 0.33f) / 0.006f));
    s = mix(s, rgb(255, 248, 242), 0.35f * fh);
    float bx = fabs(u) - 0.225f, by = v - 0.10f;
    s = mix(s, rgb(255, 122, 148), cl(P[BLUSH] * exp(-(bx * bx / 0.0110f + by * by / 0.0055f))));
    s = mix(s, rgb(232, 72, 72), cl(P[ANGER] * 0.16f * sm(-0.25f, 0.1f, v)));
    float ds = v - fringe(u);
    if (ds > 0.f && fabs(u) < 0.46f) s = mix(s, rgb(206, 146, 124), 0.38f * exp(-ds / 0.035f));
    return s;
}

// ============================ face features ============================
static void paintNose(Px& col, float u, float v) {
    over(col, rgb(214, 148, 130), aa(sdE(u, v, 0.0f, 0.095f, 0.010f, 0.0055f)) * 0.7f);
}
static void paintBlushLines(Px& col, float u, float v, const float* P) {
    float w = sm(0.30f, 0.40f, P[BLUSH]);
    if (w < 0.01f) return;
    float ax = fabs(u);
    if (ax < 0.17f || ax > 0.32f || v < 0.05f || v > 0.15f) return;
    float a = 0;
    for (int k = -1; k <= 1; k++)
        a = max(a, aa(sdSeg(ax, v, 0.225f + k * 0.026f, 0.082f, 0.240f + k * 0.026f, 0.118f) - 0.0028f));
    over(col, rgb(255, 96, 128), a * 0.75f * w);
}
static void paintBrow(Px& col, float u, float v, int side, const float* P) {
    float bx = (u - 0.185f * side) * side;
    float L = 0.108f;
    if (bx < -L - 0.02f || bx > L + 0.02f || v < -0.32f || v > 0.0f) return;
    float t = bx / L;
    float y = P[BROWY] + P[BROWSLOPE] * bx - P[BROWARCH] * (1.f - min(1.f, t * t));
    float hw = 0.0085f * (1.f - 0.78f * pow(cl(t), 2.f)) * (1.f - 0.35f * pow(cl(-t), 2.f));
    float a = aa(fabs(v - y) - hw) * aa(fabs(bx) - L);
    over(col, HAIRS[hairIdx].line * 1.15f, a * 0.9f);
}

static void paintEye(Px& col, float u, float v, int side, const float* P, float blink, float gx, float gy) {
    float ex = (u - 0.185f * side) * side, ey = v + 0.010f;
    if (fabs(ex) > 0.22f || ey < -0.14f || ey > 0.16f) return;

    float es = exp(-((ex * ex) / 0.0110f + (ey + 0.06f) * (ey + 0.06f) / 0.0032f));
    over(col, rgb(226, 140, 156), 0.20f * es);

    float wN = cl(1.f - P[ARC] - P[HEART]), wA = P[ARC], wH = P[HEART];
    const EyePal& E = EYES[eyeIdx];

    if (wN > 0.01f) {
        float o = max(P[OPEN] * (1.f - blink), 0.03f);
        float rx = 0.114f, ry = 0.091f * o;
        float bow = 0.015f * (1.f - cl(o)) * (1.f - min(1.f, (ex * ex) / (rx * rx)));
        float ey2 = ey + P[TILT] * ex - bow;
        float aw = aa(sdE(ex, ey2, 0, 0, rx, ry));
        if (aw > 0.f) {
            float t = ey2 / ry;
            V3 e = mix(rgb(255, 255, 255), rgb(224, 214, 238), sm(-0.1f, -1.f, t) * 0.9f);
            float icx = gx * 0.02f, icy = gy * 0.012f + 0.006f;
            float ri = 0.077f * P[IRIS];
            float dx = ex - icx, dy = ey2 - icy;
            float dI = sqrt(dx * dx + dy * dy);
            float rr = cl(dI / ri);
            float vt = cl(dy / (2.f * ri) + 0.5f);
            V3 ic = vt < 0.5f ? mix(E.top, E.mid, vt * 2.f) : mix(E.mid, E.bot, (vt - 0.5f) * 2.f);
            ic = mix(ic, E.top * 0.45f, sm(0.78f, 1.0f, rr) * 0.85f);
            float ai = aa(dI - ri);
            e = mix(e, ic, ai);
            float pr = P[PUPIL] * 1.25f;
            e = mix(e, rgb(8, 10, 30), aa(sdE(dx, dy, 0, 0, pr * 0.8f, pr * 1.15f)) * ai);
            float h1 = aa(sdE(ex, ey2, icx - 0.028f, icy - 0.032f, 0.022f, 0.026f));
            float h2 = aa(sdE(ex, ey2, icx + 0.030f, icy + 0.030f, 0.011f, 0.011f));
            float h3 = aa(sdE(ex, ey2, icx - 0.036f, icy + 0.012f, 0.005f, 0.005f));
            e = mix(e, rgb(255, 255, 255), max(max(h1, h2), h3) * ai);
            e = e * (1.f - 0.45f * sm(-0.12f, -1.f, t));
            over(col, e, aw * wN);
        }
        float dOut = sdE(ex, ey2, 0, 0, rx + 0.004f, ry + 0.004f);
        float up = sm(0.15f * ry, -0.35f * ry, ey2);
        float th = 0.0070f + 0.009f * cl(ex / rx * 0.8f + 0.35f);                // softer lashes = cuter
        float al = aa(fabs(dOut) - th) * up;
        float dF1 = sdSeg(ex, ey2, rx * 0.80f, -ry * 0.55f, rx + 0.040f, -ry * 0.55f - 0.028f) - 0.0050f;
        al = max(al, aa(dF1));
        float lo = sm(-0.1f * ry, 0.3f * ry, ey2);
        float al2 = aa(fabs(dOut) - 0.0025f) * lo * 0.55f;
        float dC = sdE(ex, ey2, 0, 0, rx + 0.002f, ry + 0.030f);
        over(col, rgb(170, 110, 104), aa(fabs(dC) - 0.0015f) * up * 0.35f * cl(o));
        over(col, LINE_EYE, max(al, al2) * wN);
    }
    if (wA > 0.01f) {
        float rx = 0.105f;
        float xr = min(1.f, (ex * ex) / (rx * rx));
        float ya = -0.050f * (1.f - xr) + 0.015f;
        float d = fabs(ey - ya) - 0.0110f * (1.f - 0.45f * xr);
        over(col, LINE_EYE, aa(d) * aa(fabs(ex) - rx) * wA);
    }
    if (wH > 0.01f) {
        float sz = 0.078f;
        float hx = ex / sz, hy = -(ey + 0.004f) / sz + 0.25f;
        float a2 = hx * hx + hy * hy - 1.f;
        float f = a2 * a2 * a2 - hx * hx * hy * hy * hy;
        float ah = sm(0.07f, -0.07f, f);
        V3 hc = mix(rgb(255, 60, 110), rgb(255, 150, 180), cl(0.5f - hx * 0.3f - hy * 0.3f));
        over(col, hc, ah * wH);
        float hl = aa(sqrt((hx + 0.45f) * (hx + 0.45f) + (hy - 0.45f) * (hy - 0.45f)) * sz - 0.012f);
        over(col, rgb(255, 255, 255), hl * ah * 0.7f * wH);
    }
    if (P[TEAR] > 0.01f) {
        float tx = ex - 0.04f, ty = ey - 0.105f;
        over(col, rgb(170, 220, 255), aa(sdE(tx, ty, 0, 0, 0.013f, 0.024f)) * 0.8f * P[TEAR]);
        over(col, rgb(255, 255, 255), aa(sdE(tx, ty, -0.004f, -0.008f, 0.004f, 0.004f)) * 0.8f * P[TEAR]);
    }
}

static void paintMouth(Px& col, float u, float v, const float* P, float mo) {
    float Wm = P[MOUTHW], cy = 0.275f;
    float ax = fabs(u);
    if (ax > Wm + 0.01f || v < cy - 0.07f || v > cy + 0.12f) return;
    float x2 = (u * u) / (Wm * Wm);
    float s = max(0.f, 1.f - x2);
    float sp = pow(s, 0.7f);
    float sml = P[SMILE];
    float yl = cy - sml * 0.022f * (1.f - s) + sml * 0.006f * s;
    float g = mo * 0.070f * sp;
    float tu = 0.010f * sp, tl = 0.014f * sp;
    float midU = yl - g * 0.5f, midL = yl + g * 0.5f;
    float topY = midU - tu, botY = midL + tl;
    float cov = aa(max(topY - v, v - botY)) * cl(sp * 10.f);
    if (cov < 0.002f) return;
    V3 c;
    if (g > 0.006f && v > midU && v < midL) {
        float t = (v - midU) / g;
        c = rgb(120, 28, 52);
        if (t < 0.32f) c = rgb(252, 248, 246);
        else if (t > 0.58f) c = mix(c, rgb(238, 112, 132), sm(0.54f, 0.78f, t) * 0.95f);
    } else if (v <= midU) {
        c = mix(rgb(236, 120, 138), rgb(212, 90, 112), sm(topY, midU, v));
    } else {
        c = mix(rgb(244, 134, 150), rgb(224, 104, 124), sm(midL, botY, v));
    }
    float la = aa(fabs(v - yl) - 0.0024f) * (1.f - sm(0.004f, 0.012f, g));
    c = mix(c, rgb(160, 52, 78), la * 0.85f);
    over(col, c, cov);
}

static void paintSparkles(Px& col, float u, float v, float t) {
    static const float SP[4][3] = {{-0.72f, -0.55f, 0.f}, {0.74f, -0.32f, 1.7f}, {-0.70f, 0.30f, 3.1f}, {0.72f, 0.52f, 4.4f}};
    for (const auto& s : SP) {
        float tw = sin(t * 1.4f + s[2]);
        tw = tw > 0 ? tw * tw : 0.f;
        if (tw < 0.05f) continue;
        float dx = u - s[0], dy = v - s[1], sz = 0.055f * tw;
        float th = max(sz * 0.16f, 1.2f / S_);
        float d = min(sdE(dx, dy, 0, 0, sz, th), sdE(dx, dy, 0, 0, th, sz));
        over(col, rgb(236, 230, 255), aa(d));
    }
}

// ============================ the whole picture, one pixel at a time ============================
#define SHAPE(DIST, LINE, FILL) { float _d = (DIST); float _ao = aa(_d - LW); \
    if (_ao > 0) { over(col, (LINE), _ao); float _a = aa(_d); if (_a > 0) over(col, (FILL), _a); } }

static Px shade(const Scene& sc, int xi, int yi) {
    float u = (xi + 0.5f - sc.W * 0.5f) / sc.S, v = (yi + 0.5f - sc.H * 0.5f) / sc.S + 0.025f;
    Px col{{0, 0, 0}, 0.f};
    paintSparkles(col, u, v, sc.t);
    u -= 0.004f * sin(sc.t * 0.9f);
    v -= 0.006f * sin(sc.t * 1.7f);
    const float* P = sc.P;
    const HairPal& H = HAIRS[hairIdx];

    {   // long back hair
        float hw = 0.60f + 0.03f * sin(v * 5.5f + 0.7f);
        SHAPE(min(sdE(u, v, 0, -0.17f, 0.60f, 0.62f), max(fabs(u) - hw, -0.17f - v)),
        H.line, hairColor(u, v, 1, 0, 0.80f));
    }
    {   // neck
        float nw = 0.095f + 0.01f * sm(0.4f, 0.8f, v);
        float a = aa(max(fabs(u) - nw, max(0.30f - v, v - 1.2f)));
        if (a > 0) over(col, neckCol(v), a);
    }
    float dC = sdE(u, v, 0, 1.28f, 0.80f, 0.64f);            // black hooded coat (shoulders)
    SHAPE(dC, rgb(10, 9, 22), mix(rgb(36, 34, 50), rgb(66, 63, 86), cl(0.45f - u * 0.5f - (v - 0.7f) * 0.6f)));
    {   // white buttoned dress showing in the middle
        float w = 0.10f + 0.30f * cl((v - 0.58f) / 0.42f);
        float dP = max(max(fabs(u) - w, 0.56f - v), dC);
        SHAPE(dP, rgb(120, 116, 140), mix(rgb(252, 250, 255), rgb(232, 228, 244), sm(0.0f, 0.4f, fabs(u))));
        for (float by : {0.78f, 0.92f}) {
            float a = aa(sqrt(u * u + (v - by) * (v - by)) - 0.013f);
            if (a > 0) over(col, rgb(236, 196, 96), a);
        }
    }
    {   // frilly collar
        float dCo = sdE(u, v, 0, 0.585f, 0.155f, 0.062f) - 0.007f * (1.f - fabs(sin(u * 42.f))) * sm(0.58f, 0.66f, v);
        SHAPE(dCo, rgb(120, 116, 140), mix(rgb(255, 255, 255), rgb(226, 222, 240), sm(0.55f, 0.64f, v)));
    }
    if (fabs(u) < 0.48f && v > -0.80f && v < 0.52f) {       // head + features
        float dH = sdHead(u, v);
        SHAPE(dH, rgb(176, 108, 100), skinBase(u, v, P));
        if (dH < 0.02f) {
            paintNose(col, u, v);
            paintBlushLines(col, u, v, P);
            paintEye(col, u, v, -1, P, sc.blink, sc.gx, sc.gy);
            paintEye(col, u, v, +1, P, sc.blink, sc.gx, sc.gy);
            paintBrow(col, u, v, -1, P);
            paintBrow(col, u, v, +1, P);
            paintMouth(col, u, v, P, sc.mo);
        }
    }
    {   // straight-cut bangs
        float dCap = sdE(u, v, 0, -0.22f, 0.47f, 0.50f);
        float fr = fringe(u);
        SHAPE(max(dCap, (v - fr) * 0.85f), H.line,
              hairColor(u, v, 1.0f, 0.0f, 0.86f + 0.14f * sm(fr - 0.08f, fr - 0.005f, v)));
    }
    for (int side = -1; side <= 1; side += 2) {              // face-framing side strands
        SHAPE(lockSd(u, v, (float)side), H.line, hairColor(u, v, 1.0f, 0.1f, 0.92f));
    }
    {   // butterfly hair ornament
        float kx = -0.34f, ky = -0.46f;
        float dUL = sdEr(u, v, kx - 0.040f, ky - 0.020f, 0.046f, 0.030f, 0.5f);
        float dUR = sdEr(u, v, kx + 0.040f, ky - 0.020f, 0.046f, 0.030f, -0.5f);
        float dLL = sdEr(u, v, kx - 0.028f, ky + 0.024f, 0.030f, 0.021f, -0.5f);
        float dLR = sdEr(u, v, kx + 0.028f, ky + 0.024f, 0.030f, 0.021f, 0.5f);
        float dB = sdSeg(u, v, kx, ky - 0.034f, kx, ky + 0.034f) - 0.006f;
        V3 wing = mix(rgb(176, 204, 255), rgb(228, 190, 255), cl(0.5f + (u - kx) * 6.f));
        SHAPE(min(min(min(dUL, dUR), min(dLL, dLR)), dB), rgb(50, 42, 110), wing);
        over(col, rgb(50, 42, 110), aa(dB));
    }
    return col;
}

// ============================ Ollama client (plain sockets, no libraries) ============================
static string jsonEscape(const string& s) {
    string o; o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
            else o += (char)c;
        }
    }
    return o;
}
static void putUtf8(string& o, unsigned cp) {
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
}
static bool jsonStringAt(const string& line, const char* key, string& out) {   // finds  "key" : "....."  (spaces optional)
    string pat = string("\"") + key + "\"";
    size_t p = 0;
    for (;;) {
        p = line.find(pat, p);
        if (p == string::npos) return false;
        p += pat.size();
        size_t q = p;
        while (q < line.size() && line[q] == ' ') q++;
        if (q >= line.size() || line[q] != ':') continue;
        q++;
        while (q < line.size() && line[q] == ' ') q++;
        if (q >= line.size() || line[q] != '"') continue;
        p = q + 1;
        break;
    }
    out.clear();
    while (p < line.size()) {
        char c = line[p++];
        if (c == '"') return true;
        if (c != '\\') { out += c; continue; }
        if (p >= line.size()) break;
        char e = line[p++];
        switch (e) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': case 'f': break;
        case 'u': {
            unsigned cp = (unsigned)strtoul(line.substr(p, 4).c_str(), nullptr, 16); p += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && line.compare(p, 2, "\\u") == 0) {
                unsigned lo = (unsigned)strtoul(line.substr(p + 2, 4).c_str(), nullptr, 16); p += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            putUtf8(out, cp); break; }
        default: out += e;
        }
    }
    return true;
}

struct Shared { mutex m; deque<string> toks; bool done = false; string err; };

static void chatThread(shared_ptr<Shared> sh, string body) {
    auto fail = [&](const string& e) { lock_guard<mutex> lk(sh->m); sh->err = e; sh->done = true; };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { fail("socket error"); return; }
    timeval tv{120, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sockaddr_in a{};
    a.sin_family = AF_INET; a.sin_port = htons(11434);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (::connect(fd, (sockaddr*)&a, sizeof a) != 0) {
        close(fd); fail("can't reach Ollama - is it running? (try: ollama serve)"); return;
    }
    string req = "POST /api/chat HTTP/1.1\r\nHost: 127.0.0.1:11434\r\nContent-Type: application/json\r\nContent-Length: "
                + to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    size_t sent = 0;
    while (sent < req.size()) {
        ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, 0);
        if (n <= 0) { close(fd); fail("send failed"); return; }
        sent += (size_t)n;
    }
    string head, decoded, sizeLine, err;
    bool inBody = false, chunked = false;
    int st = 0; size_t remain = 0;
    auto handleLine = [&](const string& line) {
        string c;
        if (jsonStringAt(line, "error", c)) { err = c; return; }
        if (jsonStringAt(line, "content", c) && !c.empty()) { lock_guard<mutex> lk(sh->m); sh->toks.push_back(c); }
    };
    auto feed = [&](const char* d, size_t n) {
        for (size_t i = 0; i < n; i++) {
            char ch = d[i];
            if (chunked) {
                if (st == 0) { if (ch == '\n') { remain = strtoul(sizeLine.c_str(), nullptr, 16); sizeLine.clear(); st = remain == 0 ? 3 : 1; } else if (ch != '\r') sizeLine += ch; continue; }
                if (st == 2) { if (ch == '\n') st = 0; continue; }
                if (st == 3) continue;
                if (st == 1) { decoded += ch; if (--remain == 0) st = 2; }
            } else decoded += ch;
            if (decoded.size() && decoded.back() == '\n') { handleLine(decoded); decoded.clear(); }
        }
    };
    char buf[4096];
    for (;;) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        if (!inBody) {
            head.append(buf, (size_t)n);
            size_t p = head.find("\r\n\r\n");
            if (p == string::npos) continue;
            string h = head.substr(0, p), lh = h;
            for (auto& ch : lh) ch = (char)tolower((unsigned char)ch);
            chunked = lh.find("transfer-encoding: chunked") != string::npos;
            string rest = head.substr(p + 4);
            inBody = true;
            feed(rest.data(), rest.size());
            continue;
        }
        feed(buf, (size_t)n);
    }
    close(fd);
    if (!decoded.empty()) handleLine(decoded);
    lock_guard<mutex> lk(sh->m);
    if (!err.empty()) sh->err = err;
    sh->done = true;
}

// ============================ text helpers for the chat panel ============================
static int cpCount(const string& s) { int n = 0; for (unsigned char c : s) if ((c & 0xC0) != 0x80) n++; return n; }
static size_t cpBytes(const string& s, size_t start, int n) {
    size_t i = start;
    while (i < s.size() && n > 0) { i++; while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++; n--; }
    return i - start;
}
static vector<string> wrapText(const string& text, int width) {
    vector<string> out;
    if (width < 4) width = 4;
    size_t ps = 0;
    while (ps <= text.size()) {
        size_t pe = text.find('\n', ps);
        if (pe == string::npos) pe = text.size();
        string para = text.substr(ps, pe - ps), cur;
        int curLen = 0;
        size_t i = 0;
        while (i <= para.size()) {
            size_t j = para.find(' ', i);
            if (j == string::npos) j = para.size();
            string w = para.substr(i, j - i); i = j + 1;
            if (w.empty()) { if (j >= para.size()) break; else continue; }
            int wl = cpCount(w);
            while (wl > width) {
                if (curLen > 0) { out.push_back(cur); cur.clear(); curLen = 0; }
                size_t nb = cpBytes(w, 0, width);
                out.push_back(w.substr(0, nb)); w.erase(0, nb); wl = cpCount(w);
            }
            if (curLen == 0) { cur = w; curLen = wl; }
            else if (curLen + 1 + wl <= width) { cur += ' '; cur += w; curLen += 1 + wl; }
            else { out.push_back(cur); cur = w; curLen = wl; }
        }
        if (curLen > 0 || para.empty()) out.push_back(cur);
        ps = pe + 1;
        if (pe >= text.size()) break;
    }
    return out;
}
static string trim(const string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

struct Msg { int who; string text; };                        // who: 0 you, 1 fern, 2 info
struct CLine { string label, text; int kind; };

static const char* DEFAULT_PERSONA =
    "You are Fern, a calm, polite and hardworking young mage. You are mature for your age and a little stern, "
    "but you care deeply, like a big sister who looks after the person you talk to. You get shy and flustered when "
    "complimented, you secretly love sweets, and you get cutely annoyed (you pout) when the person is lazy or silly. "
    "You are wholesome and sweet, never flirty or suggestive. "
    "Speak in short, gentle, natural sentences (1-3 sentences). No emojis and no actions in asterisks.";
static const char* TAG_RULES =
    "\nAlways start every reply with exactly one emotion tag in square brackets, chosen from: "
    "[neutral] [happy] [sad] [angry] [surprised] [love]. You may add another tag in the middle of a reply when "
    "your mood changes. Never mention or explain the tags.";

// ============================ main loop ============================
static int toi(float x) { int v = (int)(x * 255.f + 0.5f); return v < 0 ? 0 : (v > 255 ? 255 : v); }
static const unsigned TR = 0x01000000u, DEFC = 0x02000000u;
static unsigned pk(const Px& p) {
    return p.a < 0.5f ? TR : (((unsigned)toi(p.c.r) << 16) | ((unsigned)toi(p.c.g) << 8) | (unsigned)toi(p.c.b));
}

int main(int argc, char** argv) {
    string model = argc > 1 ? argv[1] : "llama3.2:3b";
    string persona = DEFAULT_PERSONA;
    {
        ifstream f("persona.txt");
        if (f) { stringstream ss; ss << f.rdbuf(); string p = trim(ss.str()); if (!p.empty()) persona = p; }
    }
    persona += TAG_RULES;

    termInit();
    mt19937 rng(random_device{}());
    auto rnd = [&]() { return (rng() & 0xFFFF) / 65535.f; };
    auto now = []() { return chrono::duration<double>(chrono::steady_clock::now().time_since_epoch()).count(); };

    // face state
    int emo = 0;
    double emoUntil = 0;
    float cur[NP];
    for (int i = 0; i < NP; i++) cur[i] = POSES[0].p[i];
    Scene sc{};
    double t0 = now(), last = t0, nextBlink = 2.5, blinkStart = -10, nextGaze = 1.5, talkUntil = 0, nextTalk = 0, lastKey = -10;
    float gtx = 0, gty = 0, level = 0, ltarget = 0, listen = 0;
    int pc = 0, pr = 0;
    bool first = true;
    vector<unsigned> prevT, prevB;

    // chat state
    vector<Msg> msgs;
    vector<pair<string, string>> hist;
    vector<CLine> lines;
    string inputBuf, rawReply, shown, pend, escBuf;
    bool chatDirty = true, busy = false, got = false;
    int scrollOff = 0, escS = 0, areaH = 10;
    shared_ptr<Shared> cursh;
    msgs.push_back({1, "...hello. I'm Fern. What do you need?"});

    auto startRequest = [&]() {
        string body = "{\"model\":\"" + jsonEscape(model) + "\",\"stream\":true,\"keep_alive\":\"30m\","
                      "\"options\":{\"temperature\":0.8,\"num_ctx\":4096},\"messages\":[{\"role\":\"system\",\"content\":\""
                      + jsonEscape(persona) + "\"}";
        size_t from = hist.size() > 24 ? hist.size() - 24 : 0;
        for (size_t i = from; i < hist.size(); i++)
            body += ",{\"role\":\"" + hist[i].first + "\",\"content\":\"" + jsonEscape(hist[i].second) + "\"}";
        body += "]}";
        cursh = make_shared<Shared>();
        thread(chatThread, cursh, body).detach();
        busy = true; got = false;
        rawReply.clear(); shown.clear(); pend.clear();
        msgs.push_back({1, ""});
    };
    auto feedTag = [&](const string& tok, double tn) {      // strips [emotion] tags out of the stream, drives the face
        pend += tok;
        for (;;) {
            size_t lb = pend.find('[');
            if (lb == string::npos) { shown += pend; pend.clear(); break; }
            shown += pend.substr(0, lb); pend.erase(0, lb);
            size_t rb = pend.find(']');
            if (rb == string::npos) {
                if (pend.size() > 16) { shown += pend[0]; pend.erase(0, 1); continue; }
                break;
            }
            string tag = pend.substr(1, rb - 1);
            bool word = !tag.empty() && tag.size() <= 12;
            for (auto& ch : tag) { ch = (char)tolower((unsigned char)ch); if (!isalpha((unsigned char)ch)) word = false; }
            if (word) {
                int ei = emoIndex(tag);
                if (ei >= 0) { emo = ei; emoUntil = tn + 10; }
                pend.erase(0, rb + 1);
            } else { shown += '['; pend.erase(0, 1); }
        }
    };

    while (running) {
        double tn = now();
        float dt = (float)(tn - last); last = tn;
        if (dt > 0.25f) dt = 0.25f;
        double t = tn - t0;

        int cols, rows;
        termSize(cols, rows);
        int W = cols / 2, rowsP = rows - 2, Hpx = rowsP * 2;
        int x0 = W + 3, cw = cols - x0 - 1;
        areaH = max(1, rows - 6);
        if (cols != pc || rows != pr) {
            pc = cols; pr = rows; first = true; chatDirty = true;
            fputs("\033[2J", stdout);
            prevT.assign((size_t)max(W, 1) * max(rowsP, 1), 0);
            prevB.assign((size_t)max(W, 1) * max(rowsP, 1), 0);
        }
        if (W < 24 || rowsP < 12 || cw < 24) {
            printf("\033[1;1H\033[0mterminal too small - maximize the window");
            fflush(stdout);
            this_thread::sleep_for(chrono::milliseconds(200));
            continue;
        }

        // ---- keyboard
        int c;
        while ((c = readByte()) >= 0) {
            if (escS == 1) { escS = (c == '[' || c == 'O') ? 2 : 0; escBuf.clear(); continue; }
            if (escS == 2) {
                if ((c >= '0' && c <= '9') || c == ';') { escBuf += (char)c; continue; }
                if (c == '~') {
                    if (escBuf == "5") scrollOff += max(1, areaH / 2);
                    else if (escBuf == "6") scrollOff = max(0, scrollOff - max(1, areaH / 2));
                    chatDirty = true;
                }
                escS = 0; continue;
            }
            if (c == 27) { escS = 1; continue; }
            if (c == '\r' || c == '\n') {
                string line = trim(inputBuf);
                inputBuf.clear();
                if (line.empty()) continue;
                if (line[0] == '/') {
                    if (line == "/quit" || line == "/exit") running = 0;
                    else if (line == "/hair") hairIdx = (hairIdx + 1) % 4;
                    else if (line == "/eyes") eyeIdx = (eyeIdx + 1) % 4;
                    else if (line == "/new") { hist.clear(); msgs.clear(); msgs.push_back({2, "memory cleared"}); }
                    else msgs.push_back({2, "commands: /hair /eyes /new /quit"});
                } else if (busy) {
                    msgs.push_back({2, "(let her finish first)"});
                } else {
                    msgs.push_back({0, line});
                    hist.push_back({"user", line});
                    startRequest();
                    scrollOff = 0;
                }
                chatDirty = true;
            } else if (c == 127 || c == 8) {
                while (!inputBuf.empty()) {
                    unsigned char lastc = (unsigned char)inputBuf.back();
                    inputBuf.pop_back();
                    if ((lastc & 0xC0) != 0x80) break;
                }
                lastKey = tn;
            } else if (c >= 32) {
                if (inputBuf.size() < 400) inputBuf += (char)c;
                lastKey = tn;
            }
        }

        // ---- tokens from Ollama
        if (busy) {
            deque<string> toks; bool done; string err;
            { lock_guard<mutex> lk(cursh->m); toks.swap(cursh->toks); done = cursh->done; err = cursh->err; }
            for (auto& tk : toks) {
                got = true; rawReply += tk; talkUntil = tn + 0.30;
                feedTag(tk, tn);
                msgs.back().text = trim(shown);
                chatDirty = true;
            }
            if (done) {
                busy = false;
                shown += pend; pend.clear();
                msgs.back().text = trim(shown);
                if (!err.empty()) { msgs.back().who = 2; msgs.back().text = "(" + err + ")"; if (!hist.empty() && hist.back().first == "user") hist.pop_back(); }
                else if (msgs.back().text.empty()) { msgs.pop_back(); }
                else hist.push_back({"assistant", rawReply});
                emoUntil = tn + 8;
                chatDirty = true;
            }
        }
        if (!busy && tn > emoUntil) emo = 0;

        // ---- face animation state
        bool typing = (tn - lastKey < 1.2) && !inputBuf.empty();
        bool waiting = busy && !got;
        float kp = 1.f - exp(-dt * 8.f);
        for (int i = 0; i < NP; i++) cur[i] += (POSES[emo].p[i] - cur[i]) * kp;
        listen += ((typing ? 1.f : 0.f) - listen) * (1.f - exp(-dt * 6.f));
        for (int i = 0; i < NP; i++) sc.P[i] = cur[i];
        sc.P[BROWY] -= 0.014f * listen;
        sc.P[OPEN] *= 1.f + 0.07f * listen;
        if (t >= nextBlink) { blinkStart = t; nextBlink = t + 2.5 + rnd() * 3.5; }
        float bp = (float)((t - blinkStart) / 0.18);
        sc.blink = (bp >= 0.f && bp <= 1.f) ? 1.f - fabs(2.f * bp - 1.f) : 0.f;
        if (typing) { gtx = 0.9f; gty = 0.25f; }                 // looks toward the chat while you type
        else if (waiting) { gtx = -0.8f; gty = -0.9f; }          // looks up-left while "thinking"
        else if (t >= nextGaze) { gtx = (rnd() - 0.5f) * 1.6f; gty = (rnd() - 0.5f) * 1.0f; nextGaze = t + 1.2 + rnd() * 2.5; }
        float kg = 1.f - exp(-dt * 12.f);
        sc.gx += (gtx - sc.gx) * kg; sc.gy += (gty - sc.gy) * kg;
        bool talking = tn < talkUntil;
        if (talking) {
            if (t >= nextTalk) { ltarget = 0.1f + 0.9f * rnd(); if (rnd() < 0.2f) ltarget = 0.f; nextTalk = t + 0.07 + rnd() * 0.08; }
        } else ltarget = 0.f;
        level += (ltarget - level) * (1.f - exp(-dt * 16.f));
        sc.talk = level;
        sc.mo = sc.P[MOUTHOPEN] + level * 0.9f * (1.f - 0.4f * sc.P[MOUTHOPEN]);
        sc.t = (float)t;
        sc.W = (float)W; sc.H = (float)Hpx;
        sc.S = min(Hpx / 1.95f, W / 1.5f);
        S_ = sc.S;
        LW = max(0.006f, 1.0f / S_);

        // ---- render
        string out;
        out.reserve(1 << 16);
        char tmp[64];
        unsigned lfp = 0xFFFFFFFFu, lbp = 0xFFFFFFFFu;
        auto setFg = [&](unsigned cc) {
            if (cc != lfp) { snprintf(tmp, sizeof tmp, "\033[38;2;%u;%u;%um", (cc >> 16) & 255, (cc >> 8) & 255, cc & 255); out += tmp; lfp = cc; }
        };
        auto setBg = [&](unsigned cc) {
            if (cc == lbp) return;
            if (cc == DEFC) out += "\033[49m";
            else { snprintf(tmp, sizeof tmp, "\033[48;2;%u;%u;%um", (cc >> 16) & 255, (cc >> 8) & 255, cc & 255); out += tmp; }
            lbp = cc;
        };
        for (int r = 0; r < rowsP; r++) {                          // face (only changed cells are sent)
            int nextX = -1;
            for (int x = 0; x < W; x++) {
                unsigned ta = pk(shade(sc, x, 2 * r)), tb = pk(shade(sc, x, 2 * r + 1));
                size_t idx = (size_t)r * W + x;
                if (!first && prevT[idx] == ta && prevB[idx] == tb) continue;
                prevT[idx] = ta; prevB[idx] = tb;
                if (x != nextX) { snprintf(tmp, sizeof tmp, "\033[%d;%dH", r + 1, x + 1); out += tmp; }
                bool tt = ta != TR, bb = tb != TR;
                if (!tt && !bb)      { setBg(DEFC); out += " "; }
                else if (tt && !bb)  { setFg(ta); setBg(DEFC); out += "\xE2\x96\x80"; }
                else if (!tt && bb)  { setFg(tb); setBg(DEFC); out += "\xE2\x96\x84"; }
                else                 { setFg(ta); setBg(tb);  out += "\xE2\x96\x80"; }
                nextX = x + 1;
            }
        }
        first = false;

        auto at = [&](int r, int cc) { snprintf(tmp, sizeof tmp, "\033[%d;%dH", r, cc); out += tmp; };
        auto fgc = [&](int r, int g, int b) { snprintf(tmp, sizeof tmp, "\033[38;2;%d;%d;%dm", r, g, b); out += tmp; };

        if (chatDirty) {                                           // chat panel (right half)
            lines.clear();
            for (size_t i = 0; i < msgs.size(); i++) {
                const Msg& m = msgs[i];
                string label = m.who == 0 ? "you: " : (m.who == 1 ? "fern: " : "\xC2\xB7 ");
                string text = m.text;
                if (m.who == 1 && text.empty() && busy && i + 1 == msgs.size()) text = "...";
                int lw = cpCount(label);
                auto w = wrapText(text, cw - lw);
                for (size_t k = 0; k < w.size(); k++) lines.push_back({k == 0 ? label : string(lw, ' '), w[k], m.who});
                lines.push_back({"", "", 3});
            }
            int maxScroll = max(0, (int)lines.size() - areaH);
            scrollOff = min(scrollOff, maxScroll);
            int endIdx = (int)lines.size() - scrollOff, startIdx = max(0, endIdx - areaH);
            at(1, x0); out += "\033[0m"; fgc(200, 185, 255); out += "Fern"; out += "\033[0m"; fgc(110, 106, 140);
            out += "  \xC2\xB7  " + model + (scrollOff > 0 ? "  \xC2\xB7  scrolled (PgDn)" : ""); out += "\033[0m\033[K";
            for (int k = 0; k < areaH; k++) {
                at(3 + k, x0); out += "\033[0m";
                int idx = startIdx + k;
                if (idx < endIdx) {
                    const CLine& L = lines[idx];
                    if (L.kind == 0) fgc(120, 214, 170); else if (L.kind == 1) fgc(200, 185, 255); else fgc(120, 116, 150);
                    out += L.label; out += "\033[0m";
                    if (L.kind == 0) fgc(214, 240, 226); else if (L.kind == 1) fgc(240, 234, 255); else fgc(150, 146, 178);
                    out += L.text; out += "\033[0m";
                }
                out += "\033[K";
            }
            at(rows - 3, x0); fgc(70, 66, 100);
            for (int k = 0; k < cw; k++) out += "\xE2\x94\x80";
            out += "\033[0m";
            chatDirty = false;
        }
        at(rows - 2, x0); out += "\033[0m"; fgc(120, 214, 170); out += "> "; out += "\033[0m";   // input line (every frame)
        if (inputBuf.empty()) { fgc(100, 96, 130); out += "type a message..."; out += "\033[0m"; }
        else {
            string disp = inputBuf;
            int n = cpCount(disp), maxc = cw - 4;
            if (n > maxc) disp = disp.substr(cpBytes(disp, 0, n - maxc));
            out += disp;
        }
        if (fmod(t, 1.0) < 0.55) out += "\xE2\x96\x8C";
        out += "\033[K";

        at(rows - 1, 1);
        out += "\033[0m\033[2K"; fgc(110, 106, 140);
        out += string(" ") + (waiting ? "Fern is thinking..." : busy ? "Fern is typing..." : typing ? "Fern is listening..." : "ready");
        at(rows, 1);
        out += "\033[0m\033[2K"; fgc(110, 106, 140);
        out += " /hair /eyes /new /quit   |   PgUp/PgDn scroll   |   Ctrl+C exit\033[0m";
        fwrite(out.data(), 1, out.size(), stdout);
        fflush(stdout);

        double spent = now() - tn;
        if (spent < 0.05) this_thread::sleep_for(chrono::duration<double>(0.05 - spent));
    }
    termRestore();
    return 0;
}
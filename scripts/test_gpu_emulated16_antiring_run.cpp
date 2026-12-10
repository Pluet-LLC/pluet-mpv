// Second stage of test_gpu_emulated16_antiring.sh: runs the GLSL that the
// extracted pass_sample_separated_gen() emitted (written out by
// test_gpu_emulated16_antiring.c as C++ function bodies) on a column of
// 16-bit samples, once from a real unorm16 texture and once from the same
// samples as rg8 byte pairs (an emulated unorm16), and checks that both give
// the same value, with and without anti-ringing.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// ---- the GLSL subset the generator emits -------------------------------------

struct vec2 {
    float x, y;
    vec2() : x(0), y(0) {}
    explicit vec2(float v) : x(v), y(v) {}
    vec2(float a, float b) : x(a), y(b) {}
};
static vec2 operator+(vec2 a, vec2 b) { return vec2(a.x + b.x, a.y + b.y); }
static vec2 operator-(vec2 a, vec2 b) { return vec2(a.x - b.x, a.y - b.y); }
static vec2 operator*(vec2 a, vec2 b) { return vec2(a.x * b.x, a.y * b.y); }
static vec2 operator*(float s, vec2 a) { return vec2(s * a.x, s * a.y); }
static vec2 &operator*=(vec2 &a, vec2 b) { a = a * b; return a; }
static float dot(vec2 a, vec2 b) { return a.x * b.x + a.y * b.y; }
static vec2 fract(vec2 a) { return vec2(a.x - std::floor(a.x), a.y - std::floor(a.y)); }

struct vec4 {
    float v[4];
    vec4() : v{0, 0, 0, 0} {}
    explicit vec4(float s) : v{s, s, s, s} {}
    vec4(float a, float b, float c, float d) : v{a, b, c, d} {}
    float &operator[](int i) { return v[i]; }
    // Swizzles the unpack expression reads.
    vec2 rg() const { return vec2(v[0], v[1]); }
    vec2 ba() const { return vec2(v[2], v[3]); }
};
#define rg rg()
#define ba ba()
static vec4 operator+(vec4 a, vec4 b) { for (int i = 0; i < 4; i++) a.v[i] += b.v[i]; return a; }
static vec4 operator*(vec4 a, vec4 b) { for (int i = 0; i < 4; i++) a.v[i] *= b.v[i]; return a; }
static vec4 &operator+=(vec4 &a, vec4 b) { a = a + b; return a; }
static vec4 min(vec4 a, vec4 b) { for (int i = 0; i < 4; i++) a.v[i] = std::fmin(a.v[i], b.v[i]); return a; }
static vec4 max(vec4 a, vec4 b) { for (int i = 0; i < 4; i++) a.v[i] = std::fmax(a.v[i], b.v[i]); return a; }
static vec4 clamp(vec4 a, vec4 lo, vec4 hi) { return min(max(a, lo), hi); }
static vec4 mix(vec4 a, vec4 b, float t)
{
    for (int i = 0; i < 4; i++)
        a.v[i] = a.v[i] * (1 - t) + b.v[i] * t;
    return a;
}

// The plane: one column of 16-bit samples, read as a real unorm16 (r16) or
// as its byte pairs in rg8 (the emulation). Nearest texel; the separated
// scaler only reads texel centres.
#define ROWS 8
static uint16_t column[ROWS];
static bool emulated;
struct Tex {} tex;
static vec4 texture(Tex, vec2 c)
{
    int row = (int)std::floor(c.y * ROWS);
    row = row < 0 ? 0 : row >= ROWS ? ROWS - 1 : row;
    uint16_t s = column[row];
    if (emulated)
        return vec4((s & 0xff) / 255.0f, (s >> 8) / 255.0f, 0.0f, 1.0f);
    return vec4(s / 65535.0f, 0.0f, 0.0f, 1.0f);
}
// The kernel: a 4-tap one with negative lobes, as the LUT gives it.
static float kernel[4];
struct Lut {} lut;
static vec4 texture(Lut, vec2) { return vec4(kernel[0], kernel[1], kernel[2], kernel[3]); }
#define LUT_POS(x, lut_size) (x)

#include "emulated16_kernels.inc"

// ---- checks -------------------------------------------------------------------

static int failures;

// Rows 0-3 are the four taps for the output at the centre of row 1.
static float run(vec4 (*fn)(vec2, vec2, vec2), bool emul)
{
    emulated = emul;
    vec2 size(1.0f, (float)ROWS);
    vec2 pt(1.0f, 1.0f / ROWS);
    vec2 pos(0.5f, 1.5f / ROWS);
    return fn(pos, size, pt)[0];
}

static void compare(const char *what, vec4 (*real)(vec2, vec2, vec2),
                    vec4 (*emul)(vec2, vec2, vec2), float want)
{
    float r = run(real, false), e = run(emul, true);
    if (std::fabs(r - e) * 65535 > 0.05f || (want >= 0 && std::fabs(r - want) * 65535 > 0.05f)) {
        std::printf("FAIL: %s: taps %u %u %u %u: real %.2f emulated %.2f",
                    what, column[0], column[1], column[2], column[3],
                    r * 65535, e * 65535);
        if (want >= 0)
            std::printf(" want %.2f", want * 65535);
        std::printf("\n");
        failures++;
    }
}

int main(void)
{
    const float ringing[4] = {-0.1f, 0.6f, 0.6f, -0.1f};
    for (int i = 0; i < 4; i++)
        kernel[i] = ringing[i];

    // The case that broke: the middle taps straddle a high-byte step (511,
    // 512), the outer ones are dark. Real unorm16 rings to 613.8 and the clamp
    // brings it back to 512; on the raw pairs the low bytes (255, 0) and the
    // high bytes (1, 2) each stayed in their own range, so nothing was clamped
    // and the ringing went through.
    uint16_t straddle[4] = {0, 511, 512, 0};
    for (int i = 0; i < 4; i++)
        column[i] = straddle[i];
    compare("ringing over a high-byte step, anti-ringing on",
            real_antiring, emul_antiring, 512 / 65535.0f);
    compare("ringing over a high-byte step, anti-ringing half",
            real_half_antiring, emul_half_antiring, -1);
    compare("ringing over a high-byte step, no anti-ringing",
            real_plain, emul_plain, 613.8f / 65535.0f);

    // A real value the per-byte clamp would cut: 255 and 256 (low bytes
    // 255 and 0, high bytes 0 and 1) with bright outer taps.
    uint16_t cut[4] = {300, 255, 256, 300};
    for (int i = 0; i < 4; i++)
        column[i] = cut[i];
    compare("value next to a high-byte step", real_antiring, emul_antiring, -1);

    // Everything else: random columns and kernels.
    srand(1);
    for (int t = 0; t < 20000; t++) {
        for (int i = 0; i < ROWS; i++)
            column[i] = (uint16_t)(rand() & 0xffff);
        if (t & 1) {
            // Values near one another, where high-byte steps matter most.
            uint16_t b = (uint16_t)(rand() & 0xfff0);
            for (int i = 0; i < ROWS; i++)
                column[i] = (uint16_t)(b + (rand() & 0x1ff) % 0x10);
        }
        float lobe = (rand() % 1000) / 4000.0f;
        kernel[0] = kernel[3] = -lobe;
        kernel[1] = kernel[2] = 0.5f + lobe;
        compare("random, anti-ringing on", real_antiring, emul_antiring, -1);
        compare("random, anti-ringing half", real_half_antiring, emul_half_antiring, -1);
        compare("random, no anti-ringing", real_plain, emul_plain, -1);
        if (failures > 20)
            break;
    }

    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("emulated unorm16 separated scaler: all checks passed\n");
    return 0;
}

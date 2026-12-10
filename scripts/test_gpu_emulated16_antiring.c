// Behavioral regression for mpv patch 0203 (emulated 16-bit unorm planes on
// GLES without norm16), extracted by test_gpu_emulated16_antiring.sh:
// pass_sample_separated_gen() and pass_sample_separated_get_weights() from
// video/out/gpu/video_shaders.c and EMULATED16_UNPACK from video_shaders.h,
// VERBATIM.
//
// This program is the first stage: it runs the extracted generator with a
// stand-in shader cache that collects the GLSL, and writes it out as C++
// function bodies. test_gpu_emulated16_antiring_run.cpp then runs those
// bodies (GLSL's vec2/vec4 subset as C++) on a column of 16-bit samples, so
// the emitted shader itself is what is checked, not a model of it.
//
// What must hold: an emulated plane (each sample a little-endian byte pair in
// rg8) scaled by the first, vertical pass of a separated scaler gives the
// same result as a real unorm16 plane, with and without anti-ringing. The
// anti-ringing clamp takes the min/max of the samples, which is not linear:
// applied to raw byte pairs it bounds the low and the high byte apart, which
// lets ringing through and cuts real values.
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- stand-ins --------------------------------------------------------------

struct gl_shader_cache {
    char text[1 << 16];
    size_t len;
};

static void gl_sc_addf(struct gl_shader_cache *sc, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sc->len += vsnprintf(sc->text + sc->len, sizeof(sc->text) - sc->len, fmt, ap);
    va_end(ap);
}
#define gl_sc_add(sc, s) gl_sc_addf(sc, "%s", s)
#define GLSL(x) gl_sc_add(sc, #x "\n");
#define GLSLF(...) gl_sc_addf(sc, __VA_ARGS__)

struct ra_tex_params { int w, h; };
struct ra_tex { struct ra_tex_params params; };
struct filter_kernel { int size; };
struct scaler_config { float antiring; };
struct scaler {
    struct filter_kernel *kernel;
    struct scaler_config conf;
    struct ra_tex *lut;
};
static void gl_sc_uniform_texture(struct gl_shader_cache *sc, const char *name,
                                  struct ra_tex *tex) {}

#include "emulated16.inc"

// ---- emit -------------------------------------------------------------------

static void emit(FILE *f, const char *name, float antiring, bool emulated16)
{
    static struct gl_shader_cache sc;
    sc.len = 0;
    sc.text[0] = '\0';
    struct filter_kernel kernel = {.size = 4};
    struct ra_tex lut = {.params = {.w = 1, .h = 1}};
    struct scaler scaler = {.kernel = &kernel, .conf = {.antiring = antiring},
                            .lut = &lut};
    pass_sample_separated_gen(&sc, &scaler, 0, 1, emulated16);
    fprintf(f, "static vec4 %s(vec2 pos, vec2 size, vec2 pt)\n{\n"
               "vec4 color;\n%s\nreturn color;\n}\n", name, sc.text);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *f = fopen(argv[1], "w");
    if (!f)
        return 2;
    emit(f, "real_plain", 0.0f, false);
    emit(f, "real_antiring", 1.0f, false);
    emit(f, "emul_plain", 0.0f, true);
    emit(f, "emul_antiring", 1.0f, true);
    emit(f, "emul_half_antiring", 0.5f, true);
    emit(f, "real_half_antiring", 0.5f, false);
    return fclose(f) ? 2 : 0;
}

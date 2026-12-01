// Translates a loose dump from build/shader_fail/ WITHOUT opening the game (fix 27-A).
// Same as the census (tools/census_shaders.c): same default keys (attrs/rts at 0 = float/none,
// glsl=1, vs_out_mask full on FS) but over the .bin files that shader_fail_dump writes (guest code
// with its SPH at 0x50, and c1 separately).
// usage: census_failures <vs|fs|geo|tessc|tesse|comp> <code.bin> [c1.bin]
//        [--attrs 0,1,2,...(32)] [--rts 5,5,...(8)] [--flip_y 0|1] [--depth_minus_one 0|1]
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/maxwell/shader.h"

extern __thread uint32_t maxwell_fail_pc;  // translate.c: pc of the instruction that failed

static uint8_t *read_bin(const char *path, size_t *out_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); fprintf(stderr, "%s vacio\n", path); return NULL; }
    uint8_t *b = malloc((size_t)sz);
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); fprintf(stderr, "%s: short read\n", path); return NULL; }
    fclose(f);
    *out_sz = (size_t)sz;
    return b;
}

static int parse_csv(const char *s, uint8_t *out, int n) {
    const char *p = s;
    int i = 0;
    for (; *p && i < n; ) {
        out[i++] = (uint8_t)strtoul(p, (char **)&p, 0);
        if (*p == ',') p++;
        else if (*p) return -1;
    }
    return *p ? -1 : i;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: census_failures <vs|fs|geo|tessc|tesse|comp> <code.bin> [c1.bin]"
                        " [--attrs 0,1,...(32)] [--rts 5,5,...(8)] [--flip_y 0|1] [--depth_minus_one 0|1]\n");
        return 2;
    }
    int stage = !strcmp(argv[1], "vs") ? STAGE_VERTEX
              : !strcmp(argv[1], "fs") ? STAGE_FRAGMENT
              : !strcmp(argv[1], "geo") ? STAGE_GEOMETRY
              : !strcmp(argv[1], "tessc") ? STAGE_TESS_CTRL
              : !strcmp(argv[1], "tesse") ? STAGE_TESS_EVAL
              : STAGE_COMPUTE;
    size_t sz = 0, c1sz = 0;
    uint8_t *code = read_bin(argv[2], &sz);
    if (!code) return 2;
    uint8_t *c1 = NULL;
    if (argc > 3 && argv[3][0] != '-') c1 = read_bin(argv[3], &c1sz);
    ShaderKey key;
    memset(&key, 0, sizeof key);
    key.glsl = 1;
    if (stage == STAGE_FRAGMENT) key.vs_out_mask = 0xFFFFFFFFu;  // as in the census: full mask
    const char *e;
    if ((e = argv[3]) && !strcmp(e, "--attrs") && argc > 4 && parse_csv(argv[4], key.attr_kind, 32) < 0) { fprintf(stderr, "bad attrs\n"); return 2; }
    if ((e = argv[3]) && !strcmp(e, "--rts") && argc > 4 && parse_csv(argv[4], key.rt_kind, 8) < 0) { fprintf(stderr, "bad rts\n"); return 2; }
    for (int i = 3; i < argc - 1; i++) {
        if (!strcmp(argv[i], "--attrs")) parse_csv(argv[i + 1], key.attr_kind, 32);
        else if (!strcmp(argv[i], "--rts")) parse_csv(argv[i + 1], key.rt_kind, 8);
        else if (!strcmp(argv[i], "--flip_y")) key.flip_y = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--depth_minus_one")) key.depth_minus_one = atoi(argv[i + 1]);
    }
    ShaderInfo *s = maxwell_translate(code, sz, stage, &key, c1, c1sz);
    if (!s) { printf("FAIL: the translator returned no info\n"); return 1; }
    if (!s->msl) {
        printf("FAIL: %s\n", s->error[0] ? s->error : "(no error text)");
        if (maxwell_fail_pc != 0xFFFFFFFFu) printf("failed at instruction pc=%#x\n", maxwell_fail_pc);
        return 1;
    }
    printf("OK: %zu bytes of GLSL\n", strlen(s->msl));
    maxwell_free(s);
    free(code);
    free(c1);
    return 0;
}

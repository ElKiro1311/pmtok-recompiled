// Real shader census of the game (fix 4, point B).
// Translates and builds EVERY program inside the already decompressed .bfsha files and produces a table of
// the ones that fail: per cause (translator error with its instruction, or the first line of the shaderc /
// spirv-val error) how many programs there are and in which files. The translator gets the blob as it comes
// (magics 0x12345678 graphics / 0x12345679 compute; the graphics SPH is at blob+0x30, the code at
// blob+0x80; compute has no SPH). The stage is guessed from the low nibble of SPH+0 (1 vertex, 2 fragment, 3
// geometry); if a program fails with that stage the others are retried and it only counts as a failure if
// ALL of them fail - that way the census does not punish a shader for a bad stage guess.
// usage: census_shaders <file.bfsha> [<file.bfsha> ...]
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/maxwell/shader.h"
#include <shaderc/shaderc.h>
#include <spirv-tools/libspirv.h>

extern __thread uint32_t maxwell_fail_pc;

#define MAX_REASONS 256
static struct {
    char reason[160];
    long count;
    long words[16];   // top-16 bits of the instructions involved (tfail with fail_pc), same order
    char examples[3][128];
    int n_ex;
} reasons[MAX_REASONS];
static int n_reasons;

static void tally(const char *reason, long top16, const char *example) {
    int i = 0;
    while (i < n_reasons && strcmp(reasons[i].reason, reason)) i++;
    if (i == MAX_REASONS) return;
    if (i == n_reasons) { snprintf(reasons[i].reason, sizeof reasons[i].reason, "%s", reason); reasons[i].n_ex = 0; n_reasons++; }
    reasons[i].count++;
    if (top16) reasons[i].words[0] = top16;  // we keep only the first sighting; enough for the table
    if (example && reasons[i].n_ex < 3) snprintf(reasons[i].examples[reasons[i].n_ex++], 128, "%s", example);
}

static long n_total, n_ok, n_fail, n_swpc, n_swpc_brx, n_swpc_pcnt, n_swpc_otro, n_brx_ok;
static long stage_use[6];

// dumps the failing program so it can be reproduced (max 40 per reason overall: build/census_dump/)
static long n_dumps;
static void dump_prog(const char *file, size_t off, const char *tag, const char *src, const char *err, const uint8_t *prog, size_t len) {
    if (n_dumps >= 400) return;
    n_dumps++;
    char path[512], safe[200];
    snprintf(safe, sizeof safe, "%s", strrchr(file, '/') ? strrchr(file, '/') + 1 : file);
    for (char *q = safe; *q; q++) if (*q == '\\') *q = '_';
    snprintf(path, sizeof path, "build/census_dump/%s_%zx_%s.txt", safe, off, tag);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "// %s\n", err ? err : "");
    fprintf(f, "// words:");
    for (size_t i = 0; i + 8 <= len; i += 8) fprintf(f, " %016llx", (unsigned long long)*(const uint64_t *)(prog + i));
    fprintf(f, "\n%s\n", src ? src : "(null)");
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <file.bfsha> ...\n", argv[0]); return 2; }
    shaderc_compiler_t comp = shaderc_compiler_initialize();
    shaderc_compile_options_t opt = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(opt, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
    shaderc_compile_options_set_source_language(opt, shaderc_source_language_glsl);
    spv_context spv = spvContextCreate(SPV_ENV_VULKAN_1_3);

    for (int fa = 1; fa < argc; fa++) {
        FILE *f = fopen(argv[fa], "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", argv[fa]); continue; }
        fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *d = malloc(fsz);
        if (fread(d, 1, fsz, f) != (size_t)fsz) { fprintf(stderr, "short read %s\n", argv[fa]); fclose(f); free(d); continue; }
        fclose(f);

        // candidates: magics at 0x100-aligned offsets
        size_t *offs = malloc((fsz / 0x100 + 2) * sizeof(size_t)), cand_size = 0;
        int *kind = malloc((fsz / 0x100 + 2) * sizeof(int));
        for (size_t o = 0; o + 4 <= (size_t)fsz; o += 0x100) {
            uint32_t m = *(const uint32_t *)(d + o);
            if (m == 0x12345678u) {
                // filter: the SPH must look like an SPH and there must be an EXIT inside the hole
                size_t size = ((o + 0x100 < (size_t)fsz) ? (size_t)fsz : (size_t)fsz);  // refined below with the next
                (void)size;
                uint32_t sph0 = o + 0x34 <= (size_t)fsz ? *(const uint32_t *)(d + o + 0x30) : 0;
                if ((sph0 & 0xF) >= 1 && (sph0 & 0xF) <= 3) { offs[cand_size] = o; kind[cand_size++] = 0; }
            } else if (m == 0x12345679u) {
                offs[cand_size] = o; kind[cand_size++] = 1;
            }
        }
        long f_ok = 0, f_fail = 0, f_total = 0, f_swpc = 0, f_swpc_brx = 0, f_swpc_pcnt = 0, f_swpc_otro = 0, f_brx_ok = 0;
        for (size_t ci = 0; ci < cand_size; ci++) {
            size_t o = offs[ci];
            size_t end = ci + 1 < cand_size ? offs[ci + 1] : (size_t)fsz;
            size_t size = end - o;
            if (size > 0x40000) size = 0x40000;  // sane limit: no real program goes over 256 KB
            // require an EXIT inside the code (discards false positives in data)
            const uint8_t *code = d + o + (kind[ci] ? 0x100 : 0x80);
            if (size <= (size_t)(code - (d + o))) continue;
            size_t nword = (size - (code - (d + o))) / 8;
            if (nword > 65536) nword = 65536;
            int has_exit = 0;
            // EXIT class (top16 = 0xe300): the exact opcode varies (0xe300...000f / ...7000f / ...9000f)
            size_t last_exit_word = 0;
            for (size_t i = 0; i < nword; i++)
                if ((((const uint64_t *)code)[i] >> 48) == 0xe300ull) { has_exit = 1; last_exit_word = i; }
            if (!has_exit) continue;
            // fix 11: cut at the last EXIT (what follows is data/padding that the runtime
            // never reaches: cmax = last EXIT + 8 bytes). Removes the IADD3.I 38d1 and false floats.
            size = (code - (d + o)) + last_exit_word * 8 + 8;
            f_total++;
            n_total++;

            int order[3], no = 0, nib = (int)((*(const uint32_t *)(d + o + 0x30)) & 0xF);
            if (kind[ci]) { order[no++] = STAGE_COMPUTE; }
            else if (nib == 2) { order[no++] = STAGE_FRAGMENT; order[no++] = STAGE_VERTEX; order[no++] = STAGE_GEOMETRY; }
            else if (nib == 3) { order[no++] = STAGE_GEOMETRY; order[no++] = STAGE_VERTEX; order[no++] = STAGE_FRAGMENT; }
            else { order[no++] = STAGE_VERTEX; order[no++] = STAGE_FRAGMENT; order[no++] = STAGE_GEOMETRY; }

            char ex[128]; snprintf(ex, sizeof ex, "%s@%zx", strrchr(argv[fa], '/') ? strrchr(argv[fa], '/') + 1 : argv[fa], o);
            char first_reason[160] = "";
            long first_top16 = 0;
            int done = 0;
            for (int si = 0; si < no && !done; si++) {
                int stage = order[si];
                ShaderKey key;
                memset(&key, 0, sizeof key);
                key.glsl = 1;
                if (stage == STAGE_FRAGMENT) key.vs_out_mask = 0xFFFFFFFFu;
                maxwell_fail_pc = 0xFFFFFFFFu;
                ShaderInfo *info = maxwell_translate(d + o, size, stage, &key, NULL, 0);
                const char *why = NULL;
                char msg[160]; msg[0] = 0;
                long top16 = 0;
                if (!info || !info->msl) {
                    why = "translation";
                    snprintf(msg, sizeof msg, "translation: %s", info && info->error[0] ? info->error : "(no error)");
                    if (maxwell_fail_pc != 0xFFFFFFFFu) {
                        size_t wi = maxwell_fail_pc / 8;
                        if (wi < nword) top16 = (long)(((const uint64_t *)code)[wi] >> 48) & 0xFFFF;
                        char w[64]; snprintf(w, sizeof w, " instr %04llx@pc %x", top16 ? (unsigned long long)(*(const uint64_t *)(code + maxwell_fail_pc) >> 48) : 0ull, maxwell_fail_pc);
                        strncat(msg, w, sizeof msg - strlen(msg) - 1);
                    }
                    if (info) dump_prog(argv[fa], o, "tfail", NULL, msg, code, nword * 8);
                } else {
                    shaderc_shader_kind sk = stage == STAGE_VERTEX ? shaderc_vertex_shader
                                             : stage == STAGE_FRAGMENT ? shaderc_fragment_shader
                                             : stage == STAGE_GEOMETRY ? shaderc_geometry_shader : shaderc_compute_shader;
                    shaderc_compilation_result_t res = shaderc_compile_into_spv(comp, info->msl, strlen(info->msl), sk, "census", "main", opt);
                    if (shaderc_result_get_compilation_status(res) != shaderc_compilation_status_success) {
                        why = "shaderc";
                        const char *em = shaderc_result_get_error_message(res);
                        snprintf(msg, sizeof msg, "shaderc: %.140s", em ? em : "?");
                        for (char *q = msg; *q; q++) if (*q == '\n') { *q = 0; break; }
                        dump_prog(argv[fa], o, "cfail", info->msl, msg, code, nword * 8);
                    } else {
                        spv_diagnostic diag = NULL;
                        spv_const_binary_t bin = {(const uint32_t *)shaderc_result_get_bytes(res), shaderc_result_get_length(res) / 4};
                        spv_validator_options vo = spvValidatorOptionsCreate();
                        spv_result_t vr = spvValidateWithOptions(spv, vo, &bin, &diag);
                        spvValidatorOptionsDestroy(vo);
                        if (vr != SPV_SUCCESS) {
                            why = "validacion";
                            snprintf(msg, sizeof msg, "validacion: %.140s", diag && diag->error ? diag->error : "?");
                            for (char *q = msg; *q; q++) if (*q == '\n') { *q = 0; break; }
                            dump_prog(argv[fa], o, "vfail", info->msl, msg, code, nword * 8);
                        } else {
                            done = 1; f_ok++; n_ok++; stage_use[stage]++;
                            // switch loop (pc) (fix 8, point 5): the BRX and the PCNT/CONT
                            // keep it up; the BRX are resolved at runtime with c1 (fix 9:
                            // no const_offset here, nothing is guessed; they count as BRX (runtime))
                            if (strstr(info->msl, "switch (pc)")) {
                                f_swpc++; n_swpc++;
                                if (strstr(info->msl, "pc = t; continue;")) { f_swpc_brx++; n_swpc_brx++; }
                                else if (strstr(info->msl, "pcnt_n")) { f_swpc_pcnt++; n_swpc_pcnt++; }
                                else { f_swpc_otro++; n_swpc_otro++; }
                            }
                        }
                        spvDiagnosticDestroy(diag);
                    }
                    shaderc_result_release(res);
                }
                if (info) maxwell_free(info);
                if (why && !first_reason[0]) { snprintf(first_reason, sizeof first_reason, "%s", msg); first_top16 = top16; }
            }
            if (!done) {
                f_fail++; n_fail++;
                tally(first_reason[0] ? first_reason : "(no reason)", first_top16, ex);
            }
        }
        printf("%-40s programas %5ld  ok %5ld  FAIL %4ld  (magicos crudos %zu)\n", argv[fa], f_total, f_ok, f_fail, cand_size);
        fflush(stdout);
        free(offs); free(kind); free(d);
    }

    printf("\n== TOTAL: %ld programs, %ld ok, %ld failures ==\n", n_total, n_ok, n_fail);
    printf("with switch (pc): %ld  (BRX (runtime): %ld, PCNT/CONT: %ld, ssy/pbk only: %ld)\n",
           n_swpc, n_swpc_brx, n_swpc_pcnt, n_swpc_otro);
    printf("stages that worked: vs %ld / fs %ld / gs %ld / cs %ld\n", stage_use[0], stage_use[1], stage_use[2], stage_use[5]);
    printf("\n== failure table ==\n");
    // sort by count descending (simple)
    static __typeof__(reasons[0]) swap;
    for (int i = 0; i < n_reasons; i++)
        for (int j = i + 1; j < n_reasons; j++)
            if (reasons[j].count > reasons[i].count) { swap = reasons[i]; reasons[i] = reasons[j]; reasons[j] = swap; }
    for (int i = 0; i < n_reasons; i++) {
        printf("%5ld  %s\n", reasons[i].count, reasons[i].reason);
        for (int e = 0; e < reasons[i].n_ex; e++) printf("         ej: %s\n", reasons[i].examples[e]);
    }
    return 0;
}

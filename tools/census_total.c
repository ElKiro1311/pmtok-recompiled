// REAL census (fix 29 B): walks EVERY file it is given (Python does the extracted/romfs walk and the
// parallelism), decompresses the .zst in memory, looks for programs by the 0x12345678 header (aligned to
// 0x100, SPH at +0x30 with stage nibble 1..5) and by 0x12345679 (compute), and translates each one with the
// default keys (GLSL -> SPIR-V with shaderc + SPIRV-Tools validation). Per file it prints a summary line and a
// JSON with the failing ones, grouping translation failures by 13-bit opcode (named when we know it, table
// below generated from translate.c's OPM).
// usage: census_total <file> [<file> ...]   (each line: FILE\t<path>\t{json} or SUMMARY\t...\t{json})
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/maxwell/shader.h"
#include <shaderc/shaderc.h>
#include <spirv-tools/libspirv.h>
#include <zstd.h>

extern __thread uint32_t maxwell_fail_pc;

static const char *op_name(uint32_t op13) {
    switch (op13) {
    case 0x99d: return "P2R"; case 0x99e: return "R2P"; case 0xa10: return "MUFU";
    case 0xa11: return "PSET"; case 0xa12: return "PSETP"; case 0xa13: return "CSET";
    case 0xa14: return "CSETP"; case 0xa1b: return "VOTE"; case 0xa1f: return "FSWZADD";
    case 0xb7b: return "LEA.HI"; case 0xb7f: return "SHF"; case 0x1bd7: return "TEX.B";
    case 0x1be0: return "TLD4S"; case 0x1be9: return "TXQ"; case 0x1beb: return "TMML";
    case 0x1bec: return "TMML.B"; case 0x1c48: return "BRA"; case 0x1c4a: return "BRX";
    case 0x1c52: return "SSY"; case 0x1c54: return "PBK"; case 0x1c56: return "PCNT";
    case 0x1d7f: return "RED"; case 0x1dda: return "LDG/STG"; case 0x1de2: return "SHFL";
    case 0x1de8: return "LDL/STL"; case 0x1de9: return "LDS/STS"; case 0x1df2: return "LD.c";
    case 0x1dfb: return "LD.attr"; case 0x1dfe: return "ST.attr"; case 0x1e15: return "BAR";
    case 0x1e19: return "S2R"; case 0x1e1e: return "CONT"; case 0x1e1f: return "SYNC";
    default: return NULL;
    }
}

// dumps the failing program (600 global max) so it can be reproduced: build_dev/census_dump/
static long n_dumps;
static void dump_prog(const char *file, size_t off, const char *tag, const char *src, const char *err, const uint8_t *prog, size_t len) {
    if (n_dumps >= 600) return;
    n_dumps++;
    char path[512], safe[200];
    snprintf(safe, sizeof safe, "%s", strrchr(file, '/') ? strrchr(file, '/') + 1 : file);
    for (char *q = safe; *q; q++) if (*q == '\\') *q = '_';
    snprintf(path, sizeof path, "build_dev/census_dump/%s_%zx_%s.txt", safe, off, tag);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "// %s\n", err ? err : "");
    fprintf(f, "// words:");
    for (size_t i = 0; i + 8 <= len; i += 8) fprintf(f, " %016llx", (unsigned long long)*(const uint64_t *)(prog + i));
    fprintf(f, "\n%s\n", src ? src : "(null)");
    fclose(f);
}

static void json_escape(const char *s, char *out, size_t cap) {
    size_t o = 0;
    for (const char *p = s; *p && o + 7 < cap; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch == '"' || ch == '\\') { out[o++] = '\\'; out[o++] = ch; }
        else if (ch < 0x20) o += (size_t)snprintf(out + o, cap - o, "\\u%04x", ch);
        else out[o++] = ch;
    }
    out[o] = 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <file> ...\n", argv[0]); return 2; }
    shaderc_compiler_t comp = shaderc_compiler_initialize();
    shaderc_compile_options_t opt = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(opt, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
    shaderc_compile_options_set_source_language(opt, shaderc_source_language_glsl);
    spv_context spv = spvContextCreate(SPV_ENV_VULKAN_1_3);

    for (int fa = 1; fa < argc; fa++) {
        FILE *f = fopen(argv[fa], "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", argv[fa]); continue; }
        fseek(f, 0, SEEK_END); long fszl = ftell(f); fseek(f, 0, SEEK_SET);
        if (fszl <= 0) { fclose(f); continue; }
        uint8_t *d = malloc((size_t)fszl);
        if (fread(d, 1, (size_t)fszl, f) != (size_t)fszl) { fclose(f); free(d); continue; }
        fclose(f);
        size_t fsz = (size_t)fszl;
        const char *fname = argv[fa];

        // .zst: decompress in memory and work on the loose data
        size_t nlen = strlen(fname);
        uint8_t *free_d = NULL;
        if (nlen > 4 && !strcmp(fname + nlen - 4, ".zst")) {
            unsigned long long dsz = ZSTD_getFrameContentSize(d, fsz);
            if (dsz && dsz != ZSTD_CONTENTSIZE_ERROR && dsz != ZSTD_CONTENTSIZE_UNKNOWN && dsz < (1ull << 31)) {
                uint8_t *dec = malloc((size_t)dsz);
                size_t r = ZSTD_decompress(dec, (size_t)dsz, d, fsz);
                if (!ZSTD_isError(r)) { free_d = d; d = dec; fsz = r; }
                else free(dec);
            }
        }

        // candidates: magics at 0x100-aligned offsets
        size_t *offs = malloc((fsz / 0x100 + 2) * sizeof(size_t)), cand_size = 0;
        int *kind = malloc((fsz / 0x100 + 2) * sizeof(int));
        for (size_t o = 0; o + 0x34 <= fsz; o += 0x100) {
            uint32_t m = *(const uint32_t *)(d + o);
            if (m == 0x12345678u) {
                uint32_t sph0 = *(const uint32_t *)(d + o + 0x30);
                uint32_t nib = sph0 & 0xF;  // 1 vertex, 2 fragment, 3 geometry, 4/5 the game uses them too
                if (nib >= 1 && nib <= 5) { offs[cand_size] = o; kind[cand_size++] = 0; }
            } else if (m == 0x12345679u) {
                offs[cand_size] = o; kind[cand_size++] = 1;
            }
        }

        long f_total = 0, f_ok = 0, f_fail = 0;
        int nfail_printed = 0;  // comma belongs to printed failures, not to candidate index
        printf("FILE\t%s\t[", fname);
        for (size_t ci = 0; ci < cand_size; ci++) {
            size_t o = offs[ci];
            size_t end = ci + 1 < cand_size ? offs[ci + 1] : fsz;
            size_t size = end - o;
            if (size > 0x40000) size = 0x40000;
            const uint8_t *code = d + o + (kind[ci] ? 0x100 : 0x80);
            if (size <= (size_t)(code - (d + o))) continue;
            size_t nword = (size - (code - (d + o))) / 8;
            if (nword > 65536) nword = 65536;
            int has_exit = 0;
            size_t last_exit_word = 0;
            for (size_t i = 0; i < nword; i++)
                if ((((const uint64_t *)code)[i] >> 48) == 0xe300ull) { has_exit = 1; last_exit_word = i; }
            if (!has_exit) continue;  // without EXIT it is not a program (false positives in data)
            size = (code - (d + o)) + last_exit_word * 8 + 8;
            f_total++;

            int order[5], no = 0, nib = (int)((*(const uint32_t *)(d + o + 0x30)) & 0xF);
            if (kind[ci]) { order[no++] = STAGE_COMPUTE; }
            else if (nib == 2) { order[no++] = STAGE_FRAGMENT; order[no++] = STAGE_VERTEX; order[no++] = STAGE_GEOMETRY; order[no++] = STAGE_TESS_CTRL; order[no++] = STAGE_TESS_EVAL; }
            else if (nib == 3) { order[no++] = STAGE_GEOMETRY; order[no++] = STAGE_VERTEX; order[no++] = STAGE_FRAGMENT; order[no++] = STAGE_TESS_CTRL; order[no++] = STAGE_TESS_EVAL; }
            else if (nib == 4) { order[no++] = STAGE_GEOMETRY; order[no++] = STAGE_VERTEX; order[no++] = STAGE_FRAGMENT; }
            else if (nib == 5) { order[no++] = STAGE_FRAGMENT; order[no++] = STAGE_VERTEX; order[no++] = STAGE_GEOMETRY; }
            else { order[no++] = STAGE_VERTEX; order[no++] = STAGE_FRAGMENT; order[no++] = STAGE_GEOMETRY; }

            char ex[160]; snprintf(ex, sizeof ex, "%s@%zx", fname, o);
            char first_reason[200] = "";
            uint32_t first_op13 = 0, first_word_hi = 0;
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
                char msg[200]; msg[0] = 0;
                uint32_t op13 = 0, word_hi = 0;
                if (!info || !info->msl) {
                    why = "translation";
                    snprintf(msg, sizeof msg, "translation: %s", info && info->error[0] ? info->error : "(no error)");
                    if (maxwell_fail_pc != 0xFFFFFFFFu && (size_t)(maxwell_fail_pc / 8) < nword) {
                        uint64_t w = *(const uint64_t *)(code + maxwell_fail_pc);
                        op13 = (uint32_t)(w >> 51);
                        word_hi = (uint32_t)(w >> 32);
                        char wbuf[80];
                        const char *nm = op_name(op13);
                        snprintf(wbuf, sizeof wbuf, " op=%03x(%s) word=%08x...", op13, nm ? nm : "?", word_hi);
                        strncat(msg, wbuf, sizeof msg - strlen(msg) - 1);
                        dump_prog(fname, o, "tfail", NULL, msg, code, nword * 8);
                    }
                } else {
                    shaderc_shader_kind sk = stage == STAGE_VERTEX ? shaderc_vertex_shader
                                             : stage == STAGE_FRAGMENT ? shaderc_fragment_shader
                                             : stage == STAGE_GEOMETRY ? shaderc_geometry_shader
                                             : stage == STAGE_TESS_CTRL ? shaderc_tess_control_shader
                                             : stage == STAGE_TESS_EVAL ? shaderc_tess_evaluation_shader
                                             : shaderc_compute_shader;
                    shaderc_compilation_result_t res = shaderc_compile_into_spv(comp, info->msl, strlen(info->msl), sk, "census", "main", opt);
                    if (shaderc_result_get_compilation_status(res) != shaderc_compilation_status_success) {
                        why = "shaderc";
                        const char *em = shaderc_result_get_error_message(res);
                        snprintf(msg, sizeof msg, "shaderc: %.160s", em ? em : "?");
                        for (char *q = msg; *q; q++) if (*q == '\n') { *q = 0; break; }
                        dump_prog(fname, o, "cfail", info->msl, msg, code, nword * 8);
                    } else {
                        spv_diagnostic diag = NULL;
                        spv_const_binary_t bin = {(const uint32_t *)shaderc_result_get_bytes(res), shaderc_result_get_length(res) / 4};
                        spv_validator_options vo = spvValidatorOptionsCreate();
                        spv_result_t vr = spvValidateWithOptions(spv, vo, &bin, &diag);
                        spvValidatorOptionsDestroy(vo);
                        if (vr != SPV_SUCCESS) {
                            why = "validacion";
                            snprintf(msg, sizeof msg, "validacion: %.160s", diag && diag->error ? diag->error : "?");
                            for (char *q = msg; *q; q++) if (*q == '\n') { *q = 0; break; }
                            dump_prog(fname, o, "vfail", info->msl, msg, code, nword * 8);
                        } else {
                            done = 1; f_ok++;
                        }
                        spvDiagnosticDestroy(diag);
                    }
                    shaderc_result_release(res);
                }
                if (info) maxwell_free(info);
                if (why && !first_reason[0]) {
                    snprintf(first_reason, sizeof first_reason, "%s", msg);
                    first_op13 = op13; first_word_hi = word_hi;
                }
            }
            if (!done) {
                f_fail++;
                char jmsg[400];
                json_escape(first_reason[0] ? first_reason : "(no reason)", jmsg, sizeof jmsg);
                char jfile[400];
                json_escape(fname, jfile, sizeof jfile);
                const char *nm = op_name(first_op13);
                printf("%s{\"off\":\"%zx\",\"reason\":\"%s\",\"op13\":%u,\"name\":\"%s\"}",
                       nfail_printed++ ? "," : "", o, jmsg, first_op13, nm ? nm : "");
                (void)jfile; (void)ex;
            }
        }
        printf("]\n");
        printf("SUMMARY\t%s\t{\"total\":%ld,\"ok\":%ld,\"fail\":%ld,\"candidatos\":%zu}\n", fname, f_total, f_ok, f_fail, cand_size);
        fflush(stdout);
        free(offs); free(kind); if (free_d) free(free_d); free(d);
    }
    return 0;
}

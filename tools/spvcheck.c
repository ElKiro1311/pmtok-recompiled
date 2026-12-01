// Builds GLSL with shaderc (Vulkan 1.3) and validates the SPIR-V with SPIRV-Tools: spvcheck a.glsl [b.glsl ...]
// The scenario is chosen from the content: "local_size" -> compute, "gl_Position" -> vertex, otherwise fragment.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shaderc/shaderc.h>
#include <spirv-tools/libspirv.h>

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: spvcheck file.glsl [...]\n"); return 2; }
    shaderc_compiler_t comp = shaderc_compiler_initialize();
    shaderc_compile_options_t opt = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(opt, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
    shaderc_compile_options_set_source_language(opt, shaderc_source_language_glsl);
    spv_context spv = spvContextCreate(SPV_ENV_VULKAN_1_3);
    int res = 0;
    for (int i = 1; i < argc; i++) {
        FILE *g = fopen(argv[i], "rb");
        if (!g) { fprintf(stderr, "%s does not exist\n", argv[i]); res = 1; continue; }
        fseek(g, 0, SEEK_END); long m = ftell(g); fseek(g, 0, SEEK_SET);
        char *s = malloc(m + 1); if (fread(s, 1, m, g) != (size_t)m) fprintf(stderr, "short read %s\n", argv[i]);
        s[m] = 0; fclose(g);
        shaderc_shader_kind kind = shaderc_fragment_shader;
        if (strstr(s, "local_size")) kind = shaderc_compute_shader;
        else if (strstr(s, "gl_Position")) kind = shaderc_vertex_shader;
        shaderc_compilation_result_t r = shaderc_compile_into_spv(comp, s, m, kind, argv[i], "main", opt);
        if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
            printf("%s: COMPILE FAIL: %s\n", argv[i], shaderc_result_get_error_message(r));
            res = 1;
        } else {
            spv_const_binary_t bin = {(const uint32_t *)shaderc_result_get_bytes(r), shaderc_result_get_length(r) / 4};
            spv_validator_options vo = spvValidatorOptionsCreate();
            spv_result_t v = spvValidateWithOptions(spv, vo, &bin, NULL);
            spvValidatorOptionsDestroy(vo);
            if (v != SPV_SUCCESS) { printf("%s: VALIDATE FAIL (%d)\n", argv[i], (int)v); res = 1; }
            else printf("%s: OK (%zu palabras SPIR-V)\n", argv[i], bin.wordCount);
            if (getenv("SPVSAVE")) {  // SPVSAVE=1: dump the SPIR-V to <glsl>.out.spv for try_pipe
                char out[1024]; snprintf(out, sizeof out, "%s.out.spv", argv[i]);
                FILE *o = fopen(out, "wb");
                if (o) { fwrite(shaderc_result_get_bytes(r), 1, shaderc_result_get_length(r), o); fclose(o); }
            }
        }
        shaderc_result_release(r);
        free(s);
    }
    spvContextDestroy(spv);
    shaderc_compile_options_release(opt);
    shaderc_compiler_release(comp);
    return res;
}

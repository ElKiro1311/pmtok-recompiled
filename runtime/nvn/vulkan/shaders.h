// Shader compilation and reflection for the Vulkan backend (shaders.c).
#pragma once
#include <stddef.h>

#include "vk.h"

typedef struct { uint32_t set, binding; VkDescriptorType type; } VkBindingInfo;

void vk_shaders_init(void);
// Pipeline cache file (device.c): path chosen by EOWRECOMP_PIPE_CACHE, and saving (periodic in
// exec.c; a forced close like the one in tools/try_run.py does not go through the clean shutdown).
const char *vk_pipeline_cache_path(void);
void vk_pipeline_cache_save(void);
uint32_t *vk_glsl_to_spirv(const char *src, int stage, const char *name, size_t *nwords);  // malloc'd, NULL on error
void vk_spv_cache_path(const char *src, int stage, char path[64]);  // cache/spirv path (33: hung-pipeline dump)
VkShaderModule vk_module(const uint32_t *spv, size_t nwords);
// Descriptor bindings declared by a SPIR-V module.
int vk_reflect(const uint32_t *spv, size_t nwords, VkBindingInfo *out, int max);
VkDescriptorSetLayout vk_set_layout(const VkBindingInfo *b, int n, uint32_t set, VkShaderStageFlags stages);

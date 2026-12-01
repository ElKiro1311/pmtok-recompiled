# PERFORMANCE — the path of every draw (26-D; panoramic view: ~1330 draws/frame)

PER DRAW (draw_, exec.c:3599): 1) shader key vkey/fkey (32 attrs + 8 rt, ~40 accesses) and
`prog_hash` FNV ~120 B + open table PROG_TAB (get_program 1612); 2) memoised FS hash (last_fs,
0x200 B only if it changes); 3) alias/feedback/snapshots; 4) begin_pass + vk_cmd; 5) **PipeKey** (~150 B
of attr_fmt[32] etc.) built and hashed on EVERY draw + PIPE_TAB table (3678-3725); 6) dynamic
state with the ss_ cache (now only written if it differs); 7) **stage_set × 2** (vertex + fragment, 3269):
`vk_alloc_set` = **vkAllocateDescriptorSets once per set**, walks binds twice, texture_info per tex
(per-frame view memo, 3208), `copy_dedupe` for rscale (1056 B, VARIES per draw: own tex_sc)
and tint (0 → dedupe OK), cbuf_info: DRV 2 KB per stage (dedupe ✓) and cbuks through `guest_copy` (shared
by range ✓), **vkUpdateDescriptorSets ~6-10 writes per set**; 8) vkCmdBindDescriptorSets (always
new ones); 9) indices (guest_direct zero-copy or scan+copy) and vertex streams (ss.vb cache ✓);
10) vkCmdDraw. EOWRECOMP_VK_PROF splits it: prof_key (1-5), prof_sets (7), prof_vtx (9), prof_pre.

WHAT REPEATS IN ONE FRAME (×1330): 2660 vkAllocateDescriptorSets + 2660 vkUpdateDescriptorSets
(16-20k descriptor writes) — out of pools of 8192: ~1 new pool every 3 frames; 1330 builds+hashes of
PipeKey and ShaderKey; 1330 copies of rscale, 1056 B (dedupe does not help: it almost always changes);
~2400 texture lookups (already with a view memo); the rest already caches (ss_, guest_copy, last_fs).

THE 3 CHANGES THAT PAY MOST (measure before/after with EOWRECOMP_VK_PROF=1 and pacing.py):
1. **Descriptor set cache by content** (within the submission: the key = layout + the
   normalised writes — texture ids, UBO ranges, dedupe slots): hit → rebind the SAME set with
   no alloc and no update. It takes the 2660 allocs/updates down to ~200/frame. It also kills the repeated
   rscale copy (identical content reuses). MEDIUM RISK: an incomplete key = corrupted image
   (verifiable with regression.py + screenshots). Smaller alternative: VK_KHR_push_descriptor (a single
   call, no pools).
2. **Shortcut for repeated keys**: keep the last (program,vkey/fkey) and the last PipeKey of the
   slot: 1-2 memcmp before hashing (consecutive draws usually repeat everything). LOW RISK
   (only the search order; no semantic change).
3. **rscale + tint through push constants** (vp_sx/sy/ox/oy + 32 B of tint fit in 128 B): removes the
   descriptor write and the 1056 B copy per draw. MEDIUM-LOW RISK: touches translate.c and the
   GLSL templates (uniform → push constant), identical image, verifiable.
Minor: bigger set pools (fewer vkCreateDescriptorPool), expand_indices for non-native
topologies (a copy per draw in geometry without an index buffer).
# Loads (fix 25-E — the plan only, nothing implemented)

What we have: when loading Toad Town the main thread loses ~1.5 s twice (build/regression.log,
t=107.9→112.1):

1. **t=109.6, frame 3175: 1539 ms uploading 0.5 MB.** The game reads dozens of `*.bfres.zst` /
   `*.bin.zst` files (map/field/W1G1_KinokoTown.bfres.zst, gobj, sobj, script) through our `[fs] read`.
   The cost is NOT the upload: it is the zstd decompression and the bfres parsing that the GAME
   itself does on the main thread (plus the IO of each read).
2. **t=112.1, frame 3198: 1444 ms uploading 2,303.9 MB in ONE frame.** After registering the map's
   textures, the first real upload decodes ASTC + deswizzles the whole map in a single
   frame (the 7 threads help, but all the work lands between two consecutive draws).

Plan:

1. **Measure first (our own counters):** ms accumulated inside fs read (open/read), in the
   mappings and in the game thread's waits, printed in the `[mem]`/`[vk]` line per level. That
   separates the game's zstd/parse cost (not ours) from ours (IO + upload), and decides
   with numbers where to attack. Goal: know how many of the 1539 ms are theirs and how many ours.
2. **Pre-warm textures on the 7 threads:** when the game registers a texture (nvnTexture
   initialize / texture pool) and its source block is already in guest memory, queue the ASTC
   decoding + deswizzle on the 7 workers KEEPING the result in the texture's own memory
   (not in the transient ring). The first use validates with `vk_pages_changed`: if the guest memory
   of the block has not changed since the pre-decode, the result is used and the first upload is a
   copy; if it changed (or there was none), it is decoded as today.
   The rule "never draw with a texture whose first upload is not done" does NOT change: the
   pre-warm only brings the work forward; if it is not ready, it is waited for/uploaded as today.
   The 2,303 MB of the single frame are spread over the previous frames (the game registers textures
   throughout the loading screen), and the 1539 ms of point 1 only goes down if the measurement says
   the IO/zstd is ours (mapping the .zst files with ours and letting the game decompress does not
   avoid it; pre-decoding it ourselves does, when the block does not change).

Success criterion: peak of the texture frame < 400 ms and the whole load < 1 s plus IO, measured with
regression.log (same stretch t=107.9→112.1).
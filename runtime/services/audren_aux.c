// AUX effect (audren type 2): a send ring and a return ring between the CPU (the game processes the audio) and the DSP
// (us). PURE logic (no SDL, no guest pointers) so the unit test runs it exactly as it runs inside the game.
//
// The protocol, as read in the game's SDK (nn::audio::ReadAuxBuffer, sdk+0x148f10, and WriteAuxBuffer, sdk+0x1490d0):
//   send:    the CPU reads whatever lies between its read_offset (CPU half) and the DSP half's write_offset.
//   return:  the CPU writes from its write_offset (CPU half) up to the DSP half's read_offset; if both are equal, the
//            whole ring is free.
// The DSP never looks at how much the CPU has written: on every frame it writes one block (C channels back to back, N
// samples each) into the send ring, reads the block at the same position of the return ring, and advances both counters
// by C*N. The return therefore comes out one full ring turn late (30 ms in this game: 6 blocks), which is the margin the
// CPU has. The previous version derived the DSP read_offset from how much the CPU had written: WriteAuxBuffer then saw
// the ring as always full or always empty and the game went silent.
//
// In guest memory a ring's info takes 0x80 bytes: CPU half at +0x00 and DSP half at +0x40 (u32 read_offset,
// write_offset, lost, total); the ring itself at +0x80. Samples: 16-bit PCM stored in int32, the same scale as the
// mixer (±32768 in floating point): the conversion is direct, just like in the DSP.
#include "audren_aux.h"

#include <string.h>

// Returns 0 on success, -1 on null pointers, -2 if count_max < C*N (not even one cycle fits in the ring).
int aux_process(uint32_t N, uint32_t C, uint32_t count_max,
                AuxSide *send_dsp, int32_t *send_buf, const float *const *in,
                AuxSide *ret_dsp, const int32_t *ret_buf, float *const *out) {
    if (!send_dsp || !send_buf || !in || !ret_dsp || !ret_buf || !out) return -1;
    if (count_max < (uint64_t)C * N) return -2;
    for (uint32_t i = 0; i < C; i++) if (!in[i] || !out[i]) return -1;
    uint32_t w = send_dsp->write_offset % count_max, rd = ret_dsp->read_offset % count_max;
    for (uint32_t i = 0; i < C; i++) {
        uint32_t p = (w + i * N) % count_max;
        for (uint32_t k = 0; k < N; k++) {
            float v = in[i][k];
            send_buf[(p + k) % count_max] = v > 2147483000.0f ? 2147483000 : v < -2147483000.0f ? -2147483000 : (int32_t)v;
        }
    }
    for (uint32_t i = 0; i < C; i++) {  // (after sending them all: an input may also be an output)
        uint32_t p = (rd + i * N) % count_max;
        for (uint32_t k = 0; k < N; k++) out[i][k] = (float)ret_buf[(p + k) % count_max];
    }
    // the counters last: the CPU reads them to know which block it may touch
    __atomic_store_n(&send_dsp->write_offset, (w + C * N) % count_max, __ATOMIC_RELEASE);
    __atomic_store_n(&ret_dsp->read_offset, (rd + C * N) % count_max, __ATOMIC_RELEASE);
    return 0;
}

// Effect disabled: reset the two DSP halves of the info.
void aux_reset(AuxSide *send_dsp, AuxSide *ret_dsp) {
    if (send_dsp) memset(send_dsp, 0, sizeof *send_dsp);
    if (ret_dsp) memset(ret_dsp, 0, sizeof *ret_dsp);
}

// Header for the AUX effect (audren type 2), shared between runtime/services/audio.c and the game.
#pragma once
#include <stdint.h>

// One half of a ring's info (u32 read_offset, write_offset, lost, total).
// In the guest: CPU half at +0x00, DSP half at +0x40, ring at +0x80.
typedef struct {
    uint32_t read_offset, write_offset, lost, total;
} AuxSide;

int aux_process(uint32_t N, uint32_t C, uint32_t count_max,
                AuxSide *send_dsp, int32_t *send_buf, const float *const *in,
                AuxSide *ret_dsp, const int32_t *ret_buf, float *const *out);

void aux_reset(AuxSide *send_dsp, AuxSide *ret_dsp);

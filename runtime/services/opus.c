// hwopus: the hardware Opus decoder (nn::codec), with libopus. The game's music and cutscene
// audio come as .opus packets (sound/stream/*.opus, 48 kHz) decoded through this service into
// PCM that feeds audren voices. The manager's numbering is not pinned for this SDK build:
// Measured: cmd 1 carries two u32 scalars (48000, 2) and nothing our IPC parsed as a
// handle/buffer — so cmd 1 is handled both as OpenHardwareOpusDecoder (when a handle/buffer
// came along) and as GetWorkBufferSize (bare scalars), and every request logs.
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <opus/opus.h>

#include "../hle.h"
#include "../ipc.h"

typedef struct {
    OpusDecoder *dec;
    uint32_t rate;
    uint32_t channels;
} OpusDec;

// Work size of the real decoder (bytes); the SDK only allocates it and hands it back — our
// decoder state lives host-side, so the exact value just needs to be plausible.
static uint32_t opus_work_size(uint32_t rate, uint32_t channels) {
    (void)rate;
    opus_int32 sz = opus_decoder_get_size((int)channels);
    return (uint32_t)sz + 0x1000;
}

static void opus_close(Service *s) {
    OpusDec *d = s->state;
    if (d) opus_decoder_destroy(d->dec);
    free(d);
}

// IHardwareOpusDecoder: decode one interleaved packet. cmd 0 DecodeInterleavedOld,
// 1 WithPerfOld, 4 WithReset, 5 WithPerfAndReset (multistream variants 2/3/6/7 unused: the
// game's streams are stereo). The whole A buffer is the packet, the whole B buffer receives
// PCM16. The return is the decoded size in bytes; the WithReset variants also report whether
// the packet asked for a decoder reset (libopus has no such flag: never).
static void opus_decode_cmd(Service *s, IpcReq *req, IpcResp *resp, int with_perf, int with_reset) {
    OpusDec *d = s->state;
    IpcBuf *in = in_buf(req, 0), *out = out_buf(req, 0);
    if (!d || !d->dec || !in || !out) { resp->result = 1; return; }
    int cap = (int)(out->size / (2 * d->channels));
    int n = opus_decode(d->dec, (const unsigned char *)(uintptr_t)in->addr, (opus_int32)in->size,
                        (opus_int16 *)(uintptr_t)out->addr, cap, 0);
    if (n < 0) {
        static int warned;
        if (!warned++) LOG("[hwopus] decode failed: %s (%u bytes in, cap %d)\n", opus_strerror(n),
                           (unsigned)in->size, cap);
        resp->result = 1;
        return;
    }
    {
        static int logged;
        if (logged++ < 8) LOG("[hwopus] decode ok: %u B in -> %d samples (%u B out)\n", (unsigned)in->size, n,
                              (unsigned)n * 2 * d->channels);
    }
    OUT(uint32_t, 0) = (uint32_t)n * 2 * d->channels;
    if (with_perf) OUT(uint64_t, 8) = 0;
    if (with_reset) OUT(uint32_t, with_perf ? 16 : 8) = 0;
    resp_size(resp, with_perf ? 24 : 16);
}

static void hwopus_decoder(Service *s, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 0: opus_decode_cmd(s, req, resp, 0, 0); break;  // DecodeInterleavedOld
    case 1: opus_decode_cmd(s, req, resp, 1, 0); break;  // DecodeInterleavedWithPerfOld
    case 4: opus_decode_cmd(s, req, resp, 0, 1); break;  // DecodeInterleavedWithReset
    case 5: opus_decode_cmd(s, req, resp, 1, 1); break;  // DecodeInterleavedWithPerfAndReset
    default: LOG("[hwopus] decoder cmd %u (ok)\n", req->cmd); break;
    }
}

SERVICE("hwopus", hwopus) {
    LOG("[hwopus] cmd %u scalars %08x %08x (x%d a%d b%d c%d, copy %d move %d)\n", req->cmd,
        req->data_size >= 4 ? IN(uint32_t, 0) : 0, req->data_size >= 8 ? IN(uint32_t, 4) : 0,
        req->nx, req->na, req->nb, req->nc, req->ncopy, req->nmove);
    switch (req->cmd) {
    case 0:
    case 1:  // The game's numbering puts Open at cmd 1: it sends exactly two u32 scalars
             // (48000, 2) = (rate, channels) and nothing else, then closes when we answer
             // with a work size — so bare (rate, ch) opens; anything else with handles
             // opens too.
        {
            uint32_t rate = IN(uint32_t, 0), ch = IN(uint32_t, 4);
            OpusDec *d = calloc(1, sizeof *d);
            int err;
            d->dec = opus_decoder_create((opus_int32)(rate ? rate : 48000), ch ? (int)ch : 2, &err);
            d->rate = rate, d->channels = ch ? ch : 2;
            if (!d->dec) { LOG("[hwopus] decoder create failed: %s\n", opus_strerror(err)); free(d); resp->result = 1; break; }
            Service *svc = service_new("IHardwareOpusDecoder", hwopus_decoder, d);
            svc->on_close = opus_close;
            ipc_return_object(resp, svc);
            LOG("[hwopus] opened %u Hz, %u ch\n", rate, ch);
            break;
        }
    case 2:
    case 3:
        OUT(uint32_t, 0) = opus_work_size(IN(uint32_t, 0), IN(uint32_t, 4));
        resp_size(resp, 4);
        break;
    default: LOG("[hwopus] (unhandled)\n"); break;
    }
}

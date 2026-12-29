// The Switch 2's video decoder API as the host serves it (hle_codec_video.c), without a guest: the buffer protocol, results, sync handles, sync point events and the
// readback, on synthetic red key frames: 16x16 VP9 and VP8 (the ones t_movie_vpx.c decodes) and a 64x64 H.264 baseline frame (ffmpeg's libx264, SEI removed); no game data. The SystemEvent functions are stubs that record each event's state.
#include "../hle.h"
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#include "../hle_movie.c"
#include "../hle_codec_video.c"
#include "../hle_movie_avc.c"
#include <assert.h>

static uint64_t g_now = 1;   // the movie clock's time, set by the test
uint64_t now_ns(void) { return g_now; }
__thread _Atomic int dm_host_work;   // hle_thread.c
static struct { void *ev; int bound, set; } g_ev[16];
static int ev_slot(void *e) { for (int i = 0; i < 16; i++) if (g_ev[i].ev == e) return i; for (int i = 0; i < 16; i++) if (!g_ev[i].ev) { g_ev[i].ev = e; return i; } abort(); }
void hle_bind_system_event(void *e, int autoclear) { (void)autoclear; g_ev[ev_slot(e)].bound = 1; }
void hle_signal_system_event(void *e) { g_ev[ev_slot(e)].set = 1; }
void hle_clear_system_event(void *e) { g_ev[ev_slot(e)].set = 0; }
static int ev_set(void *e) { return g_ev[ev_slot(e)].set; }
static void destroy_ev(void *e) { g_ev[ev_slot(e)].bound = g_ev[ev_slot(e)].set = 0; }   // nn::os::DestroySystemEvent: closing the handle unbinds the event
void *guest_sym(const char *n) { return !strcmp(n, "_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE") ? (void *)destroy_ev : NULL; }

static const uint8_t vp8[] = {
    0xf0,0x02,0x00,0x9d,0x01,0x2a,0x10,0x00,0x10,0x00,0x00,0x47,0x08,0x85,0x85,0x88,
    0x85,0x84,0x88,0x02,0x02,0x02,0x75,0xaa,0x03,0xf8,0x03,0xfa,0x02,0x0d,0x4d,0x18,
    0x00,0xfe,0xfd,0x6e,0xf3,0xff,0xe3,0x99,0x37,0x30,0xc4,0xff,0x8e,0x6d,0xff,0xf1,
    0x61,0x3c,0x0e,0x28,0xc8,0xff,0xf1,0x51,0x00,
};
static const uint8_t h264[] = {   // Annex B: SPS, PPS, one IDR slice
    0x00,0x00,0x00,0x01,0x67,0x42,0xc0,0x0a,0xdc,0x42,0x6c,0x04,0x40,0x00,0x00,0x03,0x00,0x40,0x00,0x00,0x0c,0xa3,0xc4,0x89,
    0xe0,0x00,0x00,0x00,0x01,0x68,0xce,0x0f,0xc8,0x00,0x00,0x01,0x65,0x88,0x84,0x3a,0x11,0x8a,0x00,0x02,0x18,0xf1,0xc0,0x00,
    0x40,0xf6,0x38,0x00,0x08,0x79,0x49,0xc9,0xc9,0xd7,0x5d,0x75,0xd7,0x5d,0x75,0xd7,0x5d,0x75,0xe0,
};
static const uint8_t vp9[] = {
    0x82,0x49,0x83,0x42,0x00,0x00,0xf0,0x00,0xf6,0x00,0x38,0x24,0x1c,0x18,0x4a,0x00,
    0x00,0x30,0x60,0x00,0x00,0x10,0xbf,0xff,0xf7,0x1d,0xaf,0xff,0xff,0xff,0x5f,0xdf,
    0xff,0xff,0xff,0xf2,0x2a,0xc0,0x00,
};

int main(void) {
    _Alignas(16) static uint8_t dec[0x400], pool[3][0x40], spt[0x80], mem[16 * 16 * 4];
    uint64_t size, align, id; uint32_t idx; cv_sync sync; uint16_t w, h, cw, ch; int64_t ts; bool eos;
    setenv("DM_MOVIE_RATE", "0", 1);   // no rate lines: they would restart the counts the clock test reads
    g_cv_clk = 0;                      // the protocol first, without the movie clock (DM_MOVIE_DROP=0): released buffers fill at once

    // Pools: one picture each, NV12 (format 3, as Bananza asks)
    cv_pref pref = h_cv_pref(16, 16, 3, 0);
    assert(!h_cv_poolsize(&size, &align, &pref, 1) && size >= 16 * 16 * 4 && align == CV_NATIVE_ALIGN);
    for (int i = 0; i < 3; i++) assert(!h_cv_pool(pool[i], mem, size, &pref, 1, 0) && pool_of(pool[i]));

    // Decoder: the submission-ready event is bound in its type and signalled
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3, NULL, 0));
    cv_dec *d = cv_of(dec); assert(d && d->vpx_ok);
    void *ev = NULL; assert(!h_cv_vp9event(&ev, dec) && ev == dec + CV_EVENT_OFF && g_ev[ev_slot(ev)].bound && ev_set(ev));

    // Registering gives the buffer to the decoder and makes it acquirable at once; its sync handle is not signalled before a picture is in the buffer (a client that takes a
    // signalled handle for a picture would find none: NintendoSDK_movie 21 drops such a buffer for good). An empty queue answers 3604
    cv_sync first[2];
    for (uint32_t i = 0; i < 2; i++) assert(!h_cv_vp9reg(dec, i, pool[i], 0));
    for (uint32_t i = 0; i < 2; i++) { assert(!h_cv_vp9acq(&idx, &first[i], dec) && idx == i && first[i].magic == CV_SYNC && first[i].gen == 1 && !h_gs_trywait(&first[i])); }
    assert(h_cv_vp9acq(&idx, &sync, dec) == CV_NONE);
    assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) == CV_NONE);
    assert(d->pcount == 2 && d->buf[0].pending && d->buf[1].pending);

    // Released with no picture in it (a client that hands every buffer over itself): acquirable again with a new handle, its place in the order kept and held once; the
    // handle signals once a picture is in the buffer; the picture's properties and its NV12 / RGBA readback
    h_cv_vp9rel(dec, 0, first[0]);
    assert(d->pcount == 2 && d->pend[d->phead] == 0);
    assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 0 && sync.gen == 2 && !h_gs_trywait(&sync) && !h_gs_trywait(&first[0]));
    assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) == CV_NONE);
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 1000, false) && id == 1);
    assert(h_gs_trywait(&sync) && !h_gs_trywait(&first[1]));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 0) && w == 16 && h == 16 && cw == 16 && ch == 16 && ts == 1000 && !eos);
    uint8_t nv12[16 * 16 * 3 / 2], rgba[16 * 16 * 4];
    assert(!h_cv_nv12(pool[0], 0, 0, 0, 16, 16, nv12, 16, 256, nv12 + 256, 16, 128));
    for (int i = 0; i < 256; i++) assert(abs(nv12[i] - 81) <= 3);
    for (int i = 256; i < 384; i += 2) { assert(abs(nv12[i] - 90) <= 3); assert(abs(nv12[i + 1] - 240) <= 3); }
    uint8_t y[256], uv[128];   // separate planes
    assert(!h_cv_nv12(pool[0], 0, 0, 0, 16, 16, y, 16, 256, uv, 16, 128) && !memcmp(y, nv12, 256) && !memcmp(uv, nv12 + 256, 128));
    assert(!h_cv_rgba(pool[0], 0, 0, 0, 16, 16, rgba, 64, sizeof rgba));
    for (int i = 0; i < 1024; i += 4) assert(rgba[i] >= 250 && rgba[i + 1] <= 5 && rgba[i + 2] <= 5 && rgba[i + 3] == 255);

    // A registered buffer needs no release to get a picture: buffer 1 (registered and acquired, never released) takes the next one, and the handle of its first acquire signals
    assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) == CV_NONE);
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 1500, false) && d->nheld == 0 && h_gs_trywait(&first[1]));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 1500 && d->pcount == 0);
    // No buffer with the decoder: pictures wait (CV_HOLD), then packets are refused (3603) and the event is cleared; a release takes the oldest and signals again
    for (int i = 0; i < CV_HOLD; i++) assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 2000 + i, false));
    assert(d->nheld == CV_HOLD && !ev_set(ev));
    assert(h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 9999, false) == CV_BUSY);
    h_cv_vp9rel(dec, 1, sync);
    assert(d->nheld == CV_HOLD - 1 && ev_set(ev));
    assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 1 && h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 2000);

    // Sync point event: armed on an unfilled buffer, signalled when the picture lands; one armed on a filled buffer is signalled at once
    assert(!h_spt_create(spt) && g_ev[ev_slot(spt)].bound);
    h_cv_vp9rel(dec, 0, sync);   // buffer 0 takes the next waiting picture at once
    assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 0);
    assert(!h_spt_request(spt, &sync) && ev_set(spt) && !SPT(spt)->armed);
    assert(!h_cv_vp9reg(dec, 2, pool[2], 0) && !h_cv_vp9acq(&idx, &sync, dec) && idx == 2);
    for (int i = 0; d->nheld; i++) { h_cv_vp9rel(dec, (uint32_t)(i & 1), sync); assert(!h_cv_vp9acq(&idx, &sync, dec)); }   // the other waiting pictures go out
    h_cv_vp9rel(dec, 2, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 2 && !h_gs_trywait(&sync));
    assert(!h_spt_request(spt, &sync) && !ev_set(spt) && SPT(spt)->armed);
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 3000, false) && ev_set(spt) && !SPT(spt)->armed && h_gs_trywait(&sync));

    // End of stream with no data: the next released buffer carries it, with no picture and no earlier time than the last picture's (DAVE THE DIVER's packet has -1000), or its own later one
    for (int k = 0; k < 2; k++) {
        assert(!h_cv_vp9submit(&id, dec, NULL, 0, k ? 3500 : -1000, true) && d->eos_pending);
        h_cv_vp9rel(dec, 2, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 2 && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 2) && eos && w == 0 && h == 0 && ts == (k ? 3500 : 3000));
    }

    // A pool finalized while its buffer is still registered: the buffer keeps working, its picture has nowhere to go (ASan checks no freed pool is written)
    h_cv_poolfin(pool[1]); assert(!pool_of(pool[1]) && d->buf[1].pool == NULL);
    h_cv_vp9rel(dec, 1, sync); assert(!h_cv_vp9acq(&idx, &sync, dec) && idx == 1 && !h_gs_trywait(&sync));
    assert(!h_cv_vp9submit(&id, dec, vp9, sizeof vp9, 4000, false) && h_gs_trywait(&sync));
    assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dec, 1) && ts == 4000 && w == 16);
    // A flush drops the waiting pictures and restarts the decoder; finalize frees it and destroys its event
    assert(!h_cv_vp9flush(dec) && d->nheld == 0 && d->vpx_ok && ev_set(ev));
    assert(d->last_ts == 0 && d->eos_ts == 0);   // the next stream's end does not carry this one's time
    assert(!h_cv_vp9fin(dec) && !cv_of(dec) && !g_ev[ev_slot(ev)].bound);
    // A decoder initialised again in the same memory, cleared in between (Donkey Kong Bananza's second movie): its event is bound anew
    memset(dec, 0, sizeof dec);
    assert(!h_cv_vp9init2(dec, 0x10000, 16, 16, 1, 1, 3, NULL, 0) && cv_of(dec) && g_ev[ev_slot(ev)].bound && ev_set(ev));
    assert(!h_cv_vp9fin(dec) && !cv_of(dec) && !g_ev[ev_slot(ev)].bound);
    for (int i = 0; i < 3; i += 2) { h_cv_poolfin(pool[i]); assert(!pool_of(pool[i])); }
    // VP8 (libvpx) and H.264 (VideoToolbox) take the same protocol: one released buffer, one key frame, its picture read back red
    {   _Alignas(16) static uint8_t d8[0x400], p8[0x40], m8[16 * 16 * 4];
        assert(!h_cv_poolsize(&size, &align, &pref, 1) && !h_cv_pool(p8, m8, size, &pref, 1, 0));
        assert(!h_cv_vp8init2(d8, 0x10000, 16, 16, 1, 1, 3, NULL, 0) && cv_of(d8) && cv_of(d8)->codec == CV_VP8 && cv_of(d8)->vpx_ok);
        assert(!h_cv_vp8reg(d8, 0, p8, 0) && !h_cv_vp8acq(&idx, &sync, d8) && idx == 0);
        h_cv_vp8rel(d8, 0, sync); assert(!h_cv_vp8acq(&idx, &sync, d8) && !h_gs_trywait(&sync));
        assert(!h_cv_vp8submit(&id, d8, vp8, sizeof vp8, 7000, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp8props(&w, &h, &cw, &ch, &ts, &eos, d8, 0) && w == 16 && h == 16 && ts == 7000);
        assert(!h_cv_nv12(p8, 0, 0, 0, 16, 16, nv12, 16, 256, nv12 + 256, 16, 128));
        for (int i = 0; i < 256; i++) assert(abs(nv12[i] - 81) <= 3);
        for (int i = 256; i < 384; i += 2) { assert(abs(nv12[i] - 90) <= 4); assert(abs(nv12[i + 1] - 240) <= 4); }
        // Unregistered: no longer acquirable or filled
        h_cv_vp8rel(d8, 0, sync); assert(!h_cv_vp8unreg(d8, 0) && h_cv_vp8acq(&idx, &sync, d8) == CV_NONE && !cv_of(d8)->buf[0].reg);
        assert(!h_cv_vp8fin(d8) && !cv_of(d8)); h_cv_poolfin(p8);
    }
    // SDK 21 names (Mario Kart World 1.8.0): preference with a tiling mode in a 0x40-byte slot, pool without a codec mode, Initialize…ByTransferMemory / ByRemoteMemory,
    // the submission-ready event returned; a VP9 picture goes through as with the older names. (Called from C here: the AAPCS64 stack slots of out / mode, which the hooks take
    // as uint64_t so that Apple's arm64 ABI reads them at sp+0 / sp+8 too, are checked against the SDK's prologues, not by this test)
    {   _Alignas(16) static uint8_t d9[0x400], p9[0x40], m9[16 * 16 * 4]; _Alignas(16) uint8_t slot[0x40]; memset(slot, 0xee, sizeof slot);
        cv_pref p21 = h_cv_pref21(16, 16, 3, 1); assert(sizeof p21 <= sizeof slot); memcpy(slot, &p21, sizeof p21);
        assert(!h_cv_poolsize(&size, &align, (const cv_pref *)slot, 1) && size >= 16 * 16 * 4 && !h_cv_pool21(p9, m9, size, (const cv_pref *)slot, 1) && pool_of(p9));
        assert(!h_cv_vp9init21(d9, m9, 0, 0x10000, 16, 16, 1, 1, 3, 0) && cv_of(d9) && cv_of(d9)->codec == CV_VP9 && cv_of(d9)->vpx_ok);
        void *e21 = h_cv_vp9event21(d9); assert(e21 == d9 + CV_EVENT_OFF && ev_set(e21));
        assert(!h_cv_vp9reg(d9, 0, p9, 0) && !h_cv_vp9acq(&idx, &sync, d9) && idx == 0);
        h_cv_vp9rel(d9, 0, sync); assert(!h_cv_vp9acq(&idx, &sync, d9) && !h_gs_trywait(&sync));
        assert(!h_cv_vp9submit(&id, d9, vp9, sizeof vp9, 8000, false) && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, d9, 0) && w == 16 && h == 16 && ts == 8000);
        assert(!h_cv_vp9fin(d9) && !cv_of(d9));
        memset(d9, 0, sizeof d9); assert(!h_cv_vp9init21r(d9, 0x10000, 16, 16, 1, 1, 3, 0) && cv_of(d9) && h_cv_vp9event21(d9) == d9 + CV_EVENT_OFF);
        assert(!h_cv_vp9fin(d9) && !cv_of(d9) && h_cv_vp9event21(d9) == NULL);
        memset(d9, 0, sizeof d9); assert(h_cv_av1init21(d9, m9, 0, 0x10000, 16, 16, 1, 1, 3, 0) == CV_R(2004) && h_cv_av1init21r(d9, 0x10000, 16, 16, 1, 1, 3, 0) == CV_R(2004));
        _Alignas(16) uint8_t pa[0x40]; memset(pa, 0x55, sizeof pa); assert(h_cv_aliaspool(pa) == CV_R(2004) && !pool_of(pa));
        h_cv_poolfin(p9);
    }
    {   _Alignas(16) static uint8_t dh[0x400], ph[0x40], mh[64 * 64 * 4]; static uint8_t yuv[64 * 64 * 3 / 2];
        cv_pref p64 = h_cv_pref(64, 64, 3, 0);
        assert(!h_cv_poolsize(&size, &align, &p64, 1) && !h_cv_pool(ph, mh, size, &p64, 1, 0));
        assert(!h_cv_h264init2(dh, 0x10000, 64, 64, 1, 1, 3, NULL, 0) && cv_of(dh) && cv_of(dh)->codec == CV_H264 && cv_of(dh)->avc);
        // The GPU route: a native image handle makes the pool keep its pictures as RGBA in its own memory (Resident Evil Requiem's movies)
        uint32_t nh = h_cv_native(ph, 0); assert(nh && !h_cv_native(ph, 1));
        assert(!h_cv_h264reg(dh, 0, ph, 0) && !h_cv_h264acq(&idx, &sync, dh));
        h_cv_h264rel(dh, 0, sync); assert(!h_cv_h264acq(&idx, &sync, dh) && !h_gs_trywait(&sync));
        assert(!h_cv_h264submit(&id, dh, h264, sizeof h264, 5000000, true) && h_gs_trywait(&sync));   // end of stream: VideoToolbox gives its picture out
        assert(!h_cv_h264props(&w, &h, &cw, &ch, &ts, &eos, dh, 0) && w == 64 && h == 64 && ts == 5000000 && eos);
        assert(!h_cv_nv12(ph, 0, 0, 0, 64, 64, yuv, 64, 4096, yuv + 4096, 64, 2048));
        { uint8_t *nm; uint64_t ns; uint32_t nw, nhh, nst; assert(dm_native_image(nh, &nm, &ns, &nw, &nhh, &nst) && nm == mh && nw == 64 && nhh == 64 && nst == 256 && ns == 0x4000);
          uint8_t want[4]; assert(!h_cv_rgba(ph, 0, 0, 0, 1, 1, want, 4, 4)); assert(!memcmp(nm, want, 4) && nm[3] == 255 && !memcmp(nm + 63 * 256 + 63 * 4, want, 3));
          assert(!dm_native_image(nh + 1, &nm, &ns, &nw, &nhh, &nst)); }
        for (int i = 0; i < 4096; i++) assert(abs(yuv[i] - 81) <= 4);
        for (int i = 4096; i < 6144; i += 2) { assert(abs(yuv[i] - 90) <= 6); assert(abs(yuv[i + 1] - 240) <= 6); }
        assert(!h_cv_h264fin(dh) && !cv_of(dh));
        // The parameter sets given only to Initialize (Resident Evil Requiem's movies: their packets start with SEI and an IDR slice): both overloads keep them
        memset(dh, 0, sizeof dh); assert(!h_cv_h264init2(dh, 0x10000, 64, 64, 1, 1, 3, h264, 33) && cv_of(dh) && cv_of(dh)->csd_n == 33);
        assert(!h_cv_h264reg(dh, 0, ph, 0) && !h_cv_h264acq(&idx, &sync, dh)); h_cv_h264rel(dh, 0, sync);
        assert(!h_cv_h264submit(&id, dh, h264 + 33, sizeof h264 - 33, 6000000, true) && h_gs_trywait(&sync));
        assert(!h_cv_h264props(&w, &h, &cw, &ch, &ts, &eos, dh, 0) && w == 64 && h == 64 && ts == 6000000 && eos);
        assert(!h_cv_h264fin(dh) && !cv_of(dh));
        memset(dh, 0, sizeof dh); assert(!h_cv_h264init(dh, NULL, 0, 0x10000, 64, 64, 1, 1, 3, (uint64_t)(uintptr_t)h264, 33) && cv_of(dh) && cv_of(dh)->csd_n == 33);
        assert(!h_cv_h264fin(dh) && !cv_of(dh));
        memset(dh, 0, sizeof dh); assert(!h_cv_vp9init2(dh, 0x10000, 16, 16, 1, 1, 3, h264, 33) && cv_of(dh) && !cv_of(dh)->csd_n);   // not an argument of the other codecs
        assert(!h_cv_vp9fin(dh) && !cv_of(dh)); h_cv_poolfin(ph);
    }
    {   uint8_t da[0x400]; memset(da, 0xab, sizeof da);   // AV1: no decoder on Apple, Initialize fails and leaves no host decoder
        assert(h_cv_av1init(da, NULL, 0, 0x10000, 16, 16, 1, 1, 3, 0, 0) != 0 && !cv_of(da) && !h_cv_av1fin(da)); }
    // The movie clock (DM_MOVIE_DROP on): released buffers get pictures only once acquired, and a picture whose successor is due is dropped before it is delivered
    {   _Alignas(16) static uint8_t dc[0x400], pc[2][0x40], mc[16 * 16 * 4];
        const int64_t F = 33333333;   // 30 pictures a second
        g_cv_clk = 1;
        for (int i = 0; i < 2; i++) assert(!h_cv_poolsize(&size, &align, &pref, 1) && !h_cv_pool(pc[i], mc, size, &pref, 1, 0));
        assert(!h_cv_vp9init2(dc, 0x10000, 16, 16, 1, 1, 3, NULL, 0)); cv_dec *c = cv_of(dc); assert(c && !c->clk.on);
        for (uint32_t i = 0; i < 2; i++) assert(!h_cv_vp9reg(dc, i, pc[i], 0) && !h_cv_vp9acq(&idx, &sync, dc) && idx == i);
        for (uint32_t i = 0; i < 2; i++) h_cv_vp9rel(dc, i, sync);
        g_now = 1000000000;
        for (int k = 0; k < 4; k++) assert(!h_cv_vp9submit(&id, dc, vp9, sizeof vp9, k * F, false));
        assert(c->nheld == 4 && !c->buf[0].filled && !c->buf[1].filled);   // released but not acquired: no picture yet
        assert(!h_cv_vp9acq(&idx, &sync, dc) && idx == 0 && h_gs_trywait(&sync) && c->nheld == 3 && c->clk.on && c->clk.pts0 == 0 && c->clk.wall0 == g_now);
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dc, 0) && ts == 0);
        g_now += 70000000;   // 70 ms later picture 2 (66.7 ms) is due: picture 1 is dropped, picture 2 shown
        assert(!h_cv_vp9acq(&idx, &sync, dc) && idx == 1 && h_gs_trywait(&sync) && c->nheld == 1 && c->st.drop == 1);
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dc, 1) && ts == 2 * F);
        // A flush restarts the clock
        assert(!h_cv_vp9flush(dc) && c->nheld == 0 && !c->clk.on);
        // A full queue of overtaken pictures makes room for the next packet instead of refusing it
        for (uint32_t i = 0; i < 2; i++) h_cv_vp9rel(dc, i, sync);
        g_now = 10000000000ll; const int64_t T = 1000000000;
        for (int k = 0; k < CV_HOLD; k++) assert(!h_cv_vp9submit(&id, dc, vp9, sizeof vp9, T + k * F, false));
        assert(c->nheld == CV_HOLD);
        assert(!h_cv_vp9acq(&idx, &sync, dc) && idx == 0 && c->clk.on && c->clk.pts0 == T && c->nheld == CV_HOLD - 1);
        g_now += 200000000; c->st.drop = 0;   // picture 6 (200 ms) is due
        assert(!h_cv_vp9submit(&id, dc, vp9, sizeof vp9, T + CV_HOLD * F, false) && c->nheld == CV_HOLD);
        assert(!h_cv_vp9submit(&id, dc, vp9, sizeof vp9, T + (CV_HOLD + 1) * F, false) && c->st.drop == 5 && c->nheld == 4 && c->held[0].ts == T + 6 * F);
        assert(!h_cv_vp9acq(&idx, &sync, dc) && idx == 1 && h_gs_trywait(&sync));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dc, 1) && ts == T + 6 * F && c->st.drop == 5);   // picture 7 is not due yet: 6 is shown
        // A gap over a second between acquires (a pause) restarts the clock at the next picture shown
        h_cv_vp9rel(dc, 0, sync); g_now += 1500000000;
        assert(!h_cv_vp9acq(&idx, &sync, dc) && idx == 0 && c->clk.on && c->clk.pts0 == T + 7 * F && c->clk.wall0 == g_now && c->st.drop == 5);
        assert(!h_cv_vp9fin(dc) && !cv_of(dc));
        for (int i = 0; i < 2; i++) h_cv_poolfin(pc[i]);
    }
    // NintendoSDK_movie 21's movie::VideoDecoder (FINAL FANTASY VII REBIRTH, Mario Kart World 1.8.0), with the movie clock on: RegisterVideoFrame registers each frame's pool
    // and acquires it at once, then waits for the oldest handle with a sync point event; the client starts the decoder right away. A handle that signals makes the library
    // read the buffer's properties, and a buffer without them is dropped for good, so no handle may signal before its picture: four frames, none released before its picture
    {   _Alignas(16) static uint8_t dm[0x400], pm[4][0x40], mm[16 * 16 * 4], sm[0x80];
        cv_sync q[4]; uint8_t yuv[16 * 16 * 3 / 2];
        for (int i = 0; i < 4; i++) assert(!h_cv_poolsize(&size, &align, &pref, 1) && !h_cv_pool21(pm[i], mm, size, &pref, 1));
        assert(!h_cv_vp9init21(dm, mm, 0, 0x10000, 16, 16, 1, 1, 3, 0)); cv_dec *m = cv_of(dm); assert(m);
        void *em = h_cv_vp9event21(dm); assert(em && !h_spt_create(sm));
        for (uint32_t i = 0; i < 4; i++) {
            assert(!h_cv_vp9reg(dm, i, pm[i], 0) && !h_cv_vp9acq(&idx, &q[i], dm) && idx == i && q[i].gen == 1 && !h_gs_trywait(&q[i]));
            if (!i) assert(!h_spt_request(sm, &q[0]) && !ev_set(sm) && SPT(sm)->armed);   // SetFence on the oldest handle: nothing to report yet
        }
        assert(!h_cv_vp9start(dm) && ev_set(em) && !ev_set(sm));   // Start right after the registration: still no signal, no buffer to drop
        for (uint32_t i = 0; i < 4; i++) assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dm, i) == CV_NONE);
        for (uint32_t k = 0; k < 4; k++) {   // one packet, one picture, into the frames in the order they were registered; each handle signals with its own picture only
            assert(!h_cv_vp9submit(&id, dm, vp9, sizeof vp9, 1000 * (k + 1), false) && m->nheld == 0);
            assert(ev_set(sm) && !SPT(sm)->armed && h_gs_trywait(&q[k]) && (k == 3 || !h_gs_trywait(&q[k + 1])));
            assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dm, k) && w == 16 && h == 16 && ts == 1000 * (k + 1) && !eos);
            assert(!h_cv_nv12(pm[k], 0, 0, 0, 16, 16, yuv, 16, 256, yuv + 256, 16, 128));
            for (int i = 0; i < 256; i++) assert(abs(yuv[i] - 81) <= 3);
            if (k < 3) assert(!h_spt_request(sm, &q[k + 1]) && !ev_set(sm) && SPT(sm)->armed);   // the next oldest handle
        }
        // ReleaseVideoFrame: released and acquired again at once, a new handle that waits for the next picture
        h_cv_vp9rel(dm, 0, (cv_sync){0}); assert(!h_cv_vp9acq(&idx, &q[0], dm) && idx == 0 && q[0].gen == 2 && !h_gs_trywait(&q[0]));
        assert(h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dm, 0) == CV_NONE && !h_spt_request(sm, &q[0]) && !ev_set(sm));
        assert(!h_cv_vp9submit(&id, dm, vp9, sizeof vp9, 5000, false) && ev_set(sm) && h_gs_trywait(&q[0]));
        assert(!h_cv_vp9props(&w, &h, &cw, &ch, &ts, &eos, dm, 0) && ts == 5000 && m->pictures == 5 && m->st.drop == 0);
        // Registered again without an unregister: once in each queue
        assert(!h_cv_vp9reg(dm, 1, pm[1], 0) && !h_cv_vp9reg(dm, 1, pm[1], 0) && m->pcount == 1 && m->fcount == 1);
        h_spt_destroy(sm);
        assert(!h_cv_vp9fin(dm) && !cv_of(dm));
        for (int i = 0; i < 4; i++) h_cv_poolfin(pm[i]);
    }
    printf("t_codec_video: all passed\n");
    return 0;
}

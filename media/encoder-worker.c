// SPDX-License-Identifier: Apache-2.0
#define _GNU_SOURCE
#include "encoder_protocol.h"
#include "legacy_loader.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    MPEG4_SIMPLE = 1 << 14,
    H263_BASELINE = 1,
    VOS_LEVEL_0 = 8,
    VOS_LEVEL_3 = 3,
    LEGACY_LEVEL_3 = 9,
    I420 = 3,
    ALLOC_UNCACHED = 3,
    SET_ENCODER_PARAMETERS = 6,
    ENCODE_HEADER = 1,
    ENCODE_FRAME = 4,
    BACKEND_FINAL = 3,
    BACKEND_SET_FRAME_RATE = 10,
    INPUT_COUNT = 2,
    RING_HALF_BYTES = 768 * 1024,
    HEADER_BUFFER_BYTES = 64 * 1024,
    MEDIA_CODEC_UID = 1046,
    BACKEND_HANDLE = 140 / 4,
    DISPATCH_POINTER = 184 / 4,
    MPEG4_RING = 224 / 4,
    FRAME_WIDTH = 308 / 4,
    FRAME_HEIGHT = 312 / 4,
    COLOR_ORDER = 344 / 4,
    RING_LENGTH = 424 / 4,
    RING_BASE = 440 / 4,
    RING_IOVA = 444 / 4,
    DISPATCH = 516 / 4,
};

/* MT6572 ARM32 VAL and VENC interfaces. */
struct val_memory {
    uint32_t type, size, va, iova, alignment, aligned_va, aligned_iova;
    uint32_t codec, reserved, id;
};

struct addresses {
    uint32_t va, iova, size;
};

struct frame_info {
    struct addresses input, coarse;
    uint32_t timestamp_high, timestamp_low, eis_x, eis_y;
};

struct bitstream_info {
    struct addresses data;
    uint32_t start_va, bytes, timestamp[2];
};

struct encode_result {
    uint32_t message;
    struct bitstream_info *bitstream;
    struct frame_info *input;
    uint8_t key_frame;
    uint32_t hardware_time;
};

struct encoder_coding {
    uint32_t key_interval, bitrate_kbps;
};

struct encoder_settings {
    uint32_t color, profile, level, width, height, stride, slice_height;
    uint32_t p_frames, b_frames, frame_rate;
    uint8_t interlaced;
    struct encoder_coding *coding;
    struct val_memory extra_memory;
    uint8_t use_mci;
};

_Static_assert(sizeof(void *) == 4, "Z1 encoder is ARM32 only");
_Static_assert(sizeof(struct val_memory) == 40, "MT6572 VAL allocation");
_Static_assert(sizeof(struct frame_info) == 40, "MT6572 VENC frame");
_Static_assert(sizeof(struct bitstream_info) == 28, "MT6572 VENC bitstream");
_Static_assert(sizeof(struct encode_result) == 20, "MT6572 VENC result");
_Static_assert(offsetof(struct encoder_settings, coding) == 44, "MT6572 encoder settings");
_Static_assert(sizeof(struct encoder_settings) == 92, "MT6572 encoder settings");

typedef int (*backend_get_packet)(void *, uint32_t *);

static struct {
    int (*create)(void **, uint32_t);
    int (*init)(void *);
    int (*set)(void *, uint32_t, struct encoder_settings *, void *);
    int (*encode)(void *, uint32_t, struct frame_info *, struct bitstream_info *,
                  struct encode_result *);
    int (*generate_header)(void *, uint32_t *, void *);
    int (*set_native)(void *, uint32_t, const uint32_t *);
    int (*encode_unit)(void *, uint32_t *, const void *);
    backend_get_packet get_packet;
    int (*deinit)(void *);
    int (*release)(void *, uint32_t);
    int (*allocate)(struct val_memory *, uint32_t);
    int (*free)(struct val_memory *, uint32_t);
    int (*power)(int);
    int (*select_engine)(int);
    int (*sync)(int);
    int (*buffer)(uintptr_t, size_t, uint32_t *, uint32_t *, int);
} api;

/* The public wrapper maps rates outside its fixed list to 30 fps. Pass the
 * requested rate in tenths of a frame per second to the stock backend just
 * before its sequence header is generated. EncodeOneUnit still receives the
 * caller's actual frame timestamps.
 */
static _Thread_local uint32_t *header_dispatch;
static _Thread_local uint32_t nominal_frame_rate;

static int generate_header(void *backend, uint32_t *dispatch, void *output)
{
    if (!backend || dispatch != header_dispatch || !nominal_frame_rate ||
        dispatch[4] != (uintptr_t)api.set_native ||
        api.set_native(backend, BACKEND_SET_FRAME_RATE, &nominal_frame_rate))
        return 1;
    nominal_frame_rate = 0;
    return api.generate_header(backend, dispatch, output);
}

struct frame_slot {
    struct val_memory memory;
    struct frame_info frame;
    uint64_t token;
    int64_t pts;
};

struct session {
    int fd;
    uint32_t generation, frame_bytes;
    struct mt6572_enc_config config;
    struct encoder_settings settings;
    struct encoder_coding coding;
    void *instance;
    struct val_memory header_buffer;
    struct frame_slot slots[INPUT_COUNT];
    unsigned head, count;
    bool opened, drained;
};

static int transfer(int fd, void *data, size_t bytes, bool send_data)
{
    uint8_t *p = data;
    while (bytes) {
        ssize_t n = send_data ? send(fd, p, bytes, MSG_NOSIGNAL) : recv(fd, p, bytes, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return n ? errno : EPIPE;
        p += n;
        bytes -= n;
    }
    return 0;
}

static int reply(struct session *s, uint32_t command, uint64_t token, int64_t pts,
                 uint32_t flags, const void *payload, uint32_t bytes)
{
    struct mt6572_c2_header h = {
        MT6572_ENC_MAGIC, MT6572_ENC_VERSION, command, bytes, token, pts, s->generation, flags,
    };
    int error = transfer(s->fd, &h, sizeof(h), true);
    if (!error && bytes)
        error = transfer(s->fd, (void *)payload, bytes, true);
    return error;
}

static int allocate(struct val_memory *memory, uint32_t size)
{
    *memory = (struct val_memory){
        .type = ALLOC_UNCACHED, .size = size, .alignment = 4096,
    };
    if (api.allocate(memory, sizeof(*memory)))
        return ENOMEM;
    if (!memory->va || !memory->iova || memory->size < size)
        return EPROTO;
    return 0;
}

static struct addresses buffer_addresses(const struct val_memory *memory)
{
    return (struct addresses){memory->va, memory->iova, memory->size};
}

static int release_power(int error)
{
    int power_error = api.power(0) ? EIO : 0;
    return error ? error : power_error;
}

static bool sequence_matches(const uint8_t *header, size_t bytes, uint8_t level)
{
    for (size_t i = 0; i + 5 <= bytes; ++i) {
        if (header[i] == 0 && header[i + 1] == 0 && header[i + 2] == 1 &&
            header[i + 3] == 0xb0)
            return header[i + 4] == level;
    }
    return false;
}

/* This stock revision selects Level 0 by size and rate, even past its bitrate
 * limit. A Level 3 capability request can also use a compliant Level 0 stream.
 */
static bool uses_level_0(const struct mt6572_enc_config *c)
{
    return c->width <= 176 && c->height <= 144 && c->frame_rate <= 15;
}

static bool supported(const struct mt6572_enc_config *c)
{
    if (c->frame_rate < 15 || c->frame_rate > 30 ||
        c->bitrate < 64000 || c->bitrate > 384000 ||
        !c->key_interval || c->key_interval > 1000)
        return false;
    if (c->codec == MT6572_ENC_H263)
        return c->level == 40 && mt6572_enc_h263_source_format(c->width, c->height);
    bool level_0 = uses_level_0(c);
    return c->codec == MT6572_ENC_MPEG4 &&
           (c->level == VOS_LEVEL_3 || (c->level == 0 && level_0)) &&
           c->width >= 128 && c->height >= 96 &&
           c->width <= MT6572_ENC_MAX_WIDTH && c->height <= MT6572_ENC_MAX_HEIGHT &&
           !(c->width % 16) && !(c->height % 16) &&
           (!level_0 || c->bitrate == 64000);
}

static int encode_header(const struct session *s, struct bitstream_info *output,
                         struct encode_result *result)
{
    uint32_t *instance = s->instance;
    uint32_t *dispatch = instance + DISPATCH;
    if (dispatch[4] != (uintptr_t)api.set_native ||
        dispatch[5] != (uintptr_t)api.generate_header ||
        dispatch[6] != (uintptr_t)api.encode_unit ||
        dispatch[9] != (uintptr_t)api.get_packet)
        return EPROTO;
    nominal_frame_rate = s->config.frame_rate * 10;
    header_dispatch = dispatch;
    dispatch[5] = (uintptr_t)generate_header;
    int error = api.encode(s->instance, ENCODE_HEADER, NULL, output, result);
    dispatch[5] = (uintptr_t)api.generate_header;
    header_dispatch = NULL;
    if (!error && nominal_frame_rate)
        error = EPROTO;
    nominal_frame_rate = 0;
    return error ? EIO : 0;
}

static int configure(struct session *s, const struct mt6572_enc_config *c,
                     uint64_t token, int64_t pts)
{
    if (s->instance || s->opened)
        return EBUSY;
    if (!supported(c))
        return ENOTSUP;

    const bool h263 = c->codec == MT6572_ENC_H263;
    s->config = *c;
    s->frame_bytes = c->width * c->height * 3 / 2;
    if (api.power(1))
        return EIO;
    for (unsigned i = 0; i < INPUT_COUNT; ++i) {
        int error = allocate(&s->slots[i].memory, s->frame_bytes);
        if (error)
            return release_power(error);
    }
    int error = allocate(&s->header_buffer, HEADER_BUFFER_BYTES);
    if (error)
        return release_power(error);

    s->coding = (struct encoder_coding){c->key_interval, (c->bitrate + 999) / 1000};
    s->settings = (struct encoder_settings){
        .color = I420, .profile = h263 ? H263_BASELINE : MPEG4_SIMPLE,
        .level = LEGACY_LEVEL_3,
        .width = c->width, .height = c->height,
        .stride = c->width, .slice_height = c->height,
        .p_frames = c->key_interval - 1, .frame_rate = c->frame_rate,
        .coding = &s->coding,
    };
    struct bitstream_info output = {
        .data = buffer_addresses(&s->header_buffer),
        .start_va = s->header_buffer.va,
    };
    struct encode_result result = {0};
    if (api.create(&s->instance, c->codec) || !s->instance || api.init(s->instance) ||
        api.set(s->instance, SET_ENCODER_PARAMETERS, &s->settings, NULL))
        return release_power(EIO);
    error = encode_header(s, &output, &result);
    if (error)
        return release_power(error);
    if (output.bytes > s->header_buffer.size || output.bytes > MT6572_ENC_MAX_CSD_BYTES ||
        api.sync(1))
        return release_power(EOVERFLOW);
    const uint8_t *header = (void *)(uintptr_t)s->header_buffer.va;
    if (h263 ? output.bytes != 0 :
        !sequence_matches(header, output.bytes, uses_level_0(c) ? VOS_LEVEL_0 : VOS_LEVEL_3))
        return release_power(EPROTO);

    error = release_power(0);
    if (error)
        return error;
    s->opened = true;
    return reply(s, MT6572_ENC_CSD, token, pts, 0, header, output.bytes);
}

/* Frames are returned one input late. Each returned packet still belongs to
 * the first retained descriptor, while the second may already be in DMA. */
static int emit_packet(struct session *s, uint32_t address, uint32_t bytes, bool emit)
{
    uint32_t id, offset;
    const uint32_t *instance = s->instance;
    uint32_t base = instance[RING_BASE];
    if (!s->count || !base || instance[RING_LENGTH] != RING_HALF_BYTES ||
        address < base || address - base >= 2 * RING_HALF_BYTES ||
        bytes < 5 || bytes > 2 * RING_HALF_BYTES - (address - base) ||
        bytes > MT6572_ENC_MAX_PACKET_BYTES || api.buffer(address, bytes, &id, &offset, 0))
        return EPROTO;

    const uint8_t *packet = (const uint8_t *)(uintptr_t)address;
    bool key_frame;
    if (s->config.codec == MT6572_ENC_H263) {
        unsigned source_format = mt6572_enc_h263_source_format(s->config.width, s->config.height);
        if (packet[0] || packet[1] || (packet[2] & 0xfc) != 0x80 ||
            (packet[3] & 3) != 2 || ((packet[4] >> 2) & 7) != source_format)
            return EPROTO;
        key_frame = !(packet[4] & 2);
    } else {
        size_t vop = 0;
        while (vop + 5 <= bytes) {
            if (!packet[vop] && !packet[vop + 1] && packet[vop + 2] == 1 &&
                packet[vop + 3] == 0xb6)
                break;
            ++vop;
        }
        if (vop + 5 > bytes)
            return EPROTO;
        key_frame = !(packet[vop + 4] & 0xc0);
    }
    uint32_t flags = key_frame ? MT6572_ENC_FLAG_KEY_FRAME : 0;
    struct frame_slot *oldest = &s->slots[s->head];
    int error = emit ? reply(s, MT6572_ENC_PACKET, oldest->token, oldest->pts, flags,
                             packet, bytes) : 0;
    s->head = (s->head + 1) % INPUT_COUNT;
    --s->count;
    return error;
}

static int encode_frame(struct session *s, const void *data, size_t bytes,
                        uint64_t token, int64_t pts)
{
    if (!s->opened || s->drained || s->count >= INPUT_COUNT ||
        pts < 0 || bytes != s->frame_bytes ||
        (s->count && token == s->slots[s->head].token))
        return EINVAL;
    struct frame_slot *slot = &s->slots[(s->head + s->count) % INPUT_COUNT];
    memcpy((void *)(uintptr_t)slot->memory.va, data, bytes);
    const uint64_t timestamp = (uint64_t)pts;
    slot->frame = (struct frame_info){
        .input = buffer_addresses(&slot->memory),
        .timestamp_high = (uint32_t)(timestamp >> 32),
        .timestamp_low = (uint32_t)timestamp,
    };
    slot->token = token;
    slot->pts = pts;
    ++s->count;

    if (api.power(1))
        return EIO;
    struct bitstream_info output = {
        .data = buffer_addresses(&s->header_buffer),
        .start_va = s->header_buffer.va,
    };
    struct encode_result result = {0};
    int error = api.encode(s->instance, ENCODE_FRAME, &slot->frame, &output, &result)
                || result.message > 1 ? EIO : 0;
    error = release_power(error);
    if (error)
        return error;
    if (!output.bytes)
        return s->count == INPUT_COUNT ? EPROTO : 0;
    if (result.bitstream != &output)
        return EPROTO;
    return emit_packet(s, output.data.va, output.bytes, true);
}

/*
 * libvcodecdrv.so EncMp4Frame's public FINAL wrapper leaves most of the
 * EncodeOneUnit input uninitialized. Build the record from the live ring and
 * retained input instead. EncodeOneUnit assembles the backend I420 record
 * and MPEG4EncoderGetNextBitstream returns the packet of the queued frame.
 *
 * Offsets refer to the hash-pinned Z1 libvcodecdrv.so. The normal frame path
 * fills the dispatch pointer and ring; use exactly that same memory state.
 */
struct ring_address {
    uint32_t va, iova, memory_type;
};

struct final_unit {
    uint32_t timestamp_low, timestamp_high, command;
    uint32_t input_va, input_iova, input_memory_type, input_bytes;
    struct ring_address ring[4];
    uint32_t ring_length, yuv_order, width, height;
};

_Static_assert(sizeof(struct final_unit) == 92, "MT6572 EncodeOneUnit arguments");

static int drain(struct session *s, bool emit)
{
    if (!s->opened)
        return EINVAL;
    if (!s->count) {
        s->drained = true;
        return 0;
    }
    if (s->count != 1)
        return EPROTO;

    uint32_t *instance = s->instance;
    uint32_t *table = instance + DISPATCH;
    void *backend = (void *)(uintptr_t)instance[BACKEND_HANDLE];
    if (!backend || instance[DISPATCH_POINTER] != (uintptr_t)table ||
        table[6] != (uintptr_t)api.encode_unit || table[9] != (uintptr_t)api.get_packet ||
        instance[COLOR_ORDER] || instance[FRAME_WIDTH] != s->config.width ||
        instance[FRAME_HEIGHT] != s->config.height || instance[RING_LENGTH] != RING_HALF_BYTES)
        return EPROTO;

    uint32_t base = instance[RING_BASE], base_iova = instance[RING_IOVA], id, offset;
    if (!base || !base_iova || base > UINT32_MAX - 2 * RING_HALF_BYTES ||
        base_iova > UINT32_MAX - 2 * RING_HALF_BYTES ||
        api.buffer(base, 2 * RING_HALF_BYTES, &id, &offset, 0))
        return EPROTO;
    const struct frame_slot *slot = &s->slots[s->head];
    struct final_unit final = {
        .timestamp_low = slot->frame.timestamp_low,
        .timestamp_high = slot->frame.timestamp_high,
        .command = BACKEND_FINAL,
        .input_va = slot->frame.input.va,
        .input_iova = slot->frame.input.iova,
        .input_memory_type = 1,
        .input_bytes = slot->frame.input.size,
        .ring_length = RING_HALF_BYTES,
        .width = s->config.width,
        .height = s->config.height,
    };
    memcpy(final.ring, instance + MPEG4_RING, sizeof(final.ring));
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t address = final.ring[i].va;
        if (address < base || address - base > 2 * RING_HALF_BYTES ||
            final.ring[i].iova != base_iova + address - base || final.ring[i].memory_type != 1)
            return EPROTO;
    }
    if (final.ring[0].va < base || final.ring[0].va - base > RING_HALF_BYTES ||
        final.ring[1].va != final.ring[0].va + RING_HALF_BYTES ||
        final.ring[2].va != final.ring[0].va || final.ring[3].va != final.ring[0].va)
        return EPROTO;

    if (api.power(1))
        return EIO;
    uint32_t info[10] = {0};
    int error = api.encode_unit(backend, table, &final) || api.get_packet(backend, info)
                ? EIO : 0;
    error = release_power(error);
    if (error)
        return error;

    error = emit_packet(s, info[1], info[4], emit);
    if (!error)
        s->drained = true;
    return error;
}

static int reset(struct session *s)
{
    if (s->opened && s->count) {
        int error = drain(s, false);
        if (error)
            return error;
    }
    if (s->instance) {
        if (!s->opened || api.power(1))
            return EIO;
        int error = api.deinit(s->instance) || api.release(s->instance, s->config.codec) ? EIO : 0;
        error = release_power(error);
        if (error)
            return error;
        s->instance = NULL;
    }
    for (unsigned i = 0; i < INPUT_COUNT; ++i) {
        struct val_memory *memory = &s->slots[i].memory;
        if (memory->va && api.free(memory, sizeof(*memory)))
            return EIO;
        memset(&s->slots[i], 0, sizeof(s->slots[i]));
    }
    if (s->header_buffer.va && api.free(&s->header_buffer, sizeof(s->header_buffer)))
        return EIO;
    memset(&s->header_buffer, 0, sizeof(s->header_buffer));
    s->head = 0;
    s->opened = s->drained = false;
    return 0;
}

static int dispatch(struct session *s, const struct mt6572_c2_header *h, const void *payload)
{
    switch (h->command) {
    case MT6572_ENC_CONFIG: {
        if (h->payload_bytes != sizeof(struct mt6572_enc_config))
            return EINVAL;
        struct mt6572_enc_config c;
        memcpy(&c, payload, sizeof(c));
        return configure(s, &c, h->token, h->pts);
    }
    case MT6572_ENC_FRAME:
        return h->payload_bytes ? encode_frame(s, payload, h->payload_bytes, h->token, h->pts)
                                : EINVAL;
    case MT6572_ENC_DRAIN:
        return h->payload_bytes ? EINVAL : drain(s, true);
    case MT6572_ENC_RESET:
    case MT6572_ENC_CLOSE:
        return h->payload_bytes ? EINVAL : reset(s);
    default:
        return EINVAL;
    }
}

static int serve(int fd)
{
    struct session s = {.fd = fd};
    const struct timeval idle = {0, 0}, active = {35, 0};
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &active, sizeof(active)))
        return errno;
    for (;;) {
        struct mt6572_c2_header h;
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle)))
            return errno;
        int error = transfer(fd, &h, 1, false);
        if (error == EPIPE || error == ECONNRESET)
            return reset(&s);
        if (error)
            return error;
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &active, sizeof(active)))
            return errno;
        error = transfer(fd, (uint8_t *)&h + 1, sizeof(h) - 1, false);
        if (error == EPIPE || error == ECONNRESET || error == EAGAIN)
            return reset(&s);
        if (error)
            return error;
        if (h.magic != MT6572_ENC_MAGIC || h.version != MT6572_ENC_VERSION || !h.generation ||
            h.payload_bytes > MT6572_ENC_MAX_FRAME_BYTES || (h.flags & ~MT6572_ENC_FLAG_EOS) ||
            (h.command != MT6572_ENC_DRAIN && h.flags) ||
            (s.generation && s.generation != h.generation && h.command != MT6572_ENC_RESET))
            return EPROTO;
        s.generation = h.generation;
        void *payload = h.payload_bytes ? malloc(h.payload_bytes) : NULL;
        if (h.payload_bytes && !payload)
            return ENOMEM;
        if (payload)
            error = transfer(fd, payload, h.payload_bytes, false);
        if (!error)
            error = dispatch(&s, &h, payload);
        free(payload);
        if (error) {
            if (error == EPIPE || error == ECONNRESET || error == EAGAIN)
                return reset(&s);
            int32_t status = error;
            fprintf(stderr, "MT6572 encoder command %u failed: %d\n", h.command, error);
            (void)reply(&s, MT6572_ENC_ERROR, h.token, h.pts, 0, &status, sizeof(status));
            /* A partially failed stock operation has no reliable deinit ABI.
             * Exit immediately so the kernel can stop/quarantine live DMA. */
            return error;
        }
        const bool drained = h.command == MT6572_ENC_DRAIN;
        error = reply(&s, drained ? MT6572_ENC_DRAINED : MT6572_ENC_ACK,
                      h.token, h.pts, drained ? h.flags : 0, NULL, 0);
        if (error == EPIPE || error == ECONNRESET || error == EAGAIN)
            return reset(&s);
        if (error)
            return error;
        if (h.command == MT6572_ENC_CLOSE)
            return 0;
    }
}

static int load_api(void)
{
    void *lib = load_legacy_codec();
    if (!lib)
        return ENOENT;
    void *mpeg4 = dlopen(Z1_CODEC_LIBDIR "/libmp4enc_xa.ca7.so", RTLD_NOW | RTLD_LOCAL);
    if (!mpeg4)
        return ENOENT;
#define LOAD(field, library, symbol) do { \
    api.field = dlsym(library, symbol); \
    if (!api.field) return ENOENT; \
} while (0)
    LOAD(create, lib, "eVEncDrvCreate");
    LOAD(init, lib, "eVEncDrvInit");
    LOAD(set, lib, "eVEncDrvSetParam");
    LOAD(encode, lib, "eVEncDrvEncode");
    LOAD(generate_header, lib, "EncodeGenerateHeader");
    LOAD(set_native, mpeg4, "MPEG4EncoderSetParameterAdapt");
    LOAD(encode_unit, lib, "EncodeOneUnit");
    LOAD(get_packet, mpeg4, "MPEG4EncoderGetNextBitstream");
    LOAD(deinit, lib, "eVEncDrvDeInit");
    LOAD(release, lib, "eVEncDrvRelease");
    LOAD(allocate, RTLD_DEFAULT, "eVideoMemAlloc");
    LOAD(free, RTLD_DEFAULT, "eVideoMemFree");
    LOAD(power, RTLD_DEFAULT, "mt6572_bridge_power");
    LOAD(select_engine, RTLD_DEFAULT, "mt6572_bridge_set_engine");
    LOAD(sync, RTLD_DEFAULT, "mt6572_bridge_sync");
    LOAD(buffer, RTLD_DEFAULT, "mt6572_bridge_buffer");
#undef LOAD
    return api.select_engine(1) ? EIO : 0;
}

static int parse_fd(const char *str)
{
    if (!str || !*str)
        return -1;
    char *end;
    errno = 0;
    long fd = strtol(str, &end, 10);
    return errno || *end || fd < 0 || fd > INT32_MAX ? -1 : (int)fd;
}

static bool authorized(int fd)
{
    struct ucred cred;
    socklen_t size = sizeof(cred);
    return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) &&
           (cred.uid == MEDIA_CODEC_UID || cred.uid == 0);
}

int main(void)
{
    int server = parse_fd(getenv("ANDROID_SOCKET_mt6572_venc"));
    struct sockaddr_un address = {0};
    socklen_t bytes = sizeof(address);
    if (server < 0 ||
        getsockname(server, (struct sockaddr *)&address, &bytes) ||
        address.sun_family != AF_UNIX || !memchr(address.sun_path, 0, sizeof(address.sun_path)) ||
        strcmp(address.sun_path, MT6572_ENC_SOCKET) ||
        fcntl(server, F_SETFD, FD_CLOEXEC) || listen(server, 1))
        return 2;
    for (;;) {
        int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }
        if (!authorized(fd)) {
            close(fd);
            continue;
        }
        pid_t child = fork();
        if (child == 0) {
            close(server);
            int error = load_api();
            if (!error)
                error = serve(fd);
            if (error)
                fprintf(stderr, "MT6572 encoder worker: %s\n", strerror(error));
            _exit(!!error);
        }
        close(fd);
        if (child < 0)
            return 1;
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
            ;
    }
}

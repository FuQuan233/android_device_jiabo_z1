/* SPDX-License-Identifier: Apache-2.0 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "worker_protocol.h"
#include "legacy_loader.h"
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define FRAME_SLOTS 20
#define RESTART_SESSION 45

/* ARM32 Z1 driver ABI from the MT6572 BSP val_types.h and vdec_drv_if.h. */
struct val_memory {
    uint32_t type, size, va, iova, alignment, aligned_va, aligned_iova;
    uint32_t codec, reserved, allocation_id;
};

struct memory_address {
    uint32_t va, iova, size;
};

struct decoder_input {
    struct memory_address base;
    uint32_t read, write, timestamp;
};

struct decoder_frame {
    struct memory_address base, postprocess;
    uint32_t buffer_width, buffer_height, display_width, display_height, display_pitch;
    uint32_t timestamp, aspect_width, aspect_height, type, structure, status;
    uint32_t reserved[3];
};

struct sequence_info {
    uint32_t buffer_width, buffer_height, picture_width, picture_height;
    int32_t aspect_width, aspect_height;
};

_Static_assert(sizeof(struct val_memory) == 40, "Z1 VAL descriptor");
_Static_assert(sizeof(struct decoder_input) == 24, "Z1 input descriptor");
_Static_assert(sizeof(struct decoder_frame) == 80, "Z1 frame descriptor");
_Static_assert(offsetof(struct decoder_frame, status) == 64, "Z1 frame status");
_Static_assert(sizeof(struct sequence_info) == 24, "Z1 sequence info");

enum {
    VIDEO_H264 = 1 << 8,
    GET_DISPLAY_FRAME = 2,
    GET_FREE_FRAME = 3,
    FRAME_REPEAT = 1 << 0,
    FRAME_NO_DISPLAY = 1 << 1,
    FRAME_UNUSED = 1 << 2,
};

struct decoder_api {
    int (*create)(uint32_t *, uint32_t);
    int (*init)(uint32_t, struct decoder_input *, struct sequence_info *);
    int (*decode)(uint32_t, struct decoder_input *, struct decoder_frame *);
    int (*get)(uint32_t, uint32_t, void *, struct decoder_frame **);
    int (*deinit)(uint32_t);
    int (*allocate)(struct val_memory *, uint32_t);
    int (*free)(struct val_memory *, uint32_t);
    int (*power)(int);
    int (*set_engine)(int);
};

struct dimensions {
    uint32_t width, height, coded_width, coded_height;
};

struct slot {
    struct val_memory output;
    uint64_t token;
    int64_t pts;
    bool busy, delivered;
};

struct session {
    int fd;
    uint32_t generation, handle;
    struct dimensions dimensions;
    bool initialized, draining;
    uint8_t csd[MT6572_C2_MAX_CSD_BYTES];
    size_t csd_bytes;
    struct decoder_api api;
    struct val_memory input;
    /* Keep writable legacy descriptors apart from IPC tokens and buffer
     * ownership. Display/free return these exact, stable pointers. */
    struct decoder_frame descriptors[FRAME_SLOTS];
    struct slot frames[FRAME_SLOTS];
};

struct nal {
    const uint8_t *data;
    size_t size, prefix;
    uint8_t type;
};

static int transfer(int fd, void *memory, size_t bytes, int sending)
{
    uint8_t *p = memory;
    while (bytes) {
        ssize_t n = sending ? send(fd, p, bytes, MSG_NOSIGNAL) : recv(fd, p, bytes, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n ? errno : EPIPE;
        p += n; bytes -= n;
    }
    return 0;
}
static int reply(struct session *s, uint32_t command, uint64_t token, int64_t pts,
                 uint32_t flags, const void *payload, size_t bytes)
{
    struct mt6572_c2_header h = {MT6572_C2_MAGIC, MT6572_C2_VERSION, command,
        (uint32_t)bytes, token, pts, s->generation, flags};
    int error = transfer(s->fd, &h, sizeof(h), 1);
    return error || !bytes ? error : transfer(s->fd, (void *)payload, bytes, 1);
}
static size_t prefix(const uint8_t *p, size_t size)
{
    if (size >= 4 && !memcmp(p, "\0\0\0\1", 4)) return 4;
    if (size >= 3 && !memcmp(p, "\0\0\1", 3)) return 3;
    return 0;
}
/* Reject leading junk and empty NALs; Annex-B framing never dereferences past size. */
static int next_nal(const uint8_t **p, size_t *bytes, struct nal *n)
{
    if (!*bytes) return 0;
    size_t start = prefix(*p, *bytes), end;
    if (!start || *bytes <= start || ((*p)[start] & 0x80)) return -EINVAL;
    for (end = start + 1; end < *bytes && !prefix(*p + end, *bytes - end); ++end) {}
    *n = (struct nal){*p, end, start, (*p)[start] & 31};
    *p += end; *bytes -= end;
    return 1;
}
struct bits { const uint8_t *p; size_t count, pos; int error; };
static uint32_t bits(struct bits *b, unsigned count)
{
    uint32_t value = 0;
    if (count > 32 || b->pos + count > b->count) { b->error = 1; return 0; }
    while (count--) { value = (value << 1) | ((b->p[b->pos / 8] >> (7 - b->pos % 8)) & 1); b->pos++; }
    return value;
}
static uint32_t ue(struct bits *b)
{
    unsigned zeros = 0;
    while (!b->error && !bits(b, 1)) if (++zeros > 30) { b->error = 1; return 0; }
    return b->error ? 0 : ((UINT32_C(1) << zeros) - 1) + bits(b, zeros);
}
static int32_t se(struct bits *b)
{
    uint32_t value = ue(b);
    return (value & 1) ? (int32_t)((value + 1) / 2) : -(int32_t)(value / 2);
}
static int scaling_list(struct bits *b, unsigned size)
{
    /* H.264 7.3.2.1.1: each present list has at most 64 signed deltas. */
    int last = 8, next = 8;
    for (unsigned i = 0; i < size; ++i) {
        if (next) {
            int32_t delta = se(b);
            if (b->error || delta < -128 || delta > 127) return EINVAL;
            next = (last + delta + 256) % 256;
        }
        if (next) last = next;
    }
    return 0;
}
/* Bound dimensions and the High-profile extension before an old binary can
 * allocate from untrusted SPS. Only progressive, 8-bit 4:2:0 is admitted.
 * Accepting a syntax here does not advertise that profile in the C2 interface. */
static int validate_sps(const struct nal *n, struct dimensions *picture)
{
    uint8_t rbsp[MT6572_C2_MAX_CSD_BYTES];
    size_t len = 0;
    unsigned zeros = 0;
    if (n->type != 7 ||
        n->prefix >= n->size || n->size > sizeof(rbsp)) return EINVAL;
    for (size_t i = n->prefix + 1; i < n->size; ++i) {
        uint8_t v = n->data[i];
        if (zeros >= 2 && v == 3) {
            if (i + 1 == n->size || n->data[i + 1] > 3) return EINVAL;
            zeros = 0; continue;
        }
        if (len == sizeof(rbsp)) return EINVAL;
        rbsp[len++] = v; zeros = v ? 0 : zeros + 1;
    }
    struct bits b = {rbsp, len * 8, 0, 0};
    uint32_t profile = bits(&b, 8);
    if (b.error) return EINVAL;
    if (profile != 66 && profile != 77 && profile != 100) return ENOTSUP;
    (void)bits(&b, 8); (void)bits(&b, 8);
    if (ue(&b) > 31 || b.error) return EINVAL;
    if (profile == 100) {
        /* Reject monochrome, 4:2:2/4:4:4, high bit depths and transform
         * bypass: the native output copy is specifically 8-bit planar 420. */
        uint32_t chroma = ue(&b), luma_depth = ue(&b), chroma_depth = ue(&b);
        uint32_t bypass = bits(&b, 1);
        if (b.error) return EINVAL;
        if (chroma != 1 || luma_depth || chroma_depth || bypass) return ENOTSUP;
        if (bits(&b, 1)) {
            for (unsigned i = 0; i < 8; ++i) {
                if (bits(&b, 1) && scaling_list(&b, i < 6 ? 16 : 64)) return EINVAL;
            }
        }
        if (b.error) return EINVAL;
    }
    if (ue(&b) > 12 || b.error) return EINVAL;
    uint32_t poc = ue(&b);
    if (poc == 0) { if (ue(&b) > 12) return EINVAL; }
    else if (poc == 1) {
        (void)bits(&b, 1); (void)se(&b); (void)se(&b);
        uint32_t cycle = ue(&b);
        if (cycle > 255) return EINVAL;
        for (uint32_t i = 0; i < cycle; ++i) (void)se(&b);
    } else if (poc != 2) return EINVAL;
    if (ue(&b) > 16) return EINVAL;
    (void)bits(&b, 1);
    uint32_t mbw = ue(&b), mbh = ue(&b), progressive = bits(&b, 1);
    if (b.error) return EINVAL;
    if (mbw >= MT6572_C2_MAX_WIDTH / 16 || mbh >= MT6572_C2_MAX_HEIGHT / 16 ||
        !progressive) return ENOTSUP;
    (void)bits(&b, 1);
    uint32_t left = 0, right = 0, top = 0, bottom = 0;
    if (bits(&b, 1)) { left = ue(&b); right = ue(&b); top = ue(&b); bottom = ue(&b); }
    uint32_t w = (mbw + 1) * 16, h = (mbh + 1) * 16;
    if (b.error || left > w / 2 || right > w / 2 || top > h / 2 || bottom > h / 2 ||
        left + right >= w / 2 || top + bottom >= h / 2) return EINVAL;
    picture->coded_width = w;
    picture->coded_height = h;
    w -= 2 * (left + right);
    h -= 2 * (top + bottom);
    /* Left/top crop needs plane offsets and is not silently misrepresented. */
    if (left || top || w < 16 || h < 16) return ENOTSUP;
    picture->width = w;
    picture->height = h;
    return 0;
}

static int append_config(struct session *s, const struct nal *n)
{
    const uint8_t *cursor = s->csd;
    size_t bytes = s->csd_bytes;
    struct nal cached;

    if (n->type != 7 && n->type != 8)
        return EINVAL;
    while (next_nal(&cursor, &bytes, &cached) > 0) {
        size_t payload = n->size - n->prefix;
        if (payload == cached.size - cached.prefix &&
            !memcmp(n->data + n->prefix, cached.data + cached.prefix, payload))
            return 0;
    }
    if (s->initialized)
        return ENOTSUP;
    if (n->size > sizeof(s->csd) - s->csd_bytes)
        return E2BIG;
    memcpy(s->csd + s->csd_bytes, n->data, n->size);
    s->csd_bytes += n->size;
    return 0;
}

static int configure(struct session *s, const uint8_t *data, size_t bytes)
{
    struct nal n;
    int rc;

    if (!bytes || bytes > MT6572_C2_MAX_CSD_BYTES)
        return EINVAL;
    while ((rc = next_nal(&data, &bytes, &n)) > 0) {
        int error = append_config(s, &n);
        if (error)
            return error;
    }
    return rc < 0 ? -rc : 0;
}

static int parse_config(struct session *s)
{
    const uint8_t *cursor = s->csd;
    size_t bytes = s->csd_bytes;
    bool sps = false, pps = false;
    struct nal n;

    while (next_nal(&cursor, &bytes, &n) > 0) {
        if (n.type == 8) {
            pps = true;
            continue;
        }
        struct dimensions picture = {0};
        int error = validate_sps(&n, &picture);
        if (error)
            return error;
        if (sps && memcmp(&s->dimensions, &picture, sizeof(picture)))
            return ENOTSUP;
        s->dimensions = picture;
        sps = true;
    }
    return sps && pps && !bytes ? 0 : EINVAL;
}

static int allocate(struct session *s, struct val_memory *buffer, size_t bytes)
{
    if (buffer->va && bytes <= buffer->size)
        return 0;
    if (buffer->va && s->api.free(buffer, sizeof(*buffer)))
        return EIO;
    *buffer = (struct val_memory) {
        .type = 3, /* Hardware noncacheable. */
        .codec = 1,
        .size = bytes,
        .alignment = 4096,
    };
    if (s->api.allocate(buffer, sizeof(*buffer)) ||
        !buffer->va || !buffer->iova || buffer->size < bytes ||
        (buffer->va & 4095) || (buffer->iova & 4095))
        return ENOMEM;
    return 0;
}

static struct slot *find_frame(struct session *s, const struct decoder_frame *frame)
{
    for (size_t i = 0; i < FRAME_SLOTS; i++)
        if (&s->descriptors[i] == frame && s->frames[i].busy)
            return &s->frames[i];
    return NULL;
}

static int reap(struct session *s)
{
    for (size_t i = 0; i < FRAME_SLOTS; i++) {
        struct decoder_frame *frame = NULL;
        if (s->api.get(s->handle, GET_FREE_FRAME, NULL, &frame))
            return EIO;
        if (!frame)
            return 0;
        struct slot *slot = find_frame(s, frame);
        if (!slot)
            return EPROTO;
        slot->busy = false;
    }
    return 0;
}

static int emit_frame(struct session *s, const struct decoder_frame *frame,
                      const struct slot *slot)
{
    const struct dimensions *picture = &s->dimensions;
    size_t source_span = picture->coded_width * picture->coded_height * 3 / 2;
    size_t bytes = picture->width * picture->height * 3 / 2;
    const uint8_t *source = (void *)(uintptr_t)slot->output.va;

    if (frame->base.va != slot->output.va || frame->base.iova != slot->output.iova ||
        frame->buffer_width != picture->coded_width ||
        frame->buffer_height != picture->coded_height ||
        source_span > slot->output.size)
        return EPROTO;

    uint8_t *packet = malloc(sizeof(struct mt6572_c2_frame_info) + bytes);
    if (!packet)
        return ENOMEM;
    struct mt6572_c2_frame_info info = {picture->width, picture->height, bytes, 0};
    memcpy(packet, &info, sizeof(info));
    uint8_t *destination = packet + sizeof(info);
    for (unsigned int plane = 0; plane < 3; plane++) {
        unsigned int shift = plane != 0;
        size_t copy = picture->width >> shift;
        size_t pitch = picture->coded_width >> shift;
        size_t height = picture->height >> shift;
        for (size_t row = 0; row < height; row++)
            memcpy(destination + row * copy, source + row * pitch, copy);
        source += pitch * (picture->coded_height >> shift);
        destination += copy * height;
    }

    int error = reply(s, MT6572_C2_FRAME, slot->token, slot->pts, 0, packet,
                      sizeof(info) + bytes);
    free(packet);
    return error;
}

static int display(struct session *s)
{
    for (size_t i = 0; i < FRAME_SLOTS; i++) {
        struct decoder_frame *frame = NULL;

        if (s->api.get(s->handle, GET_DISPLAY_FRAME, NULL, &frame))
            return EIO;
        if (!frame)
            return reap(s);
        struct slot *slot = find_frame(s, frame);
        if (!slot)
            return EPROTO;
        if (frame->status & (FRAME_REPEAT | FRAME_NO_DISPLAY | FRAME_UNUSED))
            continue;
        if (slot->delivered)
            return EPROTO;
        /* Display acknowledges the frame. Its output allocation is coherent,
         * so copying it does not change cache ownership of the next job. */
        int error = emit_frame(s, frame, slot);
        if (error)
            return error;
        slot->delivered = true;
    }
    return ELOOP;
}

static int initialize(struct session *s, struct decoder_input *input)
{
    struct sequence_info sequence = {0};
    struct dimensions *picture = &s->dimensions;

    /* On Z1 the first AU is needed by Init and again by Decode. Initializing
     * the binary with SPS/PPS alone leaves its decode path unconfigured. */
    if (s->api.create(&s->handle, VIDEO_H264) || !s->handle ||
        s->api.init(s->handle, input, &sequence))
        return EIO;
    s->initialized = true;
    if (sequence.buffer_width != picture->coded_width ||
        sequence.buffer_height != picture->coded_height ||
        sequence.picture_width != picture->width ||
        sequence.picture_height != picture->height)
        return EPROTO;
    struct mt6572_c2_format format = {picture->width, picture->height};
    return reply(s, MT6572_C2_FORMAT, 0, 0, 0, &format, sizeof(format));
}

static int submit(struct session *s, const uint8_t *data, size_t bytes,
                  uint64_t token, int64_t pts)
{
    bool first = !s->initialized;
    int error = first ? parse_config(s) : display(s);
    if (error)
        return error;

    size_t config_bytes = first ? s->csd_bytes : 0;
    size_t input_bytes = config_bytes + bytes;
    /* Bitreader lookahead needs zero padding after the logical write cursor. */
    size_t allocation = (input_bytes + 64 + 4095) & ~(size_t)4095;
    error = allocate(s, &s->input, allocation);
    if (error)
        return error;
    uint8_t *input_bytes_va = (void *)(uintptr_t)s->input.va;
    memcpy(input_bytes_va, s->csd, config_bytes);
    memcpy(input_bytes_va + config_bytes, data, bytes);
    memset(input_bytes_va + input_bytes, 0, 64);
    struct decoder_input input = {
        .base = {s->input.va, s->input.iova, s->input.size},
        .read = s->input.va,
        .write = s->input.va + input_bytes,
        .timestamp = (uint32_t)token,
    };
    if (first) {
        error = initialize(s, &input);
        if (error)
            return error;
        input.read = input.base.va;
        input.write = input.base.va + input_bytes;
    }

    size_t i;
    for (i = 0; i < FRAME_SLOTS && s->frames[i].busy; i++)
        ;
    if (i == FRAME_SLOTS)
        return ENOBUFS;
    struct slot *slot = &s->frames[i];
    struct decoder_frame *frame = &s->descriptors[i];
    size_t span = s->dimensions.coded_width * s->dimensions.coded_height * 3 / 2;
    error = allocate(s, &slot->output, span + 4096);
    if (error)
        return error;
    *frame = (struct decoder_frame) {
        .base = {slot->output.va, slot->output.iova, slot->output.size},
        .buffer_width = s->dimensions.coded_width,
        .buffer_height = s->dimensions.coded_height,
        .timestamp = (uint32_t)token,
    };
    slot->token = token;
    slot->pts = pts;
    slot->busy = true;
    slot->delivered = false;
    int result = s->api.decode(s->handle, &input, frame);
    if (result) {
        fprintf(stderr, "Z1 H.264 decode failed: %d\n", result);
        return EIO;
    }
    return display(s);
}

static int access_unit(struct session *s, uint8_t *data, size_t bytes,
                       uint64_t token, int64_t pts)
{
    const uint8_t *cursor = data;
    struct nal n;
    size_t written = 0;
    int rc;

    if (!bytes || s->draining)
        return EINVAL;
    while ((rc = next_nal(&cursor, &bytes, &n)) > 0) {
        switch (n.type) {
        case 7:
        case 8: {
            int error = append_config(s, &n);
            if (error)
                return error;
            break;
        }
        case 1:
        case 5:
            memmove(data + written, n.data, n.size);
            written += n.size;
            break;
        case 6: /* Supplemental enhancement information. */
        case 9: /* Access unit delimiter. */
        case 12: /* Filler. */
            break;
        default:
            return ENOTSUP;
        }
    }
    if (rc < 0 || !written)
        return EINVAL;
    return submit(s, data, written, token, pts);
}

static int close_decoder(struct session *s)
{
    if (!s->initialized)
        return 0;
    if (s->api.power(1))
        return EIO;
    int result = s->api.deinit(s->handle);
    s->initialized = false;
    int unpower = s->api.power(0);
    /* Release in this stock driver can dereference already freed state after
     * DeInit. The disposable child closes its device fd and mappings on exit.
     * RESET starts a fresh child after acknowledging the request. */
    return result || unpower ? EIO : 0;
}

static int load_api(struct decoder_api *api)
{
    void *driver = load_legacy_codec();
    if (!driver)
        return ENOENT;

#define LOAD(field, source, symbol) do { \
    api->field = (__typeof__(api->field))dlsym(source, symbol); \
    if (!api->field) { \
        fprintf(stderr, "Z1 H.264 missing %s: %s\n", symbol, dlerror()); \
        return ENOENT; \
    } \
} while (0)
    LOAD(create, driver, "eVDecDrvCreate");
    LOAD(init, driver, "eVDecDrvInit");
    LOAD(decode, driver, "eVDecDrvDecode");
    LOAD(get, driver, "eVDecDrvGetParam");
    LOAD(deinit, driver, "eVDecDrvDeInit");
    LOAD(allocate, RTLD_DEFAULT, "eVideoMemAlloc");
    LOAD(free, RTLD_DEFAULT, "eVideoMemFree");
    LOAD(power, RTLD_DEFAULT, "mt6572_bridge_power");
    LOAD(set_engine, RTLD_DEFAULT, "mt6572_bridge_set_engine");
#undef LOAD
    return api->set_engine(0) ? EIO : 0;
}

static int process_request(struct session *s, const struct mt6572_c2_header *h,
                           uint8_t *payload)
{
    if (h->command != MT6572_C2_CONFIG && h->command != MT6572_C2_AU &&
        h->payload_bytes)
        return EINVAL;

    switch (h->command) {
    case MT6572_C2_CONFIG:
        return configure(s, payload, h->payload_bytes);
    case MT6572_C2_CLOSE:
    case MT6572_C2_RESET:
        return close_decoder(s);
    case MT6572_C2_AU:
    case MT6572_C2_DRAIN: {
        if (h->command == MT6572_C2_DRAIN && !s->initialized)
            return 0;
        if (s->api.power(1))
            return EIO;
        int error;
        if (h->command == MT6572_C2_AU) {
            error = access_unit(s, payload, h->payload_bytes, h->token, h->pts);
        } else {
            int rc = s->draining ? 0 : s->api.decode(s->handle, NULL, NULL);
            s->draining = true;
            error = rc ? EIO : display(s);
        }
        int unpower = s->api.power(0);
        return error ? error : unpower ? EIO : 0;
    }
    default:
        return ENOTSUP;
    }
}

static int serve(int fd)
{
    struct session *s = calloc(1, sizeof(*s));
    if (!s)
        return 1;
    s->fd = fd;
    if (load_api(&s->api)) {
        free(s);
        return 1;
    }

    const struct timeval active = {35, 0}, idle = {0, 0};
    int status = 0;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &active, sizeof(active)))
        goto done;
    for (;;) {
        struct mt6572_c2_header h;
        uint8_t *header = (void *)&h;
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle)) ||
            transfer(fd, header, 1, 0) ||
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &active, sizeof(active)) ||
            transfer(fd, header + 1, sizeof(h) - 1, 0))
            break;

        if (h.magic != MT6572_C2_MAGIC || h.version != MT6572_C2_VERSION ||
            !h.generation || (h.flags & ~MT6572_C2_FLAG_EOS) ||
            (h.command != MT6572_C2_DRAIN && h.flags) ||
            h.payload_bytes > MT6572_C2_MAX_AU_BYTES ||
            (h.command == MT6572_C2_CONFIG && h.payload_bytes > MT6572_C2_MAX_CSD_BYTES) ||
            (s->generation && h.generation != s->generation && h.command != MT6572_C2_RESET))
            break;
        s->generation = h.generation;

        uint8_t *payload = h.payload_bytes ? malloc(h.payload_bytes) : NULL;
        if (h.payload_bytes && (!payload || transfer(fd, payload, h.payload_bytes, 0))) {
            free(payload);
            break;
        }
        int32_t error = process_request(s, &h, payload);
        free(payload);
        if (error) {
            (void)reply(s, MT6572_C2_ERROR, h.token, h.pts, 0, &error, sizeof(error));
            break;
        }
        uint32_t response = h.command == MT6572_C2_DRAIN ? MT6572_C2_DRAINED : MT6572_C2_ACK;
        if (reply(s, response, h.token, h.pts, h.flags, NULL, 0))
            break;

        if (h.command == MT6572_C2_RESET) {
            status = RESTART_SESSION;
            break;
        }
        if (h.command == MT6572_C2_CLOSE)
            break;
    }

done:
    (void)close_decoder(s);
    free(s);
    return status;
}

static int server_socket(void)
{
    const char *inherited = getenv("ANDROID_SOCKET_mt6572_vcodec");
    if (!inherited)
        return -1;
    char *end;
    errno = 0;
    long fd = strtol(inherited, &end, 10);
    if (errno || end == inherited || *end || fd < 0 || fd > INT32_MAX)
        return -1;

    struct sockaddr_un address = {0};
    socklen_t length = sizeof(address), type_length = sizeof(int);
    int type = 0;
    if (getsockname(fd, (struct sockaddr *)&address, &length) ||
        address.sun_family != AF_UNIX ||
        !memchr(address.sun_path, 0, sizeof(address.sun_path)) ||
        strcmp(address.sun_path, MT6572_C2_SOCKET) ||
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_length) ||
        type != SOCK_STREAM)
        return -1;
    return fd;
}

static void serve_client(int server, int fd)
{
    int status;
    pid_t parent = getpid();
    do {
        pid_t child = fork();
        if (child < 0)
            return;
        if (child == 0) {
            close(server);
            if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent)
                _exit(1);
            _exit(serve(fd));
        }
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited < 0)
            return;
    } while (WIFEXITED(status) && WEXITSTATUS(status) == RESTART_SESSION);
}

int main(void)
{
    if (sizeof(void *) != 4)
        return 2;
    int server = server_socket();
    if (server < 0 || listen(server, 1))
        return 1;
    for (;;) {
        int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }

        struct ucred cred;
        socklen_t length = sizeof(cred);
        if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &length) &&
            (cred.uid == 1046 || cred.uid == 0)) /* Android AID_MEDIA_CODEC. */
            serve_client(server, fd);
        close(fd);
    }
}

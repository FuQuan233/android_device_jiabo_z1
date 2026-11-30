/* SPDX-License-Identifier: Apache-2.0 */
#ifndef Z1_MT6572_ENCODER_PROTOCOL_H
#define Z1_MT6572_ENCODER_PROTOCOL_H
#include "worker_protocol.h"

/* Same pointer-free, 40-byte little-endian mt6572_c2_header as the decoder.
 * A different socket/magic prevents accidental cross-protocol dispatch. */
#define MT6572_ENC_SOCKET "/dev/socket/mt6572-venc"
#define MT6572_ENC_MAGIC UINT32_C(0x4d544532)
#define MT6572_ENC_VERSION UINT32_C(2)
#define MT6572_ENC_MAX_WIDTH UINT32_C(320)
#define MT6572_ENC_MAX_HEIGHT UINT32_C(240)
#define MT6572_ENC_MAX_FRAME_BYTES (MT6572_ENC_MAX_WIDTH * MT6572_ENC_MAX_HEIGHT * 3 / 2)
#define MT6572_ENC_MAX_PACKET_BYTES UINT32_C(4194304)
#define MT6572_ENC_MAX_CSD_BYTES UINT32_C(65536)
#define MT6572_ENC_FLAG_EOS UINT32_C(1)
#define MT6572_ENC_FLAG_KEY_FRAME UINT32_C(2)

enum mt6572_enc_command {
    MT6572_ENC_CONFIG = 1,
    MT6572_ENC_FRAME = 2,
    MT6572_ENC_DRAIN = 3,
    MT6572_ENC_RESET = 4,
    MT6572_ENC_CLOSE = 5,
    MT6572_ENC_ACK = 0x81,
    MT6572_ENC_CSD = 0x82,
    MT6572_ENC_PACKET = 0x83,
    MT6572_ENC_DRAINED = 0x84,
    MT6572_ENC_ERROR = 0xff,
};
struct mt6572_enc_config {
    uint32_t codec; /* Stock format 1 = MPEG-4. */
    uint32_t width, height;
    uint32_t bitrate; /* bits/second */
    uint32_t frame_rate; /* integer frames/second */
    uint32_t key_interval; /* frames; B frames are disabled */
    uint32_t level; /* MPEG-4 Simple Profile Level 0 or 3. */
};
/* CONFIG takes exactly config and emits a sequence header, then ACK.
 * FRAME takes packed I420, emits zero or more PACKETs and ACK. PACKET token
 * and PTS identify its originating input, including a previous pipeline input;
 * its only possible flag is KEY_FRAME. CSD/ACK/ERROR flags are zero.
 * DRAIN takes no payload, may carry EOS, emits remaining PACKETs and DRAINED
 * carrying the same EOS flag, with no additional ACK. RESET/CLOSE take no
 * payload and finish actual stream cleanup before ACK. RESET discards pending
 * old-generation output and is the only request allowed to change generation.
 * ERROR payload is one signed int32 positive errno. No pointers cross IPC.
 * Unsupported formats, alignment, stream changes and exhausted pending queues
 * fail explicitly; profile/codec feature support is not implied by the wire.
 */
#if defined(__cplusplus)
static_assert(sizeof(mt6572_enc_config) == 28, "encoder config ABI");
#else
_Static_assert(sizeof(struct mt6572_enc_config) == 28, "encoder config ABI");
#endif
#endif

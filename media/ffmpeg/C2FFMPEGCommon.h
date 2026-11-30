/*
 * Copyright 2022 Michael Goffioul <michael.goffioul@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef C2_FFMPEG_COMPONENT_COMMON_H
#define C2_FFMPEG_COMPONENT_COMMON_H

#include <media/stagefright/foundation/MediaDefs.h>
#include <C2.h>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace android {

typedef struct {
    const char* name;
    const char* mediaType;
    enum AVCodecID codecID;
} C2FFMPEGComponentInfo;

inline c2_status_t appendExtradata(AVCodecContext* ctx, const uint8_t* data, size_t size) {
    constexpr size_t maxExtra = 1024 * 1024;
    if (!size) return C2_OK;
    if (ctx->extradata_size < 0 || size > maxExtra ||
        static_cast<size_t>(ctx->extradata_size) > maxExtra - size) return C2_BAD_VALUE;
    const size_t newSize = ctx->extradata_size + size;
    auto* storage = static_cast<uint8_t*>(av_realloc(
            ctx->extradata, newSize + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!storage) return C2_NO_MEMORY;
    memcpy(storage + ctx->extradata_size, data, size);
    memset(storage + newSize, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    ctx->extradata = storage;
    ctx->extradata_size = static_cast<int>(newSize);
    return C2_OK;
}

} // namespace android

#endif // C2_FFMPEG_COMPONENT_COMMON_H

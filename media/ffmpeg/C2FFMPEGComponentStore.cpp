/*
 * Copyright (C) 2022 Michael Goffioul <michael.goffioul@gmail.com>
 * Copyright (C) 2025 KonstaKANG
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

#define LOG_TAG "C2FFMPEGComponentStore"
#include <android-base/properties.h>

#include "C2FFMPEGCommon.h"
#include "C2FFMPEGAudioDecodeComponent.h"
#include "C2FFMPEGAudioDecodeInterface.h"
#include "C2FFMPEGAudioEncodeComponent.h"
#include "C2FFMPEGVideoDecodeComponent.h"
#include "C2FFMPEGVideoDecodeInterface.h"

#include "C2FFMPEGComponentStore.h"

namespace android {

static const C2FFMPEGComponentInfo kFFMPEGVideoComponents[] = {
    { "c2.z1.vc1.decoder",  "video/vc1",       AV_CODEC_ID_VC1 },
    { "c2.z1.wmv1.decoder", "video/x-ms-wmv1", AV_CODEC_ID_WMV1 },
    { "c2.z1.wmv2.decoder", "video/x-ms-wmv2", AV_CODEC_ID_WMV2 },
    { "c2.z1.wmv3.decoder", "video/x-ms-wmv",  AV_CODEC_ID_WMV3 },
    { "c2.z1.divx.decoder", MEDIA_MIMETYPE_VIDEO_DIVX, AV_CODEC_ID_MPEG4 },
    { "c2.z1.divx3.decoder", MEDIA_MIMETYPE_VIDEO_DIVX3, AV_CODEC_ID_MSMPEG4V3 },
    { "c2.z1.xvid.decoder", MEDIA_MIMETYPE_VIDEO_XVID, AV_CODEC_ID_MPEG4 },
    { "c2.z1.mjpeg.decoder", MEDIA_MIMETYPE_VIDEO_MJPEG, AV_CODEC_ID_MJPEG },
    { "c2.z1.rv30.decoder", "video/rv30", AV_CODEC_ID_RV30 },
    { "c2.z1.rv40.decoder", "video/rv40", AV_CODEC_ID_RV40 },
};

static const C2FFMPEGComponentInfo kFFMPEGAudioComponents[] = {
    { "c2.z1.ape.decoder", "audio/ape", AV_CODEC_ID_APE },
    { "c2.z1.wma1.decoder", "audio/x-ms-wma1", AV_CODEC_ID_WMAV1 },
    { "c2.z1.wma2.decoder", MEDIA_MIMETYPE_AUDIO_WMA, AV_CODEC_ID_WMAV2 },
    { "c2.z1.wmapro.decoder", "audio/x-ms-wmapro", AV_CODEC_ID_WMAPRO },
    { "c2.z1.wmalossless.decoder", "audio/x-ms-wmalossless", AV_CODEC_ID_WMALOSSLESS },
    { "c2.z1.adpcm-ms.decoder", "audio/x-adpcm-ms", AV_CODEC_ID_ADPCM_MS },
    { "c2.z1.adpcm-ima.decoder", "audio/x-adpcm-dvi-ima", AV_CODEC_ID_ADPCM_IMA_WAV },
    { "c2.z1.cook.decoder", "audio/vnd.rn-realaudio", AV_CODEC_ID_COOK },
    { "c2.z1.gsm.decoder", "audio/gsm", AV_CODEC_ID_GSM },
    { "c2.z1.gsm-ms.decoder", "audio/x-gsm-ms", AV_CODEC_ID_GSM_MS },
};

static const C2FFMPEGComponentInfo kFFMPEGAudioEncoders[] = {
    { "c2.z1.adpcm-ms.encoder", "audio/x-adpcm-ms", AV_CODEC_ID_ADPCM_MS },
    { "c2.z1.adpcm-ima.encoder", "audio/x-adpcm-dvi-ima", AV_CODEC_ID_ADPCM_IMA_WAV },
    { "c2.z1.vorbis.encoder", MEDIA_MIMETYPE_AUDIO_VORBIS, AV_CODEC_ID_VORBIS },
};

C2FFMPEGComponentStore::C2FFMPEGComponentStore()
    : mReflectorHelper(std::make_shared<C2ReflectorHelper>()),
      mInterface(mReflectorHelper) {
}

C2FFMPEGComponentStore::~C2FFMPEGComponentStore() = default;

C2String C2FFMPEGComponentStore::getName() const {
    return "vendor-software";
}

c2_status_t C2FFMPEGComponentStore::createComponent(
        C2String name,
        std::shared_ptr<C2Component>* const component) {
    ALOGD("createComponent: %s", name.c_str());
    for (const auto& entry : kFFMPEGAudioEncoders) {
        if (name != entry.name) continue;
        *component = std::make_shared<C2FFMPEGAudioEncodeComponent>(
                &entry, std::make_shared<C2FFMPEGAudioEncodeInterface>(&entry, mReflectorHelper));
        return C2_OK;
    }
    for (const auto &entry : kFFMPEGAudioComponents) {
        auto info = &entry;
        if (name == info->name) {
            component->reset();
            *component = std::shared_ptr<C2Component>(
                    new C2FFMPEGAudioDecodeComponent(
                            info, std::make_shared<C2FFMPEGAudioDecodeInterface>(info, mReflectorHelper)));
            return C2_OK;
        }
    }
    for (const auto &entry : kFFMPEGVideoComponents) {
        auto info = &entry;
        if (name == info->name) {
            component->reset();
            *component = std::shared_ptr<C2Component>(
                    new C2FFMPEGVideoDecodeComponent(
                            info, std::make_shared<C2FFMPEGVideoDecodeInterface>(info, mReflectorHelper)));
            return C2_OK;
        }
    }
    return C2_NOT_FOUND;
}

c2_status_t C2FFMPEGComponentStore::createInterface(
        C2String name,
        std::shared_ptr<C2ComponentInterface>* const interface) {
    ALOGD("createInterface: %s", name.c_str());
    for (const auto& entry : kFFMPEGAudioEncoders) {
        if (name != entry.name) continue;
        *interface = std::make_shared<SimpleInterface<C2FFMPEGAudioEncodeInterface>>(
                entry.name, 0, std::make_shared<C2FFMPEGAudioEncodeInterface>(
                        &entry, mReflectorHelper));
        return C2_OK;
    }
    for (const auto &entry : kFFMPEGAudioComponents) {
        auto info = &entry;
        if (name == info->name) {
            interface->reset();
            *interface = std::shared_ptr<C2ComponentInterface>(
                    new SimpleInterface<C2FFMPEGAudioDecodeInterface>(
                            info->name, 0, std::make_shared<C2FFMPEGAudioDecodeInterface>(info, mReflectorHelper)));
            return C2_OK;
        }
    }
    for (const auto &entry : kFFMPEGVideoComponents) {
        auto info = &entry;
        if (name == info->name) {
            interface->reset();
            *interface = std::shared_ptr<C2ComponentInterface>(
                    new SimpleInterface<C2FFMPEGVideoDecodeInterface>(
                            info->name, 0, std::make_shared<C2FFMPEGVideoDecodeInterface>(info, mReflectorHelper)));
            return C2_OK;
        }
    }
    ALOGE("createInterface: unknown component = %s", name.c_str());
    return C2_NOT_FOUND;
}

std::vector<std::shared_ptr<const C2Component::Traits>>
        C2FFMPEGComponentStore::listComponents() {
    std::vector<std::shared_ptr<const C2Component::Traits>> ret;
    auto add = [&ret](const auto& entries, auto domain, auto kind) {
        for (const auto &entry : entries) {
            const AVCodec* codec = kind == C2Component::KIND_ENCODER
                    ? avcodec_find_encoder(entry.codecID) : avcodec_find_decoder(entry.codecID);
            if (!codec) continue;
            auto traits = std::make_shared<C2Component::Traits>();
            traits->name = entry.name;
            traits->domain = domain;
            traits->kind = kind;
            traits->mediaType = entry.mediaType;
            traits->rank = 768;
            ret.push_back(std::move(traits));
        }
    };
    add(kFFMPEGAudioComponents, C2Component::DOMAIN_AUDIO, C2Component::KIND_DECODER);
    add(kFFMPEGVideoComponents, C2Component::DOMAIN_VIDEO, C2Component::KIND_DECODER);
    add(kFFMPEGAudioEncoders, C2Component::DOMAIN_AUDIO, C2Component::KIND_ENCODER);
    return ret;
}

c2_status_t C2FFMPEGComponentStore::copyBuffer(
        std::shared_ptr<C2GraphicBuffer> /* src */,
        std::shared_ptr<C2GraphicBuffer> /* dst */) {
    return C2_OMITTED;
}

c2_status_t C2FFMPEGComponentStore::query_sm(
        const std::vector<C2Param*>& stackParams,
        const std::vector<C2Param::Index>& heapParamIndices,
        std::vector<std::unique_ptr<C2Param>>* const heapParams) const {
    return mInterface.query(stackParams, heapParamIndices, C2_MAY_BLOCK, heapParams);
}

c2_status_t C2FFMPEGComponentStore::config_sm(
        const std::vector<C2Param*>& params,
        std::vector<std::unique_ptr<C2SettingResult>>* const failures) {
    return mInterface.config(params, C2_MAY_BLOCK, failures);
}

std::shared_ptr<C2ParamReflector> C2FFMPEGComponentStore::getParamReflector() const {
    return mReflectorHelper;
}

c2_status_t C2FFMPEGComponentStore::querySupportedParams_nb(
        std::vector<std::shared_ptr<C2ParamDescriptor>>* const params) const {
    return mInterface.querySupportedParams(params);
}

c2_status_t C2FFMPEGComponentStore::querySupportedValues_sm(
        std::vector<C2FieldSupportedValuesQuery>& fields) const {
    return mInterface.querySupportedValues(fields, C2_MAY_BLOCK);
}

} // namespace android

// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "C2FFMPEGAudioEncoder"
#include "C2FFMPEGAudioEncodeComponent.h"

#include <algorithm>
#include <initializer_list>
#include <log/log.h>

extern "C" {
#include <libavutil/mathematics.h>
}

namespace android {
namespace {

constexpr size_t kMaxInputBytes = 64 * 1024;
constexpr int kMaxFrameSamples = 4096;
constexpr int kMaxPacketBytes = 64 * 1024;
constexpr int kAdpcmBlockBytes = 1024;

c2_status_t avStatus(int status) {
    return status == AVERROR(ENOMEM) ? C2_NO_MEMORY : C2_CORRUPTED;
}

} // namespace

C2FFMPEGAudioEncodeInterface::C2FFMPEGAudioEncodeInterface(
        const C2FFMPEGComponentInfo* info,
        const std::shared_ptr<C2ReflectorHelper>& reflector)
    : SimpleInterface<void>::BaseParams(reflector, info->name, C2Component::KIND_ENCODER,
                                        C2Component::DOMAIN_AUDIO, info->mediaType) {
    noPrivateBuffers();
    noInputReferences();
    noOutputReferences();
    noInputLatency();
    noTimeStretch();

    const bool vorbis = info->codecID == AV_CODEC_ID_VORBIS;
    auto rates = vorbis ? std::initializer_list<uint32_t>{32000, 44100, 48000}
                        : std::initializer_list<uint32_t>{8000, 11025, 12000, 16000, 22050,
                                                          24000, 32000, 44100, 48000};
    addParameter(DefineParam(mSampleRate, C2_PARAMKEY_SAMPLE_RATE)
        .withDefault(new C2StreamSampleRateInfo::input(0u, vorbis ? 44100 : 16000))
        .withFields({C2F(mSampleRate, value).oneOf(rates)})
        .withSetter(Setter<decltype(*mSampleRate)>::StrictValueWithNoDeps).build());
    addParameter(DefineParam(mChannels, C2_PARAMKEY_CHANNEL_COUNT)
        .withDefault(new C2StreamChannelCountInfo::input(0u, vorbis ? 2 : 1))
        .withFields({C2F(mChannels, value).inRange(vorbis ? 2 : 1, 2)})
        .withSetter(Setter<decltype(*mChannels)>::StrictValueWithNoDeps).build());
    addParameter(DefineParam(mEncoding, C2_PARAMKEY_PCM_ENCODING)
        .withConstValue(new C2StreamPcmEncodingInfo::input(0u, C2Config::PCM_16)).build());
    addParameter(DefineParam(mMaxInputSize, C2_PARAMKEY_INPUT_MAX_BUFFER_SIZE)
        .withConstValue(new C2StreamMaxBufferSizeInfo::input(0u, kMaxInputBytes)).build());
    addParameter(DefineParam(mBitrateMode, C2_PARAMKEY_BITRATE_MODE)
        .withConstValue(new C2StreamBitrateModeTuning::output(0u,
                vorbis ? C2Config::BITRATE_IGNORE : C2Config::BITRATE_CONST)).build());
    if (vorbis) {
        addParameter(DefineParam(mQuality, C2_PARAMKEY_QUALITY)
            .withDefault(new C2StreamQualityTuning::output(0u, 4))
            .withFields({C2F(mQuality, value).inRange(1, 10)})
            .withSetter(Setter<decltype(*mQuality)>::StrictValueWithNoDeps).build());
    }
}

C2FFMPEGAudioEncodeComponent::C2FFMPEGAudioEncodeComponent(
        const C2FFMPEGComponentInfo* info,
        const std::shared_ptr<C2FFMPEGAudioEncodeInterface>& intf)
    : SimpleC2Component(std::make_shared<SimpleInterface<C2FFMPEGAudioEncodeInterface>>(
            info->name, 0, intf)), mCodecId(info->codecID), mIntf(intf) {}

C2FFMPEGAudioEncodeComponent::~C2FFMPEGAudioEncodeComponent() { closeEncoder(); }

c2_status_t C2FFMPEGAudioEncodeComponent::onInit() { return C2_OK; }
c2_status_t C2FFMPEGAudioEncodeComponent::onStop() { closeEncoder(); return C2_OK; }
void C2FFMPEGAudioEncodeComponent::onReset() { closeEncoder(); }
void C2FFMPEGAudioEncodeComponent::onRelease() { closeEncoder(); }
c2_status_t C2FFMPEGAudioEncodeComponent::onFlush_sm() { closeEncoder(); return C2_OK; }

void C2FFMPEGAudioEncodeComponent::closeEncoder() {
    av_packet_free(&mPacket);
    av_frame_free(&mFrame);
    avcodec_free_context(&mContext);
    mPcm.clear();
    mFilled = 0;
    mAnchor = 0;
    mSubmittedSamples = 0;
    mStarted = mCsdSent = mEos = mFailed = false;
}

c2_status_t C2FFMPEGAudioEncodeComponent::openEncoder() {
    const AVCodec* codec = avcodec_find_encoder(mCodecId);
    if (!codec) return C2_NOT_FOUND;
    mContext = avcodec_alloc_context3(codec);
    mFrame = av_frame_alloc();
    mPacket = av_packet_alloc();
    if (!mContext || !mFrame || !mPacket) return C2_NO_MEMORY;

    {
        C2FFMPEGAudioEncodeInterface::Lock lock = mIntf->lock();
        mContext->sample_rate = mIntf->sampleRate();
        av_channel_layout_default(&mContext->ch_layout, mIntf->channels());
        mContext->global_quality = FF_QP2LAMBDA * mIntf->quality();
    }
    mContext->time_base = AVRational{1, mContext->sample_rate};
    mContext->thread_count = 1;
    switch (mCodecId) {
    case AV_CODEC_ID_VORBIS:
        mContext->sample_fmt = AV_SAMPLE_FMT_FLTP;
        mContext->flags |= AV_CODEC_FLAG_QSCALE;
        break;
    case AV_CODEC_ID_ADPCM_IMA_WAV:
        mContext->sample_fmt = AV_SAMPLE_FMT_S16P;
        break;
    case AV_CODEC_ID_ADPCM_MS:
        mContext->sample_fmt = AV_SAMPLE_FMT_S16;
        break;
    default:
        return C2_BAD_VALUE;
    }
    int status = avcodec_open2(mContext, codec, nullptr);
    if (status < 0) {
        ALOGE("Could not open %s encoder: %d", codec->name, status);
        return avStatus(status);
    }
    const int samples = mContext->frame_size;
    if (samples <= 0 || samples > kMaxFrameSamples) return C2_CORRUPTED;
    if (mCodecId != AV_CODEC_ID_VORBIS && mContext->block_align != kAdpcmBlockBytes)
        return C2_CORRUPTED;
    mPcm.resize(samples * mContext->ch_layout.nb_channels);
    mFrame->nb_samples = samples;
    mFrame->format = mContext->sample_fmt;
    mFrame->sample_rate = mContext->sample_rate;
    status = av_channel_layout_copy(&mFrame->ch_layout, &mContext->ch_layout);
    if (status >= 0) status = av_frame_get_buffer(mFrame, 0);
    return status >= 0 ? C2_OK : avStatus(status);
}

c2_status_t C2FFMPEGAudioEncodeComponent::appendCsd(C2FrameData& output) const {
    // Vorbis carries Xiph-laced headers. MS ADPCM supplies its own WAV
    // extra data; IMA WAV needs only the little-endian samples per block.
    uint8_t imaHeader[2];
    const uint8_t* header = mContext->extradata;
    int size = mContext->extradata_size;
    if (mCodecId == AV_CODEC_ID_ADPCM_IMA_WAV) {
        AV_WL16(imaHeader, mContext->frame_size);
        header = imaHeader;
        size = sizeof(imaHeader);
    }
    if (!header || size <= 0 || size > kMaxPacketBytes) return C2_CORRUPTED;
    auto data = C2StreamInitDataInfo::output::AllocUnique(size, 0u);
    if (!data) return C2_NO_MEMORY;
    memcpy(data->m.value, header, size);
    output.configUpdate.push_back(std::move(data));
    return C2_OK;
}

c2_status_t C2FFMPEGAudioEncodeComponent::receivePackets(
        bool eos, const std::shared_ptr<C2BlockPool>& pool, std::vector<Output>& output) {
    while (true) {
        const int status = avcodec_receive_packet(mContext, mPacket);
        if (status == AVERROR_EOF || (status == AVERROR(EAGAIN) && !eos)) return C2_OK;
        if (status < 0) return avStatus(status);
        const int bytes = mPacket->size;
        if (bytes <= 0 || bytes > kMaxPacketBytes || mPacket->pts == AV_NOPTS_VALUE)
            return C2_CORRUPTED;
        std::shared_ptr<C2LinearBlock> block;
        c2_status_t error = pool->fetchLinearBlock(bytes,
                {C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE}, &block);
        if (error != C2_OK) return error;
        C2WriteView view = block->map().get();
        if (view.error() != C2_OK || view.capacity() < static_cast<size_t>(bytes))
            return C2_CORRUPTED;
        memcpy(view.data(), mPacket->data, bytes);
        const int64_t offset = av_rescale_q(mPacket->pts, mContext->time_base, AV_TIME_BASE_Q);
        int64_t timestamp;
        if (__builtin_add_overflow(mAnchor, offset, &timestamp)) return C2_BAD_VALUE;
        output.push_back({createLinearBuffer(block, 0, bytes), timestamp});
        av_packet_unref(mPacket);
    }
}

c2_status_t C2FFMPEGAudioEncodeComponent::sendFrame(
        const std::shared_ptr<C2BlockPool>& pool, std::vector<Output>& output) {
    const size_t channels = mContext->ch_layout.nb_channels;
    const size_t samples = mFilled / channels;
    mFrame->nb_samples = mContext->frame_size;
    int status = av_frame_make_writable(mFrame);
    if (status < 0) return avStatus(status);
    mFrame->nb_samples = samples;
    mFrame->pts = mSubmittedSamples;

    switch (mContext->sample_fmt) {
    case AV_SAMPLE_FMT_FLTP:
        for (size_t ch = 0; ch < channels; ++ch) {
            auto* plane = reinterpret_cast<float*>(mFrame->data[ch]);
            for (size_t i = 0; i < samples; ++i) plane[i] = mPcm[i * channels + ch] / 32768.0f;
        }
        break;
    case AV_SAMPLE_FMT_S16P:
        for (size_t ch = 0; ch < channels; ++ch) {
            auto* plane = reinterpret_cast<int16_t*>(mFrame->data[ch]);
            for (size_t i = 0; i < samples; ++i) plane[i] = mPcm[i * channels + ch];
        }
        break;
    case AV_SAMPLE_FMT_S16:
        memcpy(mFrame->data[0], mPcm.data(), mFilled * sizeof(int16_t));
        break;
    default:
        return C2_CORRUPTED;
    }
    status = avcodec_send_frame(mContext, mFrame);
    if (status < 0) return avStatus(status);
    mSubmittedSamples += samples;
    mFilled = 0;
    return receivePackets(false, pool, output);
}

c2_status_t C2FFMPEGAudioEncodeComponent::encodePcm(
        const uint8_t* data, size_t bytes, bool eos,
        const std::shared_ptr<C2BlockPool>& pool, std::vector<Output>& output) {
    const size_t stride = mContext->ch_layout.nb_channels * sizeof(int16_t);
    if (bytes > kMaxInputBytes || bytes % stride) return C2_BAD_VALUE;
    for (size_t remaining = bytes / sizeof(int16_t); remaining;) {
        const size_t samples = std::min(remaining, mPcm.size() - mFilled);
        const size_t copied = samples * sizeof(int16_t);
        memcpy(mPcm.data() + mFilled, data, copied);
        mFilled += samples;
        data += copied;
        remaining -= samples;
        if (mFilled == mPcm.size()) {
            c2_status_t status = sendFrame(pool, output);
            if (status != C2_OK) return status;
        }
    }
    if (!eos) return C2_OK;
    if (mFilled) {
        c2_status_t status = sendFrame(pool, output);
        if (status != C2_OK) return status;
    }
    const int status = avcodec_send_frame(mContext, nullptr);
    return status < 0 ? avStatus(status) : receivePackets(true, pool, output);
}

void C2FFMPEGAudioEncodeComponent::process(
        const std::unique_ptr<C2Work>& work, const std::shared_ptr<C2BlockPool>& pool) {
    auto& result = work->worklets.front()->output;
    work->workletsProcessed = 1u;
    result.ordinal = work->input.ordinal;
    result.flags = static_cast<C2FrameData::flags_t>(0);
    result.buffers.clear();
    result.configUpdate.clear();
    if (mEos || mFailed) { work->result = C2_BAD_STATE; return; }
    if (!mContext) {
        work->result = openEncoder();
        if (work->result != C2_OK) {
            closeEncoder();
            mFailed = true;
            return;
        }
    } else {
        C2FFMPEGAudioEncodeInterface::Lock lock = mIntf->lock();
        if (mIntf->sampleRate() != static_cast<uint32_t>(mContext->sample_rate) ||
            mIntf->channels() != static_cast<uint32_t>(mContext->ch_layout.nb_channels) ||
            mIntf->quality() * FF_QP2LAMBDA != static_cast<uint32_t>(mContext->global_quality)) {
            work->result = C2_BAD_STATE;
            return;
        }
    }

    const bool eos = work->input.flags & C2FrameData::FLAG_END_OF_STREAM;
    std::vector<Output> packets;
    if (work->input.buffers.empty()) {
        work->result = encodePcm(nullptr, 0, eos, pool, packets);
    } else {
        if (work->input.buffers.size() != 1 || !work->input.buffers.front() ||
            work->input.buffers.front()->data().linearBlocks().size() != 1) {
            work->result = C2_BAD_VALUE;
            return;
        }
        C2ReadView view = work->input.buffers.front()->data().linearBlocks().front().map().get();
        if (view.error() != C2_OK) { work->result = view.error(); return; }
        if (!mStarted && view.capacity()) {
            mAnchor = work->input.ordinal.timestamp.peekll();
            mStarted = true;
        }
        work->result = encodePcm(view.data(), view.capacity(), eos, pool, packets);
    }
    if (work->result == C2_OK && !mCsdSent) {
        work->result = appendCsd(result);
        mCsdSent = work->result == C2_OK;
    }
    if (work->result != C2_OK) { mFailed = true; return; }

    for (size_t i = 0; i + 1 < packets.size(); ++i) {
        cloneAndSend(work->input.ordinal.frameIndex.peeku(), work,
                     [&result, &packets, i](const std::unique_ptr<C2Work>& clone) {
            auto& output = clone->worklets.front()->output;
            output.flags = C2FrameData::FLAG_INCOMPLETE;
            output.ordinal = clone->input.ordinal;
            output.ordinal.timestamp = packets[i].timestamp;
            output.buffers = {packets[i].buffer};
            if (i == 0) output.configUpdate = std::move(result.configUpdate);
            clone->workletsProcessed = 1u;
            clone->result = C2_OK;
        });
    }
    if (!packets.empty()) {
        result.ordinal.timestamp = packets.back().timestamp;
        result.buffers.push_back(packets.back().buffer);
    }
    if (eos) {
        result.flags = C2FrameData::FLAG_END_OF_STREAM;
        mEos = true;
    }
}

c2_status_t C2FFMPEGAudioEncodeComponent::drain(uint32_t mode,
        const std::shared_ptr<C2BlockPool>&) {
    // The MediaCodec EOS work supplies the output ordinal for delayed packets.
    return mode == NO_DRAIN ? C2_OK : C2_OMITTED;
}

} // namespace android

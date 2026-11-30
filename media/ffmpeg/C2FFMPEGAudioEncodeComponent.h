// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "C2FFMPEGCommon.h"

#include <SimpleC2Component.h>
#include <SimpleC2Interface.h>
#include <vector>

namespace android {

class C2FFMPEGAudioEncodeInterface final : public SimpleInterface<void>::BaseParams {
public:
    C2FFMPEGAudioEncodeInterface(const C2FFMPEGComponentInfo* info,
                                const std::shared_ptr<C2ReflectorHelper>& reflector);

    uint32_t sampleRate() const { return mSampleRate->value; }
    uint32_t channels() const { return mChannels->value; }
    uint32_t quality() const { return mQuality ? mQuality->value : 0; }

private:
    std::shared_ptr<C2StreamSampleRateInfo::input> mSampleRate;
    std::shared_ptr<C2StreamChannelCountInfo::input> mChannels;
    std::shared_ptr<C2StreamPcmEncodingInfo::input> mEncoding;
    std::shared_ptr<C2StreamMaxBufferSizeInfo::input> mMaxInputSize;
    std::shared_ptr<C2StreamBitrateModeTuning::output> mBitrateMode;
    std::shared_ptr<C2StreamQualityTuning::output> mQuality;
};

class C2FFMPEGAudioEncodeComponent final : public SimpleC2Component {
public:
    C2FFMPEGAudioEncodeComponent(const C2FFMPEGComponentInfo* info,
                               const std::shared_ptr<C2FFMPEGAudioEncodeInterface>& intf);
    ~C2FFMPEGAudioEncodeComponent() override;

protected:
    c2_status_t onInit() override;
    c2_status_t onStop() override;
    void onReset() override;
    void onRelease() override;
    c2_status_t onFlush_sm() override;
    void process(const std::unique_ptr<C2Work>& work,
                 const std::shared_ptr<C2BlockPool>& pool) override;
    c2_status_t drain(uint32_t mode, const std::shared_ptr<C2BlockPool>& pool) override;

private:
    struct Output {
        std::shared_ptr<C2Buffer> buffer;
        int64_t timestamp;
    };

    c2_status_t openEncoder();
    void closeEncoder();
    c2_status_t appendCsd(C2FrameData& output) const;
    c2_status_t encodePcm(const uint8_t* data, size_t bytes, bool eos,
                          const std::shared_ptr<C2BlockPool>& pool, std::vector<Output>& output);
    c2_status_t sendFrame(const std::shared_ptr<C2BlockPool>& pool, std::vector<Output>& output);
    c2_status_t receivePackets(bool eos, const std::shared_ptr<C2BlockPool>& pool,
                              std::vector<Output>& output);

    const AVCodecID mCodecId;
    const std::shared_ptr<C2FFMPEGAudioEncodeInterface> mIntf;
    AVCodecContext* mContext = nullptr;
    AVFrame* mFrame = nullptr;
    AVPacket* mPacket = nullptr;
    std::vector<int16_t> mPcm;
    size_t mFilled = 0;
    int64_t mAnchor = 0;
    int64_t mSubmittedSamples = 0;
    bool mStarted = false;
    bool mCsdSent = false;
    bool mEos = false;
    bool mFailed = false;
};

} // namespace android

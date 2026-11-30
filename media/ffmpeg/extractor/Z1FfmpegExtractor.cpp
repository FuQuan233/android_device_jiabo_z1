// SPDX-License-Identifier: Apache-2.0

#include <media/MediaExtractorPluginHelper.h>

extern "C" {
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
#include <libavutil/time.h>
}

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace android {
namespace {

constexpr int kIoSize = 32 * 1024;
constexpr int kMaxTracks = 16;
constexpr int kMaxExtraData = 64 * 1024;
constexpr int kMaxAudioPacket = 128 * 1024;
constexpr int kMaxApePacket = 2 * 1024 * 1024;
constexpr int kMaxVideoPacket = 4 * 1024 * 1024;
constexpr int kMaxVideoDimension = 1280;
constexpr int64_t kIoTimeoutUs = 5 * AV_TIME_BASE;

struct Container {
    const char* demuxer;
    const char* mime;
};

constexpr Container kAsf = {"asf", "video/x-ms-asf"};
constexpr Container kAvi = {"avi", "video/avi"};
constexpr Container kApe = {"ape", "audio/ape"};
constexpr Container kRm = {"rm", "application/vnd.rn-realmedia"};
constexpr Container kWav = {"wav", "audio/x-wav"};

bool isAdpcmWav(DataSourceHelper& source) {
    constexpr int64_t kMaxHeader = 64 * 1024;
    uint8_t chunk[8];
    for (int64_t offset = 12; offset <= kMaxHeader - 10;) {
        if (source.readAt(offset, chunk, sizeof(chunk)) != sizeof(chunk)) {
            return false;
        }
        const uint32_t size = AV_RL32(chunk + 4);
        if (!memcmp(chunk, "fmt ", 4)) {
            uint8_t tag[2];
            if (size < 16 || source.readAt(offset + 8, tag, sizeof(tag)) != sizeof(tag)) {
                return false;
            }
            const uint16_t format = AV_RL16(tag);
            return format == 0x0002 || format == 0x0011;
        }
        offset += 8 + static_cast<int64_t>(size) + (size & 1);
    }
    return false;
}

const Container* identify(CDataSource* cSource) {
    constexpr uint8_t kAsfGuid[] = {
        0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
        0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c,
    };
    DataSourceHelper source(cSource);
    uint8_t header[16];
    if (source.readAt(0, header, sizeof(header)) != sizeof(header)) {
        return nullptr;
    }
    if (!memcmp(header, kAsfGuid, sizeof(kAsfGuid))) return &kAsf;
    if (!memcmp(header, "MAC ", 4)) return &kApe;
    if (!memcmp(header, ".RMF", 4)) return &kRm;
    if (memcmp(header, "RIFF", 4)) return nullptr;
    if (!memcmp(header + 8, "AVI ", 4)) return &kAvi;
    if (!memcmp(header + 8, "WAVE", 4) && isAdpcmWav(source)) return &kWav;
    return nullptr;
}

struct Codec {
    const char* mime;
    bool privateAudio = false;
};

// Keep this list in sync with the installed Z1 and Android software decoders.
Codec codecFor(AVCodecID id) {
    switch (id) {
        case AV_CODEC_ID_WMAV1: return {"audio/x-ms-wma1", true};
        case AV_CODEC_ID_WMAV2: return {"audio/x-ms-wma", true};
        case AV_CODEC_ID_WMAPRO: return {"audio/x-ms-wmapro", true};
        case AV_CODEC_ID_WMALOSSLESS: return {"audio/x-ms-wmalossless", true};
        case AV_CODEC_ID_WMV1: return {"video/x-ms-wmv1"};
        case AV_CODEC_ID_WMV2: return {"video/x-ms-wmv2"};
        case AV_CODEC_ID_WMV3: return {"video/x-ms-wmv"};
        case AV_CODEC_ID_VC1: return {"video/vc1"};
        case AV_CODEC_ID_APE: return {"audio/ape", true};
        case AV_CODEC_ID_MJPEG: return {"video/x-motion-jpeg"};
        case AV_CODEC_ID_MSMPEG4V3: return {"video/divx3"};
        case AV_CODEC_ID_MPEG4: return {"video/mp4v-es"};
        case AV_CODEC_ID_ADPCM_MS: return {"audio/x-adpcm-ms", true};
        case AV_CODEC_ID_ADPCM_IMA_WAV: return {"audio/x-adpcm-dvi-ima", true};
        case AV_CODEC_ID_RV30: return {"video/rv30"};
        case AV_CODEC_ID_RV40: return {"video/rv40"};
        case AV_CODEC_ID_COOK: return {"audio/vnd.rn-realaudio", true};
        case AV_CODEC_ID_GSM_MS: return {"audio/x-gsm-ms", true};
        case AV_CODEC_ID_MP3: return {"audio/mpeg"};
        case AV_CODEC_ID_AAC: return {"audio/mp4a-latm"};
        case AV_CODEC_ID_PCM_S16LE: return {"audio/raw"};
        default: return {nullptr};
    }
}

class Demuxer {
public:
    explicit Demuxer(CDataSource* source) : mSource(source) {
        if (mSource.getSize(&mSize) != OK || mSize < 0) mSize = -1;
    }

    ~Demuxer() {
        avformat_close_input(&mContext);
        if (mIo) {
            av_freep(&mIo->buffer);
            avio_context_free(&mIo);
        }
    }

    Demuxer(const Demuxer&) = delete;
    Demuxer& operator=(const Demuxer&) = delete;

    bool open(const Container& container, bool analyze) {
        const AVInputFormat* input = av_find_input_format(container.demuxer);
        if (!input) return false;
        auto* buffer = static_cast<uint8_t*>(av_malloc(kIoSize));
        if (!buffer) return false;
        mIo = avio_alloc_context(buffer, kIoSize, 0, this, readAt, nullptr, seek);
        if (!mIo) {
            av_free(buffer);
            return false;
        }
        mIo->seekable = mSize >= 0 ? AVIO_SEEKABLE_NORMAL : 0;

        mContext = avformat_alloc_context();
        if (!mContext) return false;
        mContext->pb = mIo;
        mContext->flags |= AVFMT_FLAG_CUSTOM_IO;
        mContext->io_open = [](AVFormatContext*, AVIOContext**, const char*, int,
                              AVDictionary**) { return AVERROR(EACCES); };
        mContext->interrupt_callback = {interrupted, this};
        mContext->max_streams = kMaxTracks;
        mContext->max_index_size = 1024 * 1024;
        mContext->probesize = 2 * 1024 * 1024;
        mContext->max_probe_packets = 100;
        mContext->max_analyze_duration = 2 * AV_TIME_BASE;
        setDeadline();
        if (avformat_open_input(&mContext, nullptr, input, nullptr) < 0) return false;
        if (analyze && avformat_find_stream_info(mContext, nullptr) < 0) return false;
        return true;
    }

    AVFormatContext* get() const { return mContext; }
    bool seekable() const { return mSize >= 0; }
    void setDeadline() { mDeadline = av_gettime_relative() + kIoTimeoutUs; }

private:
    static int interrupted(void* opaque) {
        const auto& self = *static_cast<Demuxer*>(opaque);
        return av_gettime_relative() >= self.mDeadline;
    }

    static int readAt(void* opaque, uint8_t* data, int size) {
        auto& self = *static_cast<Demuxer*>(opaque);
        if (interrupted(opaque)) return AVERROR_EXIT;
        if (size <= 0 || self.mPosition > INT64_MAX - size) return AVERROR(EINVAL);
        const ssize_t count = self.mSource.readAt(self.mPosition, data, size);
        if (count < 0 || count > size) return AVERROR(EIO);
        if (!count) return AVERROR_EOF;
        self.mPosition += count;
        return static_cast<int>(count);
    }

    static int64_t seek(void* opaque, int64_t offset, int whence) {
        auto& self = *static_cast<Demuxer*>(opaque);
        whence &= ~AVSEEK_FORCE;
        if (whence == AVSEEK_SIZE) return self.mSize >= 0 ? self.mSize : AVERROR(ENOSYS);
        int64_t base = 0;
        switch (whence) {
            case SEEK_SET: break;
            case SEEK_CUR: base = self.mPosition; break;
            case SEEK_END:
                if (self.mSize < 0) return AVERROR(ENOSYS);
                base = self.mSize;
                break;
            default: return AVERROR(EINVAL);
        }
        int64_t position;
        if (__builtin_add_overflow(base, offset, &position) || position < 0) {
            return AVERROR(EINVAL);
        }
        self.mPosition = position;
        return position;
    }

    DataSourceHelper mSource;
    int64_t mSize = -1;
    int64_t mPosition = 0;
    int64_t mDeadline = 0;
    AVIOContext* mIo = nullptr;
    AVFormatContext* mContext = nullptr;
};

struct FormatDeleter {
    void operator()(AMediaFormat* format) const { AMediaFormat_delete(format); }
};
using MediaFormat = std::unique_ptr<AMediaFormat, FormatDeleter>;

int64_t toMicroseconds(int64_t value, AVRational timeBase) {
    return av_rescale_q(value, timeBase, AV_TIME_BASE_Q);
}

MediaFormat makeTrackFormat(const AVStream& stream, int64_t containerDuration) {
    const AVCodecParameters& params = *stream.codecpar;
    const Codec codec = codecFor(params.codec_id);
    const int extraSize = params.extradata_size;
    if (!codec.mime || (stream.disposition & AV_DISPOSITION_ATTACHED_PIC) ||
        stream.time_base.num <= 0 || stream.time_base.den <= 0 ||
        extraSize < 0 || extraSize > kMaxExtraData || (extraSize && !params.extradata)) {
        return {};
    }
    MediaFormat format(AMediaFormat_new());
    if (!format) return {};

    int maxPacket = kMaxAudioPacket;
    if (params.codec_type == AVMEDIA_TYPE_VIDEO) {
        if (params.width <= 0 || params.width > kMaxVideoDimension ||
            params.height <= 0 || params.height > kMaxVideoDimension) {
            return {};
        }
        maxPacket = kMaxVideoPacket;
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_WIDTH, params.width);
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_HEIGHT, params.height);
    } else if (params.codec_type == AVMEDIA_TYPE_AUDIO) {
        if (params.sample_rate <= 0 || params.sample_rate > 192000 ||
            params.ch_layout.nb_channels <= 0 || params.ch_layout.nb_channels > 8 ||
            (params.codec_id == AV_CODEC_ID_AAC && !extraSize)) {
            return {};
        }
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_SAMPLE_RATE, params.sample_rate);
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_CHANNEL_COUNT,
                              params.ch_layout.nb_channels);
        if (params.codec_id == AV_CODEC_ID_PCM_S16LE) {
            AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_PCM_ENCODING, 2);
        } else if (params.codec_id == AV_CODEC_ID_APE) {
            maxPacket = kMaxApePacket;
        }
    } else {
        return {};
    }

    const int64_t duration = stream.duration > 0 ? toMicroseconds(stream.duration, stream.time_base)
                                                  : containerDuration;
    if (duration > 0) AMediaFormat_setInt64(format.get(), AMEDIAFORMAT_KEY_DURATION, duration);
    if (params.bit_rate > 0 && params.bit_rate <= INT32_MAX) {
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_BIT_RATE, params.bit_rate);
    }
    AMediaFormat_setString(format.get(), AMEDIAFORMAT_KEY_MIME, codec.mime);
    AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, maxPacket);

    if (codec.privateAudio) {
        // The paired Codec2 decoder needs fields which standard audio CSD omits.
        constexpr size_t kHeaderSize = 24;
        std::vector<uint8_t> data(kHeaderSize + extraSize);
        AV_WL32(data.data(), 0x4641315a);  // Z1AF
        AV_WL32(data.data() + 4, 1);
        AV_WL32(data.data() + 8, std::max(0, params.block_align));
        AV_WL32(data.data() + 12, std::clamp<int64_t>(params.bit_rate, 0, UINT32_MAX));
        AV_WL32(data.data() + 16, std::max(0, params.bits_per_coded_sample));
        AV_WL32(data.data() + 20, extraSize);
        if (extraSize) memcpy(data.data() + kHeaderSize, params.extradata, extraSize);
        AMediaFormat_setBuffer(format.get(), "csd-0", data.data(), data.size());
    } else if (extraSize) {
        AMediaFormat_setBuffer(format.get(), "csd-0", params.extradata, extraSize);
    }
    return format;
}

struct PacketDeleter {
    void operator()(AVPacket* packet) const { av_packet_free(&packet); }
};
using Packet = std::unique_ptr<AVPacket, PacketDeleter>;

class Track final : public MediaTrackHelper {
public:
    Track(CDataSource* source, const Container& container, unsigned int index,
          int64_t startTimeUs, MediaFormat format)
        : mSource(source), mContainer(container), mIndex(index), mStartUs(startTimeUs),
          mFormat(std::move(format)) {}

    media_status_t start() override {
        if (mDemuxer) return AMEDIA_ERROR_INVALID_OPERATION;
        auto demuxer = std::make_unique<Demuxer>(mSource);
        if (!demuxer->open(mContainer, false) || mIndex >= demuxer->get()->nb_streams) {
            return AMEDIA_ERROR_MALFORMED;
        }
        Packet packet(av_packet_alloc());
        if (!packet || !AMediaFormat_getInt32(mFormat.get(), AMEDIAFORMAT_KEY_MAX_INPUT_SIZE,
                                             &mMaxPacket) ||
            !mBufferGroup->init(1, kIoSize, 4)) {
            return AMEDIA_ERROR_IO;
        }
        mDemuxer = std::move(demuxer);
        mPacket = std::move(packet);
        mNextUs = 0;
        mTargetUs = -1;
        return AMEDIA_OK;
    }

    media_status_t stop() override {
        mPacket.reset();
        mDemuxer.reset();
        return AMEDIA_OK;
    }

    media_status_t getFormat(AMediaFormat* format) override {
        return AMediaFormat_copy(format, mFormat.get());
    }

    media_status_t read(MediaBufferHelper** out, const ReadOptions* options) override {
        *out = nullptr;
        if (!mDemuxer) return AMEDIA_ERROR_INVALID_OPERATION;
        mDemuxer->setDeadline();
        int64_t seekUs;
        ReadOptions::SeekMode mode;
        if (options && options->getSeekTo(&seekUs, &mode)) {
            const media_status_t result = seekTo(seekUs, mode);
            if (result != AMEDIA_OK) return result;
        }

        int skipped = 0;
        while (skipped++ < 4096) {
            const int error = av_read_frame(mDemuxer->get(), mPacket.get());
            if (error < 0) {
                if (error == AVERROR_EOF) return AMEDIA_ERROR_END_OF_STREAM;
                if (error == AVERROR_INVALIDDATA) return AMEDIA_ERROR_MALFORMED;
                return AMEDIA_ERROR_IO;
            }
            if (mPacket->stream_index == static_cast<int>(mIndex) && mPacket->size > 0) break;
            av_packet_unref(mPacket.get());
        }
        if (!mPacket->data || mPacket->size > mMaxPacket) {
            av_packet_unref(mPacket.get());
            return AMEDIA_ERROR_MALFORMED;
        }

        MediaBufferHelper* buffer;
        const media_status_t result = mBufferGroup->acquire_buffer(&buffer, false, mPacket->size);
        if (result != AMEDIA_OK || !buffer) {
            av_packet_unref(mPacket.get());
            return result != AMEDIA_OK ? result : AMEDIA_ERROR_IO;
        }

        memcpy(buffer->data(), mPacket->data, mPacket->size);
        buffer->set_range(0, mPacket->size);
        AMediaFormat* meta = buffer->meta_data();
        AMediaFormat_clear(meta);

        const AVStream& stream = *mDemuxer->get()->streams[mIndex];
        const int64_t pts = mPacket->pts != AV_NOPTS_VALUE ? mPacket->pts : mPacket->dts;
        int64_t timeUs = mNextUs;
        if (pts != AV_NOPTS_VALUE &&
            __builtin_sub_overflow(toMicroseconds(pts, stream.time_base), mStartUs, &timeUs)) {
            timeUs = mNextUs;
        }
        timeUs = std::max<int64_t>(0, timeUs);
        const int64_t duration = toMicroseconds(mPacket->duration, stream.time_base);
        mNextUs = timeUs + std::clamp<int64_t>(duration, 0, INT64_MAX - timeUs);
        AMediaFormat_setInt64(meta, AMEDIAFORMAT_KEY_TIME_US, timeUs);
        if (mPacket->flags & AV_PKT_FLAG_KEY) {
            AMediaFormat_setInt32(meta, AMEDIAFORMAT_KEY_IS_SYNC_FRAME, 1);
        }
        if (mTargetUs >= 0) {
            AMediaFormat_setInt64(meta, AMEDIAFORMAT_KEY_TARGET_TIME, mTargetUs);
            mTargetUs = -1;
        }
        av_packet_unref(mPacket.get());
        *out = buffer;
        return AMEDIA_OK;
    }

private:
    media_status_t seekTo(int64_t seekUs, ReadOptions::SeekMode mode) {
        if (!mDemuxer->seekable() || mode == ReadOptions::SEEK_FRAME_INDEX) {
            return AMEDIA_ERROR_UNSUPPORTED;
        }
        seekUs = std::max<int64_t>(0, seekUs);
        int64_t target;
        if (__builtin_add_overflow(seekUs, mStartUs, &target)) {
            return AMEDIA_ERROR_INVALID_PARAMETER;
        }
        const int64_t min = mode == ReadOptions::SEEK_NEXT_SYNC ? target : INT64_MIN;
        const int64_t max = mode == ReadOptions::SEEK_PREVIOUS_SYNC ||
                            mode == ReadOptions::SEEK_CLOSEST ? target : INT64_MAX;
        if (avformat_seek_file(mDemuxer->get(), -1, min, target, max, 0) < 0) {
            return AMEDIA_ERROR_IO;
        }
        mNextUs = seekUs;
        mTargetUs = mode == ReadOptions::SEEK_CLOSEST ? seekUs : -1;
        return AMEDIA_OK;
    }

    CDataSource* mSource;
    const Container& mContainer;
    unsigned int mIndex;
    int64_t mStartUs;
    MediaFormat mFormat;
    std::unique_ptr<Demuxer> mDemuxer;
    Packet mPacket;
    int64_t mNextUs = 0;
    int64_t mTargetUs = -1;
    int32_t mMaxPacket = 0;
};

class Extractor final : public MediaExtractorPluginHelper {
public:
    Extractor(CDataSource* source, const Container& container)
        : mSource(source), mContainer(container) {
        Demuxer demuxer(source);
        if (!demuxer.open(container, true)) return;
        const AVFormatContext& input = *demuxer.get();
        mStartUs = input.start_time == AV_NOPTS_VALUE ? 0 : input.start_time;
        mDurationUs = input.duration;
        mSeekable = demuxer.seekable();

        for (unsigned int i = 0; i < input.nb_streams; ++i) {
            MediaFormat format = makeTrackFormat(*input.streams[i], mDurationUs);
            if (format) mTracks.push_back({i, std::move(format)});
        }
    }

    const char* name() override { return "Z1 Legacy Media Extractor"; }
    size_t countTracks() override { return mTracks.size(); }
    uint32_t flags() const override {
        return mSeekable ? MediaExtractorPluginHelper::flags() : CAN_PAUSE;
    }

    media_status_t getTrackMetaData(AMediaFormat* format, size_t index,
                                    uint32_t /*flags*/) override {
        if (index >= mTracks.size()) return AMEDIA_ERROR_INVALID_PARAMETER;
        return AMediaFormat_copy(format, mTracks[index].format.get());
    }

    MediaTrackHelper* getTrack(size_t index) override {
        if (index >= mTracks.size()) return nullptr;
        MediaFormat format(AMediaFormat_new());
        if (!format || getTrackMetaData(format.get(), index, 0) != AMEDIA_OK) return nullptr;
        return new Track(mSource, mContainer, mTracks[index].index, mStartUs, std::move(format));
    }

    media_status_t getMetaData(AMediaFormat* format) override {
        AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mContainer.mime);
        if (mDurationUs > 0) AMediaFormat_setInt64(format, AMEDIAFORMAT_KEY_DURATION, mDurationUs);
        return AMEDIA_OK;
    }

private:
    struct TrackFormat {
        unsigned int index;
        MediaFormat format;
    };

    CDataSource* mSource;
    const Container& mContainer;
    int64_t mStartUs = 0;
    int64_t mDurationUs = 0;
    bool mSeekable = false;
    std::vector<TrackFormat> mTracks;
};

CMediaExtractor* create(CDataSource* source, void* meta) {
    const auto& container = *static_cast<const Container*>(meta);
    auto extractor = std::make_unique<Extractor>(source, container);
    return extractor->countTracks() ? wrap(extractor.release()) : nullptr;
}

CreatorFunc sniff(CDataSource* source, float* confidence, void** meta, FreeMetaFunc* freeMeta) {
    const Container* container = identify(source);
    if (!container) return nullptr;
    *confidence = 0.5f;
    *meta = const_cast<Container*>(container);
    *freeMeta = nullptr;
    return create;
}

const char* kExtensions[] = {
    "avi", "divx", "asf", "wmv", "wma", "ape", "rm", "rmvb", "wav", nullptr,
};

}  // namespace

extern "C" __attribute__((visibility("default"))) ExtractorDef GETEXTRACTORDEF() {
    return {EXTRACTORDEF_VERSION, UUID("3431787f-3d37-43a8-81c6-33fa53dd7568"), 1,
            "Z1 Legacy Media Extractor", {.v3 = {sniff, kExtensions}}};
}

}  // namespace android

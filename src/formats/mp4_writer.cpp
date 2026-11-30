#include "formats/mp4_writer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#elif defined(__ANDROID__)
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_log.h>
#include <dlfcn.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>

#include <cstring>

#include "base/file.h"
#elif defined(__APPLE__) && TARGET_OS_OSX
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_log.h>
#endif

namespace gt3r {

void rgba_to_nv12(u32 width, u32 height, const u32* rgba, u8* nv12) {
    // BT.709 in 8.8 fixed point, limited range: Y = 16 + .1826 R + .6142 G + .0620 B,
    // Cb = 128 - .1006 R - .3386 G + .4392 B (each row's sum 0 in
    // fixed point, so greys have no colour), Cr = 128 + .4392 R - .3989 G - .0403 B.
    auto r_of = [](u32 c) { return int(c & 0xFF); };
    auto g_of = [](u32 c) { return int((c >> 8) & 0xFF); };
    auto b_of = [](u32 c) { return int((c >> 16) & 0xFF); };
    u8* y_plane = nv12;
    u8* uv = nv12 + size_t(width) * height;
    for (u32 y = 0; y < height; ++y) {
        const u32* row = rgba + size_t(y) * width;
        u8* out = y_plane + size_t(y) * width;
        for (u32 x = 0; x < width; ++x) {
            const u32 c = row[x];
            out[x] = u8((47 * r_of(c) + 157 * g_of(c) + 16 * b_of(c) + 128 + (16 << 8)) >> 8);
        }
    }
    for (u32 y = 0; y < height; y += 2) {
        const u32* r0 = rgba + size_t(y) * width;
        const u32* r1 = rgba + size_t(std::min(y + 1, height - 1)) * width;
        u8* out = uv + size_t(y / 2) * width;
        for (u32 x = 0; x < width; x += 2) {
            const u32 x1 = std::min(x + 1, width - 1);
            const u32 p[4] = {r0[x], r0[x1], r1[x], r1[x1]};
            int r = 0, g = 0, b = 0;
            for (u32 c : p) r += r_of(c), g += g_of(c), b += b_of(c);
            // (the sums are 4x: the 8.8 coefficients' shift is 10)
            const int cb = (-26 * r - 86 * g + 112 * b + 512) >> 10;
            const int cr = (112 * r - 102 * g - 10 * b + 512) >> 10;
            out[x] = u8(std::clamp(128 + cb, 16, 240));
            out[x + 1] = u8(std::clamp(128 + cr, 16, 240));
        }
    }
}

u32 mp4_bitrate(u32 width, u32 height, double fps) {
    const double bits = 0.25 * double(width) * double(height) * std::max(1.0, fps);
    return u32(std::clamp(bits, 4e6, 150e6));
}

#if defined(_WIN32)

namespace {

template <class T>
void release(T*& p) {
    if (p) p->Release(), p = nullptr;
}

std::string hr_text(const char* what, HRESULT hr) {
    char b[96];
    std::snprintf(b, sizeof b, "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    return b;
}

std::wstring wide(const std::string& s) {
    std::string p = s;
    std::replace(p.begin(), p.end(), '/', '\\');
    const int n = MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(std::max(n, 1)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w.data(), n);
    w.resize(w.size() - 1); // (the terminator)
    return w;
}

// The video type both ends share: its size, rate, shape and colour.
HRESULT video_type(IMFMediaType* t, const GUID& subtype, u32 w, u32 h, double fps) {
    HRESULT hr = t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = t->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    const bool whole = std::fabs(fps - std::round(fps)) < 1e-6;
    if (SUCCEEDED(hr))
        hr = MFSetAttributeRatio(t, MF_MT_FRAME_RATE, whole ? UINT32(std::lround(fps)) : UINT32(std::llround(fps * 1000)),
                                 whole ? 1 : 1000);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    return hr;
}

// AAC at kAudioRate, 16-bit stereo in; the encoder's out (`aac`) or the PCM in.
HRESULT audio_type(IMFMediaType* t, bool aac) {
    HRESULT hr = t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = t->SetGUID(MF_MT_SUBTYPE, aac ? MFAudioFormat_AAC : MFAudioFormat_PCM);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, Mp4Writer::kAudioRate);
    if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    if (aac) {
        if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, Mp4Writer::kAudioBitrate / 8);
    } else {
        if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, Mp4Writer::kAudioRate * 4);
    }
    return hr;
}

} // namespace

struct Mp4Writer::Encoder {
    bool com = false, mf = false;
    IMFSinkWriter* writer = nullptr;
    DWORD stream = 0, audio_stream = 0;
    bool audio = false;
    u32 w = 0, h = 0;
    double fps = 60;

    bool open(const std::string& path, u32 width, u32 height, double rate, u32 bitrate, bool with_audio, std::string& err) {
        w = width, h = height, fps = rate, audio = with_audio;
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        com = SUCCEEDED(hr);
        hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(hr)) return err = hr_text("MFStartup", hr), false;
        mf = true;
        IMFAttributes* attrs = nullptr;
        IMFMediaType *out = nullptr, *in = nullptr, *aout = nullptr, *ain = nullptr;
        hr = MFCreateAttributes(&attrs, 3);
        if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        if (SUCCEEDED(hr)) hr = attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        const char* step = "MFCreateAttributes";
        if (SUCCEEDED(hr)) {
            step = "MFCreateSinkWriterFromURL";
            hr = MFCreateSinkWriterFromURL(wide(path).c_str(), nullptr, attrs, &writer);
        }
        if (SUCCEEDED(hr)) {
            step = "the H.264 type";
            hr = MFCreateMediaType(&out);
            if (SUCCEEDED(hr)) hr = video_type(out, MFVideoFormat_H264, w, h, fps);
            if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
            if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_MPEG2_PROFILE, 100); // eAVEncH264VProfile_High
        }
        if (SUCCEEDED(hr)) step = "AddStream", hr = writer->AddStream(out, &stream);
        if (SUCCEEDED(hr)) {
            step = "the NV12 type";
            hr = MFCreateMediaType(&in);
            if (SUCCEEDED(hr)) hr = video_type(in, MFVideoFormat_NV12, w, h, fps);
            if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_DEFAULT_STRIDE, w);
        }
        if (SUCCEEDED(hr)) step = "SetInputMediaType", hr = writer->SetInputMediaType(stream, in, nullptr);
        if (SUCCEEDED(hr) && audio) {
            step = "the AAC stream";
            hr = MFCreateMediaType(&aout);
            if (SUCCEEDED(hr)) hr = audio_type(aout, true);
            if (SUCCEEDED(hr)) hr = writer->AddStream(aout, &audio_stream);
            if (SUCCEEDED(hr)) hr = MFCreateMediaType(&ain);
            if (SUCCEEDED(hr)) hr = audio_type(ain, false);
            if (SUCCEEDED(hr)) step = "the PCM input", hr = writer->SetInputMediaType(audio_stream, ain, nullptr);
        }
        if (SUCCEEDED(hr)) step = "BeginWriting", hr = writer->BeginWriting();
        release(attrs), release(out), release(in), release(aout), release(ain);
        if (FAILED(hr)) {
            err = hr_text(step, hr);
            release(writer);
            return false;
        }
        return true;
    }

    std::string write_sample(DWORD to, const u8* data, size_t size, LONGLONG t0, LONGLONG t1) {
        IMFMediaBuffer* buf = nullptr;
        IMFSample* sample = nullptr;
        HRESULT hr = MFCreateMemoryBuffer(DWORD(size), &buf);
        BYTE* p = nullptr;
        if (SUCCEEDED(hr)) hr = buf->Lock(&p, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            std::copy(data, data + size, p);
            buf->Unlock();
            hr = buf->SetCurrentLength(DWORD(size));
        }
        if (SUCCEEDED(hr)) hr = MFCreateSample(&sample);
        if (SUCCEEDED(hr)) hr = sample->AddBuffer(buf);
        if (SUCCEEDED(hr)) hr = sample->SetSampleTime(t0);
        if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(t1 - t0);
        if (SUCCEEDED(hr)) hr = writer->WriteSample(to, sample);
        release(sample), release(buf);
        return SUCCEEDED(hr) ? std::string() : hr_text("WriteSample", hr);
    }

    // The times in 100 ns units, each from the frame's number (no drift at 1/60 s).
    std::string write(const std::vector<u8>& nv12, u32 index) {
        const LONGLONG t0 = std::llround(double(index) * 1e7 / fps), t1 = std::llround(double(index + 1) * 1e7 / fps);
        return write_sample(stream, nv12.data(), nv12.size(), t0, t1);
    }

    std::string write_audio(const std::vector<s16>& pcm, u64 first) {
        if (!audio || pcm.empty()) return {};
        const u64 n = pcm.size() / 2;
        const LONGLONG t0 = LONGLONG(first * 10'000'000ull / kAudioRate), t1 = LONGLONG((first + n) * 10'000'000ull / kAudioRate);
        return write_sample(audio_stream, reinterpret_cast<const u8*>(pcm.data()), pcm.size() * sizeof(s16), t0, t1);
    }

    std::string close() {
        std::string err;
        if (writer) {
            const HRESULT hr = writer->Finalize();
            if (FAILED(hr)) err = hr_text("Finalize", hr);
        }
        release(writer);
        if (mf) MFShutdown(), mf = false;
        if (com) CoUninitialize(), com = false;
        return err;
    }
};

bool Mp4Writer::available() { return true; }

#elif defined(__ANDROID__)

// Android: the NDK's MediaCodec (the phone's own H.264 encoder, or HEVC where H.264 will not take
// the size, as 4K on some phones) fed NV12 byte buffers, AAC for the sound, and MediaMuxer writing
// the .mp4 to a file descriptor: a path's own, or a picked document folder's (SDL opens content://
// URIs read-write). The muxer starts once every track's format is known (each encoder says so with
// its first output); what comes out before that waits.
struct Mp4Writer::Encoder {
    SDL_IOStream* io = nullptr;
    AMediaCodec* codec = nullptr;  // video
    AMediaCodec* acodec = nullptr; // audio
    AMediaMuxer* muxer = nullptr;
    ssize_t track = -1, atrack = -1;
    bool muxing = false, audio = false;
    bool video_eos = false, audio_eos = false;
    u32 w = 0, h = 0;
    double fps = 60;
    int32_t stride = 0, slice = 0; // the encoder's input layout (API 28 tells it; else tight)
    struct Held {
        bool audio;
        std::vector<u8> data;
        AMediaCodecBufferInfo info;
    };
    std::vector<Held> held; // output before the muxer started

    static constexpr int64_t kWaitUs = 10'000;
    static constexpr int32_t kNv12 = 21; // COLOR_FormatYUV420SemiPlanar

    bool configure(const char* mime, u32 bitrate) {
        codec = AMediaCodec_createEncoderByType(mime);
        if (!codec) return false;
        AMediaFormat* f = AMediaFormat_new();
        AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, mime);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, int32_t(w));
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, int32_t(h));
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, kNv12);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, int32_t(bitrate));
        AMediaFormat_setFloat(f, AMEDIAFORMAT_KEY_FRAME_RATE, float(fps));
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
        AMediaFormat_setInt32(f, "bitrate-mode", 1);  // BITRATE_MODE_VBR
        AMediaFormat_setInt32(f, "color-standard", 1); // BT.709
        AMediaFormat_setInt32(f, "color-range", 2);    // limited
        AMediaFormat_setInt32(f, "color-transfer", 3); // SDR video
        const media_status_t st = AMediaCodec_configure(codec, f, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        AMediaFormat_delete(f);
        if (st != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK) {
            AMediaCodec_delete(codec);
            codec = nullptr;
            return false;
        }
        SDL_Log("Video export: %s encoder, %ux%u at %.0f Mbit/s", mime, w, h, double(bitrate) / 1e6);
        return true;
    }

    bool configure_audio() {
        acodec = AMediaCodec_createEncoderByType("audio/mp4a-latm");
        if (!acodec) return false;
        AMediaFormat* f = AMediaFormat_new();
        AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, int32_t(kAudioRate));
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, int32_t(kAudioBitrate));
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_AAC_PROFILE, 2); // AAC LC
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 64 * 1024);
        const media_status_t st = AMediaCodec_configure(acodec, f, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        AMediaFormat_delete(f);
        if (st != AMEDIA_OK || AMediaCodec_start(acodec) != AMEDIA_OK) {
            AMediaCodec_delete(acodec);
            acodec = nullptr;
            return false;
        }
        return true;
    }

    // The input layout, from AMediaCodec_getInputFormat (API 28: looked up, the app runs from 24).
    void input_layout() {
        stride = int32_t(w), slice = int32_t(h);
        using GetFormat = AMediaFormat* (*)(AMediaCodec*);
        auto get = reinterpret_cast<GetFormat>(dlsym(RTLD_DEFAULT, "AMediaCodec_getInputFormat"));
        if (!get) return;
        if (AMediaFormat* f = get(codec)) {
            int32_t v = 0;
            if (AMediaFormat_getInt32(f, "stride", &v) && v >= int32_t(w)) stride = v;
            if (AMediaFormat_getInt32(f, "slice-height", &v) && v >= int32_t(h)) slice = v;
            AMediaFormat_delete(f);
        }
    }

    bool open(const std::string& path, u32 width, u32 height, double rate, u32 bitrate, bool with_audio, std::string& err) {
        w = width, h = height, fps = rate;
        io = host_open_read_write(path);
        if (!io) return err = "the file could not be made", false;
        const int fd = int(SDL_GetNumberProperty(SDL_GetIOProperties(io), SDL_PROP_IOSTREAM_FILE_DESCRIPTOR_NUMBER, -1));
        if (fd < 0) return err = "no file descriptor", false;
        muxer = AMediaMuxer_new(fd, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
        if (!muxer) return err = "AMediaMuxer_new failed", false;
        bool video = false;
        for (const char* mime : {"video/avc", "video/hevc"}) {
            for (u32 b : {bitrate, bitrate / 2, bitrate / 4})
                if ((video = configure(mime, b))) break;
            if (video) break;
        }
        if (!video) return err = "no encoder takes this size", false;
        input_layout();
        if (with_audio) {
            audio = configure_audio();
            if (!audio) SDL_Log("Video export: no AAC encoder, the video has no sound");
        }
        return true;
    }

    void put(bool is_audio, const u8* data, const AMediaCodecBufferInfo& info) {
        if (muxing) {
            AMediaMuxer_writeSampleData(muxer, size_t(is_audio ? atrack : track), data, &info);
            return;
        }
        Held hd{is_audio, std::vector<u8>(data, data + info.size), info};
        hd.info.offset = 0;
        held.push_back(std::move(hd));
    }

    std::string start_muxer() {
        if (muxing || track < 0 || (audio && atrack < 0)) return {};
        if (AMediaMuxer_start(muxer) != AMEDIA_OK) return "the muxer would not start";
        muxing = true;
        for (const Held& hd : held) AMediaMuxer_writeSampleData(muxer, size_t(hd.audio ? atrack : track), hd.data.data(), &hd.info);
        held.clear();
        return {};
    }

    // Takes what an encoder has made; `until_eos`: to the end of its stream.
    std::string drain(AMediaCodec* c, bool is_audio, bool until_eos) {
        bool& eos = is_audio ? audio_eos : video_eos;
        for (int waits = 0; !eos;) {
            AMediaCodecBufferInfo info{};
            const ssize_t i = AMediaCodec_dequeueOutputBuffer(c, &info, until_eos ? kWaitUs * 10 : 0);
            if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                if (!until_eos) return {};
                if (++waits > 300) return "the encoder did not finish"; // (30 s)
                continue;
            }
            if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                AMediaFormat* f = AMediaCodec_getOutputFormat(c);
                (is_audio ? atrack : track) = AMediaMuxer_addTrack(muxer, f);
                AMediaFormat_delete(f);
                if ((is_audio ? atrack : track) < 0) return "the muxer would not take a track";
                if (std::string e = start_muxer(); !e.empty()) return e;
                continue;
            }
            if (i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue; // (nothing to do with the NDK's)
            if (i < 0) return "the encoder failed (" + std::to_string(i) + ")"; // (e.g. its codec taken back in the background)
            size_t size = 0;
            u8* data = AMediaCodec_getOutputBuffer(c, size_t(i), &size);
            const bool config = info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
            if (data && info.size > 0 && !config) {
                AMediaCodecBufferInfo out = info;
                out.offset = 0;
                put(is_audio, data + info.offset, out);
            }
            AMediaCodec_releaseOutputBuffer(c, size_t(i), false);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) eos = true;
        }
        return {};
    }

    std::string drain_all(bool until_eos) {
        std::string e = drain(codec, false, until_eos);
        if (e.empty() && audio) e = drain(acodec, true, until_eos);
        return e;
    }

    // An input buffer of `c`, taking the encoders' output while it waits for one.
    ssize_t input(AMediaCodec* c, std::string& err) {
        for (int tries = 0; tries < 1000; ++tries) {
            const ssize_t i = AMediaCodec_dequeueInputBuffer(c, kWaitUs);
            if (i >= 0) return i;
            if (i != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                err = "the encoder failed (" + std::to_string(i) + ")";
                return -1;
            }
            if (!(err = drain_all(false)).empty()) return -1;
        }
        err = "the encoder stopped taking input";
        return -1;
    }

    std::string write(const std::vector<u8>& nv12, u32 index) {
        std::string err;
        const ssize_t i = input(codec, err);
        if (i < 0) return err;
        size_t cap = 0;
        u8* buf = AMediaCodec_getInputBuffer(codec, size_t(i), &cap);
        const size_t need = size_t(stride) * size_t(slice) + size_t(stride) * (h / 2);
        if (!buf || cap < need) {
            // (a layout it did not report: tight, if that fits)
            stride = int32_t(w), slice = int32_t(h);
            if (!buf || cap < nv12.size()) return "the encoder's buffer is too small";
        }
        const u8* y = nv12.data();
        const u8* uv = nv12.data() + size_t(w) * h;
        for (u32 r = 0; r < h; ++r) std::memcpy(buf + size_t(r) * size_t(stride), y + size_t(r) * w, w);
        u8* out_uv = buf + size_t(stride) * size_t(slice);
        for (u32 r = 0; r < h / 2; ++r) std::memcpy(out_uv + size_t(r) * size_t(stride), uv + size_t(r) * w, w);
        const size_t used = size_t(stride) * size_t(slice) + size_t(stride) * (h / 2);
        const uint64_t us = uint64_t(std::llround(double(index) * 1e6 / fps));
        if (AMediaCodec_queueInputBuffer(codec, size_t(i), 0, used, us, 0) != AMEDIA_OK) return "queueInputBuffer failed";
        return drain_all(false);
    }

    std::string write_audio(const std::vector<s16>& pcm, u64 first) {
        if (!audio) return {};
        size_t at = 0; // (in samples, two a frame)
        while (at < pcm.size()) {
            std::string err;
            const ssize_t i = input(acodec, err);
            if (i < 0) return err;
            size_t cap = 0;
            u8* buf = AMediaCodec_getInputBuffer(acodec, size_t(i), &cap);
            if (!buf || cap < 4) return "the audio encoder's buffer is too small";
            const size_t n = std::min(pcm.size() - at, (cap / 4) * 2);
            std::memcpy(buf, pcm.data() + at, n * sizeof(s16));
            const uint64_t us = (first + at / 2) * 1'000'000ull / kAudioRate;
            if (AMediaCodec_queueInputBuffer(acodec, size_t(i), 0, n * sizeof(s16), us, 0) != AMEDIA_OK)
                return "queueInputBuffer (audio) failed";
            at += n;
        }
        return drain_all(false);
    }

    std::string end_of(AMediaCodec* c) {
        std::string err;
        const ssize_t i = input(c, err);
        if (i >= 0) AMediaCodec_queueInputBuffer(c, size_t(i), 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
        return err;
    }

    std::string close() {
        std::string err;
        if (codec) {
            err = end_of(codec);
            if (audio && acodec && err.empty()) err = end_of(acodec);
            if (err.empty()) err = drain(codec, false, true);
            if (err.empty() && audio && acodec) err = drain(acodec, true, true);
        }
        for (AMediaCodec** c : {&codec, &acodec})
            if (*c) AMediaCodec_stop(*c), AMediaCodec_delete(*c), *c = nullptr;
        if (muxer) {
            if (muxing && AMediaMuxer_stop(muxer) != AMEDIA_OK && err.empty()) err = "the muxer would not finish";
            AMediaMuxer_delete(muxer);
            muxer = nullptr;
        }
        if (io) SDL_CloseIO(io), io = nullptr;
        return err;
    }
};

bool Mp4Writer::available() { return true; }

#elif defined(__APPLE__) && TARGET_OS_OSX

// macOS: AVFoundation's AVAssetWriter (H.264 High through VideoToolbox, the GPU's own encoder where
// there is one; AAC for the sound) writing the .mp4, fed NV12 pixel buffers (rgba_to_nv12, BT.709
// limited range, tagged so) and 16-bit PCM sample buffers. Called through the Objective-C runtime
// from C++, as platform/mac_dialog.cpp is. Not real time: a buffer waits in its track's line until
// its input takes more. The video is written as it comes, not interleaved with the sound (which
// the writer keeps until the end: it is small), since interleaving holds about a second of frames
// back waiting for sound the export has not made yet.

extern "C" {
// AVFoundation's keys and values (NSString constants).
extern id const AVFileTypeMPEG4;
extern id const AVMediaTypeVideo;
extern id const AVMediaTypeAudio;
extern id const AVVideoCodecKey;
extern id const AVVideoCodecTypeH264;
extern id const AVVideoWidthKey;
extern id const AVVideoHeightKey;
extern id const AVVideoCompressionPropertiesKey;
extern id const AVVideoAverageBitRateKey;
extern id const AVVideoProfileLevelKey;
extern id const AVVideoProfileLevelH264HighAutoLevel;
extern id const AVVideoExpectedSourceFrameRateKey;
extern id const AVVideoMaxKeyFrameIntervalKey;
extern id const AVVideoColorPropertiesKey;
extern id const AVVideoColorPrimariesKey;
extern id const AVVideoColorPrimaries_ITU_R_709_2;
extern id const AVVideoTransferFunctionKey;
extern id const AVVideoTransferFunction_ITU_R_709_2;
extern id const AVVideoYCbCrMatrixKey;
extern id const AVVideoYCbCrMatrix_ITU_R_709_2;
extern id const AVAssetWriterInputMediaDataLocationBeforeMainMediaDataNotInterleaved;
extern id const AVFormatIDKey;
extern id const AVSampleRateKey;
extern id const AVNumberOfChannelsKey;
extern id const AVEncoderBitRateKey;
// The runtime's autorelease pools (the writer thread has none of its own).
void* objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void*);
}

namespace {

SEL sel(const char* name) { return sel_registerName(name); }
id cls(const char* name) { return reinterpret_cast<id>(objc_getClass(name)); }
template <class R = id, class... A>
R msg(id obj, const char* name, A... args) {
    return reinterpret_cast<R (*)(id, SEL, A...)>(objc_msgSend)(obj, sel(name), args...);
}
id ns_int(long long v) { return msg(cls("NSNumber"), "numberWithLongLong:", v); }
id ns_double(double v) { return msg(cls("NSNumber"), "numberWithDouble:", v); }
id ns_dict() { return msg(cls("NSMutableDictionary"), "dictionary"); }
void put(id dict, id key, id value) { msg<void>(dict, "setObject:forKey:", value, key); }

std::string ns_error_text(const char* what, id error) {
    std::string t = what;
    if (error) {
        const id d = msg(error, "localizedDescription");
        const char* c = d ? msg<const char*>(d, "UTF8String") : nullptr;
        if (c) t += std::string(": ") + c;
    }
    return t;
}

struct Pool {
    void* p = objc_autoreleasePoolPush();
    ~Pool() { objc_autoreleasePoolPop(p); }
};

constexpr long kWriterWriting = 1, kWriterFailed = 3; // AVAssetWriterStatusWriting / Failed

} // namespace

struct Mp4Writer::Encoder {
    id writer = nullptr, video = nullptr, adaptor = nullptr, sound = nullptr; // (retained)
    CMAudioFormatDescriptionRef pcm_format = nullptr;
    bool audio = false, session = false;
    u32 w = 0, h = 0;
    double fps = 60;
    static constexpr int32_t kTimescale = 90000; // the video's times (90 kHz)

    std::string writer_error(const char* what) const { return ns_error_text(what, writer ? msg(writer, "error") : nullptr); }

    bool open(const std::string& path, u32 width, u32 height, double rate, u32 bitrate, bool with_audio, std::string& err) {
        Pool pool;
        w = width, h = height, fps = rate, audio = with_audio;
        SDL_RemovePath(path.c_str()); // (AVAssetWriter will not replace a file)
        const id url = msg(cls("NSURL"), "fileURLWithPath:", msg(cls("NSString"), "stringWithUTF8String:", path.c_str()));
        id error = nullptr;
        writer = msg(msg(cls("AVAssetWriter"), "alloc"), "initWithURL:fileType:error:", url, AVFileTypeMPEG4, &error);
        if (!writer) return err = ns_error_text("AVAssetWriter", error), false;

        const id comp = ns_dict();
        put(comp, AVVideoAverageBitRateKey, ns_int(bitrate));
        put(comp, AVVideoProfileLevelKey, AVVideoProfileLevelH264HighAutoLevel);
        put(comp, AVVideoExpectedSourceFrameRateKey, ns_double(fps));
        put(comp, AVVideoMaxKeyFrameIntervalKey, ns_int(std::max(1L, std::lround(fps))));
        const id color = ns_dict();
        put(color, AVVideoColorPrimariesKey, AVVideoColorPrimaries_ITU_R_709_2);
        put(color, AVVideoTransferFunctionKey, AVVideoTransferFunction_ITU_R_709_2);
        put(color, AVVideoYCbCrMatrixKey, AVVideoYCbCrMatrix_ITU_R_709_2);
        const id vs = ns_dict();
        put(vs, AVVideoCodecKey, AVVideoCodecTypeH264);
        put(vs, AVVideoWidthKey, ns_int(w));
        put(vs, AVVideoHeightKey, ns_int(h));
        put(vs, AVVideoCompressionPropertiesKey, comp);
        put(vs, AVVideoColorPropertiesKey, color);
        if (!msg<BOOL>(writer, "canApplyOutputSettings:forMediaType:", vs, AVMediaTypeVideo))
            return err = "the H.264 settings were refused at this size", false;
        video = msg(msg(cls("AVAssetWriterInput"), "alloc"), "initWithMediaType:outputSettings:", AVMediaTypeVideo, vs);
        if (!video) return err = "the video input", false;
        msg<void>(video, "setExpectsMediaDataInRealTime:", BOOL(NO));
        // The video written as it comes, not interleaved with the sound (which the writer holds
        // until then: it is small, AAC), so the frames never wait on sound not made yet.
        msg<void>(video, "setMediaDataLocation:", AVAssetWriterInputMediaDataLocationBeforeMainMediaDataNotInterleaved);
        if (!msg<BOOL>(writer, "canAddInput:", video)) return err = "the video input was refused", false;
        msg<void>(writer, "addInput:", video);
        adaptor = msg(cls("AVAssetWriterInputPixelBufferAdaptor"), "assetWriterInputPixelBufferAdaptorWithAssetWriterInput:"
                                                                     "sourcePixelBufferAttributes:",
                      video, id(nullptr));
        if (!adaptor) return err = "the pixel buffer adaptor", false;
        msg<void>(adaptor, "retain");

        if (audio) {
            const id as = ns_dict();
            put(as, AVFormatIDKey, ns_int(kAudioFormatMPEG4AAC));
            put(as, AVSampleRateKey, ns_double(kAudioRate));
            put(as, AVNumberOfChannelsKey, ns_int(2));
            put(as, AVEncoderBitRateKey, ns_int(kAudioBitrate));
            sound = msg(msg(cls("AVAssetWriterInput"), "alloc"), "initWithMediaType:outputSettings:", AVMediaTypeAudio, as);
            if (!sound || !msg<BOOL>(writer, "canAddInput:", sound)) return err = "the AAC input was refused", false;
            msg<void>(sound, "setExpectsMediaDataInRealTime:", BOOL(NO));
            msg<void>(writer, "addInput:", sound);
            AudioStreamBasicDescription d{};
            d.mSampleRate = kAudioRate;
            d.mFormatID = kAudioFormatLinearPCM;
            d.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
            d.mBytesPerPacket = 4, d.mFramesPerPacket = 1, d.mBytesPerFrame = 4;
            d.mChannelsPerFrame = 2, d.mBitsPerChannel = 16;
            if (CMAudioFormatDescriptionCreate(kCFAllocatorDefault, &d, 0, nullptr, 0, nullptr, nullptr, &pcm_format) != noErr)
                return err = "the PCM format", false;
        }
        if (!msg<BOOL>(writer, "startWriting")) return err = writer_error("startWriting"), false;
        msg<void>(writer, "startSessionAtSourceTime:", CMTimeMake(0, kTimescale));
        session = true;
        return true;
    }

    // AVAssetWriter interleaves its tracks: an input may refuse more until the other has caught
    // up. So each buffer waits in its track's line and is appended once its input takes more,
    // whichever track that is (drain); a frame waits for room only when kPending are in line.
    static constexpr size_t kPending = 4;
    static constexpr size_t kMaxWaiting = 240; // frames in line waiting on sound, at most
    size_t most_waiting = 0;                   // frames in line at most (logged at close)
    std::deque<CVPixelBufferRef> video_line; // (each with its time)
    std::deque<CMTime> video_times;
    std::deque<CMSampleBufferRef> sound_line;
    bool video_done = false, sound_done = false; // (markAsFinished sent)

    // Appends what the inputs take now; false when nothing was.
    bool drain_once(std::string& err) {
        bool moved = false;
        while (!video_line.empty() && msg<BOOL>(video, "isReadyForMoreMediaData")) {
            const BOOL ok = msg<BOOL>(adaptor, "appendPixelBuffer:withPresentationTime:", video_line.front(), video_times.front());
            CVPixelBufferRelease(video_line.front());
            video_line.pop_front(), video_times.pop_front();
            if (!ok) return err = writer_error("appendPixelBuffer"), false;
            moved = true;
        }
        while (!sound_line.empty() && msg<BOOL>(sound, "isReadyForMoreMediaData")) {
            const BOOL ok = msg<BOOL>(sound, "appendSampleBuffer:", sound_line.front());
            CFRelease(sound_line.front());
            sound_line.pop_front();
            if (!ok) return err = writer_error("appendSampleBuffer"), false;
            moved = true;
        }
        return moved;
    }

    // Drains until at most `video_max` frames and `sound_max` sound buffers wait (the writer
    // failing, or nothing taken for a long time: an error).
    std::string drain(size_t video_max, size_t sound_max) {
        auto last = std::chrono::steady_clock::now();
        for (;;) {
            std::string err;
            const bool moved = drain_once(err);
            if (!err.empty()) return err;
            if (video_line.size() <= video_max && sound_line.size() <= sound_max) return {};
            // The video input refusing for a while with the sound's ready and its line empty: the
            // writer waits for sound not yet given (it interleaves the tracks), which comes with
            // the next ticks, before the next frame; so take that first. (A shorter refusal is the
            // encoder busy: wait for it. A cap on the frames in line all the same.)
            if (sound && sound_line.empty() && std::chrono::steady_clock::now() - last > std::chrono::milliseconds(250) &&
                msg<BOOL>(sound, "isReadyForMoreMediaData") && !msg<BOOL>(video, "isReadyForMoreMediaData")) {
                if (video_line.size() > kMaxWaiting) return "the encoder stopped taking frames (waiting for sound)";
                return {};
            }
            if (msg<long>(writer, "status") == kWriterFailed) return writer_error("AVAssetWriter");
            const auto now = std::chrono::steady_clock::now();
            if (moved) last = now;
            else if (now - last > std::chrono::seconds(60)) return "the encoder stopped taking frames";
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    std::string write(const std::vector<u8>& nv12, u32 index) {
        Pool pool;
        CVPixelBufferRef pb = nullptr;
        const void* keys[] = {kCVPixelBufferIOSurfacePropertiesKey};
        const void* vals[] = {CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks)};
        CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 1, &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
        CFRelease(vals[0]);
        const CVReturn r = CVPixelBufferCreate(kCFAllocatorDefault, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, attrs, &pb);
        CFRelease(attrs);
        if (r != kCVReturnSuccess || !pb) return "CVPixelBufferCreate failed";
        CVPixelBufferLockBaseAddress(pb, 0);
        for (size_t plane = 0; plane < 2; ++plane) {
            auto* dst = static_cast<u8*>(CVPixelBufferGetBaseAddressOfPlane(pb, plane));
            const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pb, plane), rows = plane ? h / 2 : h;
            const u8* src = nv12.data() + (plane ? size_t(w) * h : 0);
            for (size_t y = 0; y < rows; ++y) std::memcpy(dst + y * stride, src + y * w, w);
        }
        CVPixelBufferUnlockBaseAddress(pb, 0);
        CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        // (Each frame's time from its number: no drift at 1/60 s.)
        video_line.push_back(pb);
        most_waiting = std::max(most_waiting, video_line.size());
        video_times.push_back(CMTimeMake(std::llround(double(index) * kTimescale / fps), kTimescale));
        return drain(kPending, SIZE_MAX);
    }

    std::string write_audio(const std::vector<s16>& pcm, u64 first) {
        if (!audio || !sound || pcm.empty()) return {};
        Pool pool;
        const size_t bytes = pcm.size() * sizeof(s16), frames = pcm.size() / 2;
        CMBlockBufferRef block = nullptr;
        if (CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, bytes, kCFAllocatorDefault, nullptr, 0, bytes,
                                               kCMBlockBufferAssureMemoryNowFlag, &block) != noErr)
            return "CMBlockBufferCreateWithMemoryBlock failed";
        CMBlockBufferReplaceDataBytes(pcm.data(), block, 0, bytes);
        CMSampleBufferRef sb = nullptr;
        const OSStatus st = CMAudioSampleBufferCreateReadyWithPacketDescriptions(
            kCFAllocatorDefault, block, pcm_format, CMItemCount(frames), CMTimeMake(int64_t(first), int32_t(kAudioRate)), nullptr, &sb);
        CFRelease(block);
        if (st != noErr || !sb) return "CMAudioSampleBufferCreate failed";
        sound_line.push_back(sb);
        return drain(kPending, SIZE_MAX); // (the sound never waits: it is small, and the frames follow it)
    }

    void drop_lines() {
        for (CVPixelBufferRef pb : video_line) CVPixelBufferRelease(pb);
        for (CMSampleBufferRef sb : sound_line) CFRelease(sb);
        video_line.clear(), video_times.clear(), sound_line.clear();
    }

    std::string close() {
        Pool pool;
        std::string err;
        if (writer && session) {
            // Everything in line written first; each track finished once its line is empty (the
            // other may still need it to move).
            auto last = std::chrono::steady_clock::now();
            while (err.empty() && (!video_done || (sound && !sound_done))) {
                const bool moved = drain_once(err);
                if (!err.empty()) break;
                if (video_line.empty() && !video_done) msg<void>(video, "markAsFinished"), video_done = true;
                if (sound && sound_line.empty() && !sound_done) msg<void>(sound, "markAsFinished"), sound_done = true;
                if (msg<long>(writer, "status") == kWriterFailed) err = writer_error("AVAssetWriter");
                const auto now = std::chrono::steady_clock::now();
                if (moved) last = now;
                else if (now - last > std::chrono::seconds(60)) err = "the encoder stopped taking frames";
                else std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            drop_lines();
        }
        // (finishWriting raises an exception unless the writer is still writing.)
        if (writer && session && msg<long>(writer, "status") == kWriterWriting) {
            struct Finished {
                std::mutex m;
                std::condition_variable cv;
                bool done = false;
            } finished;
            Finished* f = &finished; // (the block holds a pointer: it ends before this returns)
            void (^handler)(void) = ^{
                std::lock_guard lock(f->m);
                f->done = true;
                f->cv.notify_all();
            };
            msg<void>(writer, "finishWritingWithCompletionHandler:", handler);
            std::unique_lock lock(finished.m);
            finished.cv.wait(lock, [&] { return finished.done; });
            if (err.empty() && msg<long>(writer, "status") == kWriterFailed) err = writer_error("finishWriting");
        } else if (writer && msg<long>(writer, "status") == kWriterWriting) {
            msg<void>(writer, "cancelWriting");
        }
        drop_lines();
        if (session) SDL_Log("MP4: at most %zu frames waited for the encoder", most_waiting);
        session = false;
        if (pcm_format) CFRelease(pcm_format), pcm_format = nullptr;
        for (id* o : {&adaptor, &sound, &video, &writer})
            if (*o) msg<void>(*o, "release"), *o = nullptr;
        return err;
    }
};

bool Mp4Writer::available() { return true; }

#else

struct Mp4Writer::Encoder {
    bool open(const std::string&, u32, u32, double, u32, bool, std::string& err) {
        err = "MP4 recording is only on Windows, Android and macOS for now";
        return false;
    }
    std::string write(const std::vector<u8>&, u32) { return "no encoder"; }
    std::string write_audio(const std::vector<s16>&, u64) { return "no encoder"; }
    std::string close() { return {}; }
};

bool Mp4Writer::available() { return false; }

#endif

Mp4Writer::~Mp4Writer() { finish(); }

bool Mp4Writer::start(const std::string& path, u32 width, u32 height, double fps, u32 bitrate, bool audio) {
    finish();
    path_ = path, w_ = width & ~1u, h_ = height & ~1u, fps_ = fps > 0 ? fps : 60, bitrate_ = bitrate, audio_ = audio;
    {
        std::lock_guard lock(m_);
        queue_.clear();
        stop_ = failed_ = ready_ = started_ = false;
        error_.clear();
        written_ = 0;
        audio_frames_ = 0;
    }
    if (w_ == 0 || h_ == 0) {
        error_ = "no size";
        return false;
    }
    thread_ = std::thread([this] { run(); });
    std::unique_lock lock(m_);
    cv_.wait(lock, [&] { return ready_; });
    if (!started_) {
        lock.unlock();
        thread_.join();
        return false;
    }
    return true;
}

bool Mp4Writer::push(u32 width, u32 height, std::vector<u32> rgba) {
    std::unique_lock lock(m_);
    if (!thread_.joinable() || failed_ || stop_ || !started_) return false;
    if (width != w_ || height != h_ || rgba.size() < size_t(w_) * h_) {
        failed_ = true, error_ = "a frame of another size";
        cv_.notify_all();
        return false;
    }
    cv_.wait(lock, [&] { return frames_queued_ < kQueue || failed_; });
    if (failed_) return false;
    Item it;
    it.rgba = std::move(rgba);
    queue_.push_back(std::move(it));
    ++frames_queued_;
    cv_.notify_all();
    return true;
}

bool Mp4Writer::push_audio(std::vector<s16> stereo) {
    std::lock_guard lock(m_);
    if (!thread_.joinable() || failed_ || stop_ || !started_) return false;
    if (!audio_ || stereo.empty()) return true;
    Item it;
    it.pcm = std::move(stereo);
    it.first = audio_frames_;
    audio_frames_ += it.pcm.size() / 2;
    queue_.push_back(std::move(it));
    cv_.notify_all();
    return true;
}

void Mp4Writer::finish() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

u32 Mp4Writer::frames_written() const {
    std::lock_guard lock(m_);
    return written_;
}

bool Mp4Writer::error() const {
    std::lock_guard lock(m_);
    return failed_;
}

std::string Mp4Writer::error_text() const {
    std::lock_guard lock(m_);
    return error_;
}

void Mp4Writer::run() {
    auto enc = std::make_unique<Encoder>();
    std::string err;
    const bool ok = enc->open(path_, w_, h_, fps_, bitrate_, audio_, err);
    {
        std::lock_guard lock(m_);
        ready_ = true, started_ = ok;
        if (!ok) failed_ = true, error_ = err;
    }
    cv_.notify_all();
    if (!ok) {
        enc->close();
        return;
    }
    std::vector<u8> nv12(size_t(w_) * h_ * 3 / 2);
    u32 index = 0;
    for (;;) {
        Item it;
        {
            std::unique_lock lock(m_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) break; // (stopping, and nothing left)
            it = std::move(queue_.front());
            queue_.pop_front();
            if (!it.rgba.empty()) --frames_queued_;
        }
        cv_.notify_all(); // (room in the queue)
        std::string e;
        if (!it.rgba.empty()) {
            rgba_to_nv12(w_, h_, it.rgba.data(), nv12.data());
            e = enc->write(nv12, index);
        } else {
            e = enc->write_audio(it.pcm, it.first);
        }
        std::lock_guard lock(m_);
        if (!e.empty()) {
            failed_ = true, error_ = e;
            queue_.clear();
            frames_queued_ = 0;
            cv_.notify_all();
            break;
        }
        if (!it.rgba.empty()) ++index, ++written_;
    }
    const std::string e = enc->close();
    if (!e.empty()) {
        std::lock_guard lock(m_);
        if (error_.empty()) failed_ = true, error_ = e;
    }
}

} // namespace gt3r

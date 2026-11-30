// SPDX-License-Identifier: BSD-2-Clause
#include "video_source.h"

#include "../core/clock.h"
#include "../core/log.h"
#include "fmp4_muxer.h"
#include "packet_queue.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <pthread_np.h>
#include <unistd.h>

#include <algorithm>
#include <memory>

namespace ma {

namespace {

constexpr double kStallTimeout = 10.0;  // s without data => reconnect
constexpr size_t kLiveQueue = 90;       // ~3 s at 30 fps before dropping to the next keyframe
constexpr size_t kFileQueue = 32;

std::string av_err(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(e, buf, sizeof buf);
    return buf;
}

bool is_network(const std::string &url) { return url.find("://") != std::string::npos; }

void sleep_interruptible(const std::atomic<bool> &stop, double seconds) {
    double end = mono_now() + seconds;
    while (!stop && mono_now() < end)
        usleep(50000);
}

void set_thread_name(const std::string &prefix, const std::string &id) {
    std::string name = prefix + id;
    pthread_set_name_np(pthread_self(), name.substr(0, 19).c_str());
}

struct FormatCloser {
    void operator()(AVFormatContext *c) const { avformat_close_input(&c); }
};
struct CodecCloser {
    void operator()(AVCodecContext *c) const { avcodec_free_context(&c); }
};
struct FrameFree {
    void operator()(AVFrame *f) const { av_frame_free(&f); }
};

} // namespace

// Called by libavformat during blocking I/O; non-zero aborts the call.
int video_interrupt_cb(void *opaque) {
    auto *self = static_cast<VideoSource *>(opaque);
    if (self->stop_)
        return 1;
    double last = self->last_io_.load();
    return last > 0 && mono_now() - last > kStallTimeout;
}

VideoSource::VideoSource(const CameraConfig &cfg) : cfg_(cfg) {}

VideoSource::~VideoSource() {
    stop();
    sws_freeContext(sws_);
}

void VideoSource::start() {
    thread_ = std::thread([this] {
        set_thread_name("ma-vid-", cfg_.id);
        run();
    });
}

void VideoSource::stop() {
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
}

std::string VideoSource::status() const {
    std::lock_guard lk(status_mu_);
    return status_;
}

StreamInfo VideoSource::stream_info() const {
    std::lock_guard lk(status_mu_);
    return info_;
}

void VideoSource::set_status(const std::string &s) {
    std::lock_guard lk(status_mu_);
    status_ = s;
}

void VideoSource::run() {
    double backoff = 1.0;
    while (!stop_) {
        double started = mono_now();
        bool retry = session();
        connected_ = false;
        fps_ = 0;
        if (!retry || stop_)
            break;
        // A session that ran for a while resets the backoff.
        if (mono_now() - started > 30.0)
            backoff = 1.0;
        LOGW("camera %s: reconnecting in %.0f s", cfg_.id.c_str(), backoff);
        set_status("reconnecting");
        sleep_interruptible(stop_, backoff);
        backoff = std::min(backoff * 2, 30.0);
    }
    set_status("stopped");
}

bool VideoSource::session() {
    const bool network = is_network(cfg_.url);
    set_status("connecting");

    AVFormatContext *raw = avformat_alloc_context();
    raw->interrupt_callback = {&video_interrupt_cb, this};
    AVDictionary *opts = nullptr;
    if (network) {
        av_dict_set(&opts, "rtsp_transport", cfg_.rtsp_transport.c_str(), 0);
        av_dict_set(&opts, "timeout", "5000000", 0);  // socket I/O timeout, µs
        av_dict_set(&opts, "fflags", "nobuffer", 0);
    }
    last_io_ = mono_now();
    int r = avformat_open_input(&raw, cfg_.url.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (r < 0) {
        LOGE("camera %s: open %s: %s", cfg_.id.c_str(), cfg_.url.c_str(), av_err(r).c_str());
        set_status("open failed: " + av_err(r));
        return true;  // avformat_open_input freed `raw`
    }
    std::unique_ptr<AVFormatContext, FormatCloser> fmt(raw);

    if ((r = avformat_find_stream_info(fmt.get(), nullptr)) < 0) {
        LOGE("camera %s: stream info: %s", cfg_.id.c_str(), av_err(r).c_str());
        return true;
    }
    const AVCodec *codec = nullptr;
    int vs = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (vs < 0 || !codec) {
        LOGE("camera %s: no decodable video stream", cfg_.id.c_str());
        set_status("no video stream");
        return true;
    }
    AVStream *st = fmt->streams[vs];

    std::unique_ptr<AVCodecContext, CodecCloser> dec(avcodec_alloc_context3(codec));
    avcodec_parameters_to_context(dec.get(), st->codecpar);
    dec->thread_count = 0;  // auto
    if (network)
        dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    if ((r = avcodec_open2(dec.get(), codec, nullptr)) < 0) {
        LOGE("camera %s: decoder: %s", cfg_.id.c_str(), av_err(r).c_str());
        return true;
    }
    LOGI("camera %s: opened %s (%s %dx%d)", cfg_.id.c_str(), cfg_.url.c_str(), codec->name,
         dec->width, dec->height);
    connected_ = true;
    set_status("live");
    {
        std::lock_guard lk(status_mu_);
        info_ = {codec->name, dec->width, dec->height};
    }
    if (observer_)
        observer_->on_stream(st->codecpar, st->time_base);

    // Decode thread for this session.
    PacketQueue queue(network ? kLiveQueue : kFileQueue);
    const double tb = av_q2d(st->time_base);
    std::thread decoder([&] {
        set_thread_name("ma-dec-", cfg_.id);
        decode_loop(dec.get(), queue, tb, network);
    });

    bool retry = true;
    size_t reported_drops = 0;
    while (!stop_) {
        AVPacket *pkt = av_packet_alloc();
        r = av_read_frame(fmt.get(), pkt);
        if (r == AVERROR_EOF && !network) {
            av_packet_free(&pkt);
            if (!cfg_.loop) {
                LOGI("camera %s: end of file", cfg_.id.c_str());
                set_status("end of file");
                retry = false;
                break;
            }
            queue.push_wait(nullptr, true);  // decoder: drain, flush, reset pacing
            if (observer_)
                observer_->on_discontinuity();
            av_seek_frame(fmt.get(), vs, st->start_time != AV_NOPTS_VALUE ? st->start_time : 0,
                          AVSEEK_FLAG_BACKWARD);
            last_io_ = mono_now();
            continue;
        }
        if (r < 0) {
            av_packet_free(&pkt);
            LOGW("camera %s: read: %s", cfg_.id.c_str(), av_err(r).c_str());
            set_status("read error: " + av_err(r));
            break;
        }
        last_io_ = mono_now();
        if (pkt->stream_index != vs) {
            av_packet_free(&pkt);
            continue;
        }
        if (observer_)
            observer_->on_packet(pkt);  // e.g. fMP4 remux for the web (no decode)
        if (network) {
            queue.push_live(pkt);
            size_t d = queue.dropped();
            if (d != reported_drops) {
                LOGW("camera %s: decoder behind, dropped %zu packet(s) to next keyframe",
                     cfg_.id.c_str(), d - reported_drops);
                dropped_ += d - reported_drops;
                reported_drops = d;
            }
        } else if (!queue.push_wait(pkt)) {
            break;
        }
    }
    if (stop_)
        retry = false;
    queue.close();
    queue.clear();  // don't decode (and pace) what is left; exit promptly
    decoder.join();
    return retry;
}

void VideoSource::decode_loop(AVCodecContext *dec, PacketQueue &q, double tb, bool network) {
    std::unique_ptr<AVFrame, FrameFree> frame(av_frame_alloc());
    pace_base_t_ = -1;
    fps_t0_ = mono_now();
    fps_n_ = 0;

    auto drain = [&] {
        int r;
        while ((r = avcodec_receive_frame(dec, frame.get())) == 0)
            emit(frame.get(), tb, network);
        if (r != AVERROR(EAGAIN) && r != AVERROR_EOF)
            LOGD("camera %s: receive: %s", cfg_.id.c_str(), av_err(r).c_str());
    };

    PacketQueue::Item it;
    while (q.pop(it)) {
        if (it.flush) {
            avcodec_send_packet(dec, nullptr);
            drain();
            avcodec_flush_buffers(dec);
            pace_base_t_ = -1;
            continue;
        }
        int r = avcodec_send_packet(dec, it.pkt);
        av_packet_free(&it.pkt);
        if (r < 0 && r != AVERROR(EAGAIN))
            LOGD("camera %s: decode: %s", cfg_.id.c_str(), av_err(r).c_str());
        drain();
    }
}

void VideoSource::emit(AVFrame *f, double tb, bool network) {
    // Files: pace output at the native frame rate.
    if (cfg_.realtime && !network && f->best_effort_timestamp != AV_NOPTS_VALUE) {
        double pts = f->best_effort_timestamp * tb;
        if (pace_base_t_ < 0) {
            pace_base_t_ = mono_now();
            pace_base_pts_ = pts;
        }
        double wait = pace_base_t_ + (pts - pace_base_pts_) - mono_now();
        if (wait > 1.0) {  // discontinuity: rebase
            pace_base_t_ = mono_now();
            pace_base_pts_ = pts;
        } else if (wait > 0) {
            usleep(useconds_t(wait * 1e6));
        }
    }

    auto out = std::make_shared<Frame>();
    out->av = av_frame_alloc();
    const auto pf = AVPixelFormat(f->format);
    if (pf == AV_PIX_FMT_YUV420P || pf == AV_PIX_FMT_YUVJ420P || pf == AV_PIX_FMT_NV12) {
        av_frame_move_ref(out->av, f);  // zero-copy: hand over the buffer references
    } else {
        // Uncommon camera formats (4:2:2, 10-bit, ...): convert once here.
        sws_ = sws_getCachedContext(sws_, f->width, f->height, pf, f->width, f->height,
                                    AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        AVFrame *o = out->av;
        o->format = AV_PIX_FMT_YUV420P;
        o->width = f->width;
        o->height = f->height;
        av_frame_get_buffer(o, 0);
        sws_scale(sws_, f->data, f->linesize, 0, f->height, o->data, o->linesize);
        av_frame_copy_props(o, f);
        av_frame_unref(f);
    }
    out->seq = ++seq_;
    out->t = mono_now();
    frames_.publish(std::move(out));

    ++fps_n_;
    double now = mono_now();
    if (now - fps_t0_ >= 1.0) {
        fps_ = fps_n_ / (now - fps_t0_);
        fps_t0_ = now;
        fps_n_ = 0;
    }
}

} // namespace ma

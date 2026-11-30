// SPDX-License-Identifier: BSD-2-Clause
#include "fmp4_muxer.h"

#include "../core/log.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

#include <cstdio>

namespace ma {

namespace {

constexpr size_t kMaxFragments = 900;  // ~30 s at 30 fps: bounds memory for very long GOPs
constexpr int kIoBuffer = 64 * 1024;

// RFC 6381 codec string from H.264 extradata (avcC or Annex B SPS).
std::string avc1_string(const AVCodecParameters *par) {
    const uint8_t *e = par->extradata;
    const int n = par->extradata_size;
    char buf[32];
    if (n >= 4 && e[0] == 1) {  // avcC: version, profile, constraints, level
        snprintf(buf, sizeof buf, "avc1.%02x%02x%02x", e[1], e[2], e[3]);
        return buf;
    }
    for (int i = 0; i + 6 < n; ++i) {  // Annex B: 00 00 01 <nal> with nal type 7 (SPS)
        if (e[i] == 0 && e[i + 1] == 0 && e[i + 2] == 1 && (e[i + 3] & 0x1f) == 7) {
            snprintf(buf, sizeof buf, "avc1.%02x%02x%02x", e[i + 4], e[i + 5], e[i + 6]);
            return buf;
        }
    }
    return "avc1.42e01f";  // constrained baseline 3.1: a safe guess
}

} // namespace

Fmp4Muxer::Fmp4Muxer() = default;

Fmp4Muxer::~Fmp4Muxer() {
    stop_muxer();
    avcodec_parameters_free(&par_);
}

void Fmp4Muxer::add_viewer() {
    if (viewers_.fetch_add(1) == 0)
        need_restart_ = true;  // start fresh (new init segment) at the next keyframe
}

void Fmp4Muxer::remove_viewer() {
    if (viewers_.load() > 0)
        viewers_.fetch_sub(1);
}

std::string Fmp4Muxer::codec_string() const {
    std::lock_guard lk(mu_);
    return codec_;
}

std::shared_ptr<const std::vector<uint8_t>> Fmp4Muxer::init_segment() const {
    std::lock_guard lk(mu_);
    return init_;
}

std::vector<std::shared_ptr<const Fmp4Fragment>> Fmp4Muxer::fragments_after(uint64_t after,
                                                                            uint64_t &last) const {
    std::lock_guard lk(mu_);
    std::vector<std::shared_ptr<const Fmp4Fragment>> out;
    last = seq_;
    if (frags_.empty())
        return out;
    // New viewer, or one that fell behind past the kept GOP: start at the keyframe.
    const bool from_key = after == 0 || after + 1 < frags_.front()->seq;
    for (auto &f : frags_)
        if (from_key || f->seq > after)
            out.push_back(f);
    return out;
}

void Fmp4Muxer::on_stream(const AVCodecParameters *par, AVRational tb) {
    if (!par_)
        par_ = avcodec_parameters_alloc();
    avcodec_parameters_copy(par_, par);
    in_tb_ = tb;
    supported_ = par->codec_id == AV_CODEC_ID_H264;
    {
        std::lock_guard lk(mu_);
        codec_ = supported_ ? avc1_string(par) : std::string(avcodec_get_name(par->codec_id));
    }
    need_restart_ = true;
}

void Fmp4Muxer::on_discontinuity() {
    // Timestamps are kept monotonic in on_packet(); nothing else to do.
}

int Fmp4Muxer::write_cb(void *opaque, const uint8_t *buf, int size) {
    auto *self = static_cast<Fmp4Muxer *>(opaque);
    self->out_.insert(self->out_.end(), buf, buf + size);
    return size;
}

bool Fmp4Muxer::start_muxer() {
    if (avformat_alloc_output_context2(&oc_, nullptr, "mp4", nullptr) < 0 || !oc_)
        return false;
    AVStream *st = avformat_new_stream(oc_, nullptr);
    avcodec_parameters_copy(st->codecpar, par_);
    st->codecpar->codec_tag = 0;
    st->time_base = in_tb_;
    auto *buffer = static_cast<unsigned char *>(av_malloc(kIoBuffer));
    pb_ = avio_alloc_context(buffer, kIoBuffer, 1, this, nullptr, &Fmp4Muxer::write_cb, nullptr);
    oc_->pb = pb_;
    oc_->flags |= AVFMT_FLAG_CUSTOM_IO;

    AVDictionary *opts = nullptr;
    // frag_custom: a fragment is cut exactly when we flush after each frame.
    av_dict_set(&opts, "movflags", "frag_custom+empty_moov+default_base_moof", 0);
    out_.clear();
    int r = avformat_write_header(oc_, &opts);
    av_dict_free(&opts);
    if (r < 0) {
        LOGE("fmp4: cannot start muxer");
        stop_muxer();
        return false;
    }
    avio_flush(pb_);
    auto init = std::make_shared<std::vector<uint8_t>>(std::move(out_));
    out_.clear();
    ts_offset_ = 0;
    last_dts_ = INT64_MIN;
    last_dur_ = 0;
    {
        std::lock_guard lk(mu_);
        init_ = std::move(init);
        frags_.clear();
    }
    ++generation_;
    return true;
}

void Fmp4Muxer::stop_muxer() {
    if (pb_) {
        av_freep(&pb_->buffer);
        avio_context_free(&pb_);
    }
    if (oc_) {
        avformat_free_context(oc_);
        oc_ = nullptr;
    }
}

void Fmp4Muxer::on_packet(const AVPacket *pkt) {
    if (viewers_.load() == 0) {
        if (oc_)
            stop_muxer();
        return;
    }
    if (!supported_ || !par_)
        return;
    const bool key = pkt->flags & AV_PKT_FLAG_KEY;
    if (need_restart_ || !oc_) {
        if (!key)
            return;  // a stream must start at a keyframe
        stop_muxer();
        if (!start_muxer())
            return;
        need_restart_ = false;
    }

    // Monotonic timestamps across file loops / camera glitches.
    const int64_t default_dur = av_rescale_q(1, AVRational{1, 25}, in_tb_);
    int64_t dts = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
    if (dts == AV_NOPTS_VALUE)
        dts = last_dts_ == INT64_MIN ? 0 : last_dts_ + (last_dur_ > 0 ? last_dur_ : default_dur) - ts_offset_;
    int64_t d = dts + ts_offset_;
    if (last_dts_ != INT64_MIN && d <= last_dts_) {
        int64_t step = last_dur_ > 0 ? last_dur_ : default_dur;
        ts_offset_ += last_dts_ + step - d;
        d = last_dts_ + step;
    }
    int64_t pts = (pkt->pts != AV_NOPTS_VALUE ? pkt->pts : dts) + ts_offset_;
    if (pts < d)
        pts = d;
    if (last_dts_ != INT64_MIN)
        last_dur_ = d - last_dts_;
    last_dts_ = d;

    AVPacket *p = av_packet_clone(pkt);
    if (!p)
        return;
    p->stream_index = 0;
    p->dts = d;
    p->pts = pts;
    p->duration = pkt->duration > 0 ? pkt->duration : (last_dur_ > 0 ? last_dur_ : default_dur);
    av_packet_rescale_ts(p, in_tb_, oc_->streams[0]->time_base);

    out_.clear();
    int r = av_write_frame(oc_, p);
    av_packet_free(&p);
    if (r < 0) {
        LOGW("fmp4: write failed; restarting at next keyframe");
        need_restart_ = true;
        return;
    }
    av_write_frame(oc_, nullptr);  // cut the fragment now (frag_custom)
    avio_flush(pb_);
    if (out_.empty())
        return;

    auto frag = std::make_shared<Fmp4Fragment>();
    frag->keyframe = key;
    frag->data = std::move(out_);
    out_.clear();
    std::lock_guard lk(mu_);
    frag->seq = ++seq_;
    if (key)
        frags_.clear();  // keep only the current GOP
    frags_.push_back(std::move(frag));
    while (frags_.size() > kMaxFragments)
        frags_.pop_front();
}

} // namespace ma

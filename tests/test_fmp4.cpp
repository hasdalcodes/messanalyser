// SPDX-License-Identifier: BSD-2-Clause
// Feeds the test clip's packets through Fmp4Muxer (including a simulated
// file loop), writes init + fragments to a file and checks that libavformat
// reads it back as a valid MP4 with every frame and monotonic timestamps.
#include "test.h"
#include "../src/video/fmp4_muxer.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <unistd.h>

#include <cstdio>

using namespace ma;

#ifndef MA_TESTDATA
#define MA_TESTDATA "testdata"
#endif

TEST(fmp4_remux_roundtrip_with_loop) {
    const std::string clip = std::string(MA_TESTDATA) + "/restaurant_cctv.mp4";
    if (access(clip.c_str(), R_OK) != 0) {
        std::printf("  (skipped: %s missing)\n", clip.c_str());
        return;
    }
    AVFormatContext *in = nullptr;
    CHECK(avformat_open_input(&in, clip.c_str(), nullptr, nullptr) == 0);
    if (!in)
        return;
    avformat_find_stream_info(in, nullptr);
    int vs = av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    CHECK(vs >= 0);

    Fmp4Muxer mux;
    mux.on_stream(in->streams[vs]->codecpar, in->streams[vs]->time_base);
    CHECK(mux.supported());
    CHECK(mux.codec_string().rfind("avc1.42", 0) == 0);  // H.264 baseline
    mux.add_viewer();

    // Two passes over the first 100 video packets = a file loop with
    // timestamps jumping back to 0.
    int fed = 0;
    for (int pass = 0; pass < 2; ++pass) {
        av_seek_frame(in, vs, 0, AVSEEK_FLAG_BACKWARD);
        if (pass)
            mux.on_discontinuity();
        AVPacket *p = av_packet_alloc();
        int n = 0;
        while (n < 100 && av_read_frame(in, p) == 0) {
            if (p->stream_index == vs) {
                mux.on_packet(p);
                ++n;
                ++fed;
            }
            av_packet_unref(p);
        }
        av_packet_free(&p);
    }
    avformat_close_input(&in);

    auto init = mux.init_segment();
    CHECK(init && init->size() > 100);
    uint64_t last = 0;
    auto frags = mux.fragments_after(0, last);
    // Only the current GOP is kept; a new viewer starts at its keyframe.
    CHECK(!frags.empty() && frags.front()->keyframe);
    CHECK_EQ(int64_t(last), int64_t(fed));

    // A viewer that has seen everything gets nothing new.
    uint64_t last2 = 0;
    CHECK(mux.fragments_after(last, last2).empty());

    // Write init + kept GOP and read it back.
    char path[] = "/tmp/ma-fmp4-XXXXXX";
    close(mkstemp(path));
    FILE *f = fopen(path, "wb");
    fwrite(init->data(), 1, init->size(), f);
    for (auto &fr : frags)
        fwrite(fr->data.data(), 1, fr->data.size(), f);
    fclose(f);

    AVFormatContext *rd = nullptr;
    CHECK(avformat_open_input(&rd, path, nullptr, nullptr) == 0);
    if (rd) {
        avformat_find_stream_info(rd, nullptr);
        CHECK(rd->streams[0]->codecpar->codec_id == AV_CODEC_ID_H264);
        AVPacket *p = av_packet_alloc();
        int frames = 0;
        int64_t prev = INT64_MIN;
        bool monotonic = true;
        while (av_read_frame(rd, p) == 0) {
            monotonic &= p->dts > prev;
            prev = p->dts;
            ++frames;
            av_packet_unref(p);
        }
        av_packet_free(&p);
        CHECK_EQ(frames, int(frags.size()));
        CHECK(monotonic);
        avformat_close_input(&rd);
    }
    unlink(path);
    mux.remove_viewer();
}

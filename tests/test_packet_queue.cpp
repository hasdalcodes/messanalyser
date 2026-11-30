// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/video/packet_queue.h"

#include <thread>

using namespace ma;

namespace {

AVPacket *pkt(bool key, int64_t pts) {
    AVPacket *p = av_packet_alloc();
    p->pts = pts;
    if (key)
        p->flags |= AV_PKT_FLAG_KEY;
    return p;
}

} // namespace

TEST(live_queue_drops_to_next_keyframe) {
    PacketQueue q(3);
    CHECK(q.push_live(pkt(true, 0)));
    CHECK(q.push_live(pkt(false, 1)));
    CHECK(q.push_live(pkt(false, 2)));
    CHECK_EQ(int(q.size()), 3);
    // Full: everything queued is dropped, and so is this non-key packet...
    CHECK(!q.push_live(pkt(false, 3)));
    CHECK_EQ(int(q.size()), 0);
    // ...and further non-key packets until a keyframe arrives.
    CHECK(!q.push_live(pkt(false, 4)));
    CHECK(q.push_live(pkt(true, 5)));
    CHECK(q.push_live(pkt(false, 6)));
    CHECK_EQ(int(q.dropped()), 5);

    PacketQueue::Item it;
    CHECK(q.pop(it));
    CHECK_EQ(int(it.pkt->pts), 5);  // decoding resumes at the keyframe
    av_packet_free(&it.pkt);
    q.close();
    CHECK(q.pop(it));  // remaining items are still delivered after close
    av_packet_free(&it.pkt);
    CHECK(!q.pop(it));
}

TEST(live_queue_full_with_keyframe_keeps_it) {
    PacketQueue q(2);
    q.push_live(pkt(true, 0));
    q.push_live(pkt(false, 1));
    CHECK(q.push_live(pkt(true, 2)));  // full, but a keyframe: stale ones go, this stays
    CHECK_EQ(int(q.size()), 1);
    q.close();
}

TEST(file_queue_blocks_and_flushes) {
    PacketQueue q(2);
    std::thread producer([&] {
        for (int i = 0; i < 10; ++i)
            q.push_wait(pkt(i == 0, i));
        q.push_wait(nullptr, true);
        q.close();
    });
    int n = 0, flushes = 0;
    int64_t last = -1;
    bool ordered = true;
    PacketQueue::Item it;
    while (q.pop(it)) {
        if (it.flush) {
            ++flushes;
            continue;
        }
        ordered &= it.pkt->pts == last + 1;
        last = it.pkt->pts;
        ++n;
        av_packet_free(&it.pkt);
    }
    producer.join();
    CHECK_EQ(n, 10);  // nothing dropped in file mode
    CHECK_EQ(flushes, 1);
    CHECK(ordered);
    CHECK_EQ(int(q.dropped()), 0);
}

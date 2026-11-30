// SPDX-License-Identifier: BSD-2-Clause
// StaffScorer on synthetic images: ArUco badge, learned uniform colour,
// staff-only zone, and the standing/moving heuristic.
#include "test.h"
#include "../src/vision/staff_scorer.h"

#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/aruco_detector.hpp>

#include <unistd.h>

using namespace ma;

namespace {

StaffParams params() {
    StaffParams p;
    p.smoothing_s = 0.01;  // react immediately in tests
    p.uniform_file = "/tmp/ma-test-uniform.yml";
    p.aruco_fps = 100;
    return p;
}

Track seated(int id, Rect box) {
    Track t;
    t.id = id;
    t.box = box;
    t.confirmed = true;
    t.hits = 5;
    return t;
}

} // namespace

TEST(staff_badge_marks_wearer) {
    unlink("/tmp/ma-test-uniform.yml");
    StaffScorer s(params());
    // 640x360 grey scene; a "person" box with a 40 px ArUco marker on the chest.
    cv::Mat bgr(360, 640, CV_8UC3, cv::Scalar(120, 120, 120));
    cv::Mat marker;
    cv::aruco::generateImageMarker(cv::aruco::getPredefinedDictionary(cv::aruco::DICT_4X4_50), 7,
                                   40, marker, 1);
    cv::Mat white(60, 60, CV_8UC1, cv::Scalar(255));
    marker.copyTo(white(cv::Rect(10, 10, 40, 40)));  // quiet zone around the marker
    cv::Mat gray;
    cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
    white.copyTo(gray(cv::Rect(300, 120, 60, 60)));

    // Seated-looking boxes (not tall, not moving): heuristic says guest.
    std::vector<Track> tracks{seated(1, {280, 100, 100, 110}), seated(2, {450, 100, 100, 110})};
    for (int i = 0; i < 5; ++i)
        s.update(i * 0.1, tracks, bgr, gray, {}, Anchor::Foot);
    CHECK(s.is_staff(1));   // badge: (0*1 + 1*4) / 5 = 0.8
    CHECK(!s.is_staff(2));  // no badge, seated: 0
}

TEST(staff_uniform_colour_learned_by_click) {
    unlink("/tmp/ma-test-uniform.yml");
    auto p = params();
    p.aruco_fps = 0;
    StaffScorer s(p);
    cv::Mat bgr(360, 640, CV_8UC3, cv::Scalar(200, 200, 200));
    // Person 1 wears a saturated red shirt (the uniform), person 2 a blue one.
    cv::rectangle(bgr, cv::Rect(100, 120, 60, 60), cv::Scalar(20, 20, 200), cv::FILLED);
    cv::rectangle(bgr, cv::Rect(400, 120, 60, 60), cv::Scalar(200, 60, 20), cv::FILLED);
    std::string err;
    CHECK(s.sample_uniform(bgr, {130.f / 640, 150.f / 360}, err));
    CHECK(s.has_uniform());

    std::vector<Track> tracks{seated(1, {90, 80, 80, 180}), seated(2, {390, 80, 80, 180})};
    for (int i = 0; i < 3; ++i)
        s.update(i * 0.1, tracks, bgr, {}, {}, Anchor::Foot);
    // Uniform (w 2) matches fully, heuristic (w 1) is 0.6 (tall box): (0.6 + 2) / 3.
    CHECK(s.is_staff(1));
    CHECK(!s.is_staff(2));

    // Persisted and reloaded.
    StaffScorer s2(p);
    CHECK(s2.load_uniform(err));
    CHECK(s2.has_uniform());
    s2.clear_uniform();
    CHECK(!s2.has_uniform());
    CHECK(access("/tmp/ma-test-uniform.yml", F_OK) != 0);
}

TEST(staff_zone_is_sticky_and_heuristic_needs_motion_or_height) {
    unlink("/tmp/ma-test-uniform.yml");
    auto p = params();
    p.aruco_fps = 0;
    StaffScorer s(p);
    cv::Mat bgr(360, 640, CV_8UC3, cv::Scalar(128, 128, 128));
    Polygon kitchen{{0.8f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.8f, 1.f}};

    Track t = seated(1, {560, 100, 40, 60});  // foot inside the kitchen zone
    s.update(0.0, {t}, bgr, {}, {kitchen}, Anchor::Foot);
    CHECK(s.is_staff(1));
    t.box = {300, 100, 40, 60};  // walks into the dining room, sits down
    for (int i = 1; i < 5; ++i)
        s.update(i * 0.1, {t}, bgr, {}, {kitchen}, Anchor::Foot);
    CHECK(s.is_staff(1));  // zone membership sticks to the track

    // Guest who stands up and walks: heuristic alone = 1.0 -> staff-like.
    Track g = seated(2, {100, 100, 40, 100});  // tall box
    g.velocity = {80, 0};                       // 0.8 heights/s
    s.update(1.0, {t, g}, bgr, {}, {kitchen}, Anchor::Foot);
    CHECK(s.is_staff(2));
    // Sits down again: the label falls back below `off`.
    g.box = {100, 150, 50, 50};
    g.velocity = {0, 0};
    for (int i = 1; i < 5; ++i)
        s.update(1.0 + i * 0.1, {t, g}, bgr, {}, {kitchen}, Anchor::Foot);
    CHECK(!s.is_staff(2));
    // Tracks that disappear are forgotten.
    s.update(2.0, {}, bgr, {}, {kitchen}, Anchor::Foot);
    CHECK(!s.is_staff(1));
}

// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/scene/heatmap.h"
#include "../src/scene/table_suggest.h"

#include <opencv2/imgproc.hpp>

#include <cstdlib>
#include <string>

using namespace ma;

namespace {
std::string tmpdir() {
    char t[] = "/tmp/ma-heat-XXXXXX";
    return mkdtemp(t);
}
} // namespace

TEST(heatmap_accumulates_groups_and_persists) {
    std::string dir = tmpdir();
    {
        Heatmap h("cam1", dir);
        for (int i = 0; i < 100; ++i)
            h.add({0.25f, 0.5f}, false, 0.1);  // 10 s of a guest
        for (int i = 0; i < 50; ++i)
            h.add({0.75f, 0.5f}, true, 0.1);   // 5 s of staff
        h.add({1.5f, 0.5f}, false, 1);         // outside the frame: ignored
        cv::Mat g = h.grid(HeatGroup::Guests, HeatWindow::Today);
        cv::Mat s = h.grid(HeatGroup::Staff, HeatWindow::Hour);
        cv::Mat a = h.grid(HeatGroup::All, HeatWindow::Today);
        CHECK_NEAR(cv::sum(g)[0], 10.0, 0.01);
        CHECK_NEAR(cv::sum(s)[0], 5.0, 0.01);
        CHECK_NEAR(cv::sum(a)[0], 15.0, 0.01);
        CHECK(g.at<float>(45, 40) > 0 && g.at<float>(45, 120) == 0);  // guest left, staff right
        std::string err;
        CHECK(h.save(err));

        cv::Mat img = Heatmap::render(a, 320, 180);
        CHECK_EQ(img.cols, 320);
        CHECK(img.type() == CV_8UC4);
        CHECK(img.at<cv::Vec4b>(90, 80)[3] > 100);  // hot spot is opaque
        CHECK(img.at<cv::Vec4b>(10, 10)[3] == 0);   // empty area transparent
    }
    Heatmap again("cam1", dir);
    CHECK(again.load());
    CHECK_NEAR(cv::sum(again.grid(HeatGroup::All, HeatWindow::Today))[0], 15.0, 0.01);
    CHECK(again.day_grid("1999-01-01", HeatGroup::All).empty());
    CHECK(again.day_grid("../../etc", HeatGroup::All).empty());
    std::string cmd = "rm -rf " + dir;
    CHECK(system(cmd.c_str()) == 0);
}

TEST(suggest_from_sitting_clusters) {
    cv::Mat g = cv::Mat::zeros(SitLearner::kH, SitLearner::kW, CV_32F);
    // Table A: four seats around (40, 30); table B: three seats around (110, 60).
    for (auto [x, y] : {std::pair{36, 27}, {44, 27}, {36, 33}, {44, 33}})
        g.at<float>(y, x) = 600;
    for (auto [x, y] : {std::pair{106, 58}, {114, 58}, {110, 64}})
        g.at<float>(y, x) = 400;
    auto polys = SitLearner::from_sits(g);
    CHECK_EQ(int(polys.size()), 2);
    bool a = false, b = false;
    for (auto &p : polys) {
        a |= point_in_polygon(p, {40.f / 160, 30.f / 90});
        b |= point_in_polygon(p, {110.f / 160, 61.f / 90});
    }
    CHECK(a && b);
    // Nothing learned yet: no suggestions.
    CHECK(SitLearner::from_sits(cv::Mat::zeros(SitLearner::kH, SitLearner::kW, CV_32F)).empty());
}

TEST(suggest_from_reference_and_skip_existing) {
    // Empty room: grey floor with two lighter table tops.
    cv::Mat room(360, 640, CV_8UC3, cv::Scalar(70, 70, 70));
    cv::rectangle(room, cv::Rect(100, 100, 90, 60), cv::Scalar(200, 200, 200), cv::FILLED);
    cv::ellipse(room, cv::Point(450, 250), cv::Size(60, 35), 0, 0, 360, cv::Scalar(190, 190, 190), cv::FILLED);
    auto polys = SitLearner::from_reference(room);
    CHECK_EQ(int(polys.size()), 2);

    // A learner with no sitting data, and one existing zone over the first table.
    char t[] = "/tmp/ma-sit-XXXXXX";
    SitLearner s("cam1", mkdtemp(t));
    TableZone z;
    z.id = "T1";
    z.poly = {{0.14f, 0.25f}, {0.32f, 0.25f}, {0.32f, 0.48f}, {0.14f, 0.48f}};
    auto out = s.suggest(room, {z});
    CHECK_EQ(int(out.size()), 1);
    if (!out.empty())
        CHECK(point_in_polygon(out[0], {450.f / 640, 250.f / 360}));
}

TEST(sit_learner_needs_a_minute_still) {
    char t[] = "/tmp/ma-sit-XXXXXX";
    SitLearner s("cam1", mkdtemp(t));
    // Someone walking: never counted.
    for (int i = 0; i < 200; ++i)
        s.observe({{1, {0.1f + i * 0.004f, 0.5f}, 0.2f}}, i * 0.5);
    CHECK_NEAR(cv::sum(s.grid())[0], 0.0, 1e-6);
    // Someone seated for 100 s: counted once the cell is occupied >= 35 % of the last minute.
    for (int i = 0; i <= 200; ++i)
        s.observe({{2, {0.5f, 0.5f}, 0.2f}}, 1000 + i * 0.5);
    CHECK(cv::sum(s.grid())[0] > 10.0);
    CHECK(s.grid().at<float>(45, 80) > 20.0);  // the seat itself
}

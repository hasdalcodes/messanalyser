// SPDX-License-Identifier: BSD-2-Clause
// Accuracy benchmark (--eval): plays a camera's file source as fast as the
// CPU allows, analyses it exactly as live (analysis_fps on media time), and
// compares the table head counts shown at given times with hand-made
// reference counts.
//
// Reference file (CSV; '#' comments, optional header line):
//   time_s,table,count
//   15,T1,4
//   15,T2,2
#pragma once

#include "core/config.h"

#include <string>
#include <vector>

namespace ma {

struct EvalOptions {
    std::string reference;                  // CSV path
    std::string camera;                     // camera id; empty = the only camera
    std::vector<std::string> detectors;     // empty = the camera's own detector
    std::vector<std::string> trackers;      // empty = the camera's own tracker
};

// Prints the report to stdout. Returns a process exit code.
int run_eval(const Config &cfg, const EvalOptions &opt);

} // namespace ma

#pragma once

#include <set>
#include <vector>

#include "core/project.hpp"
#include "speak/extract.hpp"

namespace speak {

struct ApplyOptions {
    // Replace takes that were recorded by hand. The old take is copied to takes/previous first
    // and the project file is backed up, so nothing is lost.
    bool replace_manual = false;
};

struct ApplyReport {
    int written = 0;                    // takes copied into the project
    int accepted = 0;
    int needs_review = 0;
    int missing = 0;
    std::vector<int> protected_skipped; // clips with a new take that was NOT applied because a hand-recorded take exists
    std::vector<int> replaced;          // clips whose hand-recorded take was replaced (old take kept in takes/previous)
};

// Copies each extracted clip to takes/N.wav and records it on its project entry as a Speak take.
// A clip that already has a take not made by Speak is left alone unless options.replace_manual.
// The project is saved.
ApplyReport apply_to_project(core::Project& project, const ExtractOutput& output, const ApplyOptions& options = {});

// SRT indices whose current take was recorded by hand (or by an unknown tool).
std::set<int> manual_take_indices(const core::Project& project);

} // namespace speak

// Whether every param's id leads back to it, checked as the build compiles this file. MSVC takes half a minute over
// all of it, so the build compiles the file kIdCheckParts times, each with its FMVIBE_ID_CHECK_PART, side by side
// (fmvibe_id_checks() in CMakeLists.txt), and each part checks its share of the params. The objects hold nothing.
#include "params.h"

#include <algorithm>

#ifndef FMVIBE_ID_CHECK_PART
#error "build this file through fmvibe_id_checks(), which sets FMVIBE_ID_CHECK_PART"
#endif

namespace fmvibe {
namespace {

// Over the params from `from` to before `to`, which a static_assert takes a part at a time: all at once would take
// the compiler more steps than it allows an expression.
constexpr bool idsRoundTrip(int from, int to) {
    for (const ids::Section &s : ids::kSections)
        if (s.fields > static_cast<int>(s.stride))
            return false;
    for (const ids::SplitSection &s : ids::kSplitSections) {
        int start = 0;
        for (const ids::IdRange &r : s.ranges) {
            if (r.stride == 0)
                break;
            if (std::clamp(s.fields - start, 0, r.fields) > static_cast<int>(r.stride))
                return false;
            start += std::min(r.fields, s.fields);
        }
        if (start < s.fields) // fields past the last range
            return false;
    }
    for (int i = from; i < to && i < kParamCount; ++i)
        if (indexOfId(idOfIndex(i)) != i)
            return false;
    return true;
}

// Six parts (as many as fmvibe_id_checks() builds) of twelve static_asserts of 750 params each. (MSVC and Clang allow
// an expression 1,048,576 steps, fewer than GCC, and Clang counts more of them: the late ids, which look through every
// section, took the browser demo's Clang past it in a step of 1500.)
constexpr int kIdCheckParts = 6, kIdCheckSteps = 12, kIdCheckStep = 750, kIdCheckPart = kIdCheckSteps * kIdCheckStep;
static_assert(kParamCount == 53478 && kParamCount <= kIdCheckParts * kIdCheckPart);
static_assert(FMVIBE_ID_CHECK_PART >= 0 && FMVIBE_ID_CHECK_PART < kIdCheckParts);
constexpr int kFrom = FMVIBE_ID_CHECK_PART * kIdCheckPart;
static_assert(idsRoundTrip(kFrom, kFrom + kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + kIdCheckStep, kFrom + 2 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 2 * kIdCheckStep, kFrom + 3 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 3 * kIdCheckStep, kFrom + 4 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 4 * kIdCheckStep, kFrom + 5 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 5 * kIdCheckStep, kFrom + 6 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 6 * kIdCheckStep, kFrom + 7 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 7 * kIdCheckStep, kFrom + 8 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 8 * kIdCheckStep, kFrom + 9 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 9 * kIdCheckStep, kFrom + 10 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 10 * kIdCheckStep, kFrom + 11 * kIdCheckStep), "param id layout overlaps");
static_assert(idsRoundTrip(kFrom + 11 * kIdCheckStep, kFrom + 12 * kIdCheckStep), "param id layout overlaps");

} // namespace
} // namespace fmvibe

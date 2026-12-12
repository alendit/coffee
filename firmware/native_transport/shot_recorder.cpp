#include "coffee_text.h"
#include "shot_recorder.h"
#include "builtin_protocol.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr uint64_t kMaximumSqliteTime = static_cast<uint64_t>(INT64_MAX);
constexpr uint8_t kLccToGicar = COFFEE_DIR_LCC_TO_GICAR;
constexpr uint16_t kScalePolicyRevision = 1;
constexpr uint8_t kScaleBaselineMinimumReadings = 5;
constexpr uint64_t kScaleBaselineMinimumSpanUs = 500000ULL;
constexpr uint64_t kScaleBaselineWindowUs = 750000ULL;
constexpr int32_t kScaleBaselineMaximumRangeCg = 20;
constexpr uint64_t kScaleBaselineMaximumAgeUs = 250000ULL;
constexpr uint64_t kScaleContinuityMaximumGapUs = 500000ULL;
constexpr int32_t kScaleOnsetThresholdCg = 30;
constexpr uint8_t kScaleOnsetRequiredReadings = 3;
constexpr uint64_t kScaleOnsetMinimumSpanUs = 200000ULL;
constexpr uint64_t kScaleStableTailSpanUs = 2000000ULL;
constexpr int32_t kScaleStableTailMaximumRangeCg = 20;
constexpr uint64_t kScaleTailMaximumUs = 10000000ULL;
constexpr int32_t kScaleDiscontinuityFallCg = 100;
constexpr int32_t kScaleMaximumReportedFlowCgS = 1000;

uint64_t recipe_identity_hash64(const char *recipe_id) {
    if (recipe_id == nullptr || recipe_id[0] == '\0') return 0;
    uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char *byte =
             reinterpret_cast<const unsigned char *>(recipe_id);
         *byte != 0; ++byte) {
        hash ^= *byte;
        hash *= 1099511628211ULL;
    }
    return hash == 0 ? 1 : hash;
}

uint32_t scale_quality_flags(uint8_t reason) {
    switch (reason) {
        case COFFEE_SHOT_SCALE_REASON_MALFORMED:
            return COFFEE_SHOT_SCALE_QUALITY_MALFORMED;
        case COFFEE_SHOT_SCALE_REASON_STALE_GENERATION:
            return COFFEE_SHOT_SCALE_QUALITY_STALE_GENERATION;
        case COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS:
            return COFFEE_SHOT_SCALE_QUALITY_HANDOFF_LOSS;
        case COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS:
            return COFFEE_SHOT_SCALE_QUALITY_CALLBACK_LOSS;
        case COFFEE_SHOT_SCALE_REASON_DISCONNECT:
            return COFFEE_SHOT_SCALE_QUALITY_DISCONNECT;
        case COFFEE_SHOT_SCALE_REASON_HOST_FAILURE:
            return COFFEE_SHOT_SCALE_QUALITY_HOST_FAILURE;
        case COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION:
            return COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
        case COFFEE_SHOT_SCALE_REASON_TARE_REQUEST:
            return 0;
        case COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED:
        case COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE:
        case COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED:
        case COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN:
            return COFFEE_SHOT_SCALE_QUALITY_TARE;
        case COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS:
            return COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS;
        case COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE:
            return COFFEE_SHOT_SCALE_QUALITY_GENERATION_GAP;
        case COFFEE_SHOT_SCALE_REASON_DISCONTINUITY:
            return COFFEE_SHOT_SCALE_QUALITY_DISCONTINUITY;
        case COFFEE_SHOT_SCALE_REASON_GAP:
            return COFFEE_SHOT_SCALE_QUALITY_GAP;
        case COFFEE_SHOT_SCALE_REASON_STREAM_READY:
            return 0;
        default:
            return 0;
    }
}

bool same_scale_device(uint8_t first_type, const uint8_t first[6],
                       uint8_t second_type, const uint8_t second[6]) {
    return first_type == second_type &&
        memcmp(first, second, 6) == 0;
}

}  // namespace

int64_t coffee_shot_start_utc_for_capture(int64_t wall_utc_us,
                                          uint64_t monotonic_at_wall_us,
                                          uint64_t event_at_us) {
    if (wall_utc_us <= 0 || event_at_us > monotonic_at_wall_us ||
        event_at_us > static_cast<uint64_t>(INT64_MAX)) return 0;
    const uint64_t elapsed_us = monotonic_at_wall_us - event_at_us;
    if (elapsed_us > static_cast<uint64_t>(wall_utc_us)) return 0;
    return wall_utc_us - static_cast<int64_t>(elapsed_us);
}

#include "brew_cup_metrics.inc.hpp"
#include "brew_cup_routing.inc.hpp"

#include "shot_recorder_native_lifecycle.inc.hpp"

#include "shot_recorder_thermal_trace.inc.hpp"

#include "shot_recorder_scale_qualification.inc.hpp"

#include "shot_recorder_scale_routing.inc.hpp"

#include "shot_recorder_pressure_shot_state.inc.hpp"

#include "shot_recorder_quality_recovery.inc.hpp"

#include "shot_recorder_output_parser.inc.hpp"

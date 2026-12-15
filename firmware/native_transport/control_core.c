#include "control_core.h"
#include "builtin_protocol.h"
#include "brew_runtime.h"

#include <string.h>

static void service_expire_owners(coffee_control_core_t *core,
                                  uint64_t now_us);
static bool session_live(coffee_control_core_t *core, uint64_t now_us);

#include "control_core_descriptor_rules.inc.h"

#include "control_core_owner_lifecycle.inc.h"

static uint8_t checksum(const coffee_control_descriptor_t *descriptor,
                        const uint8_t *frame) {
    return coffee_protocol_checksum(frame, descriptor->checksum_start,
                                    descriptor->checksum_end,
                                    descriptor->checksum_mask);
}

static bool rule_matches(const coffee_control_rule_t *rule,
                         const uint8_t *frame, uint8_t length) {
    for (unsigned i = 0; i < length; i++) {
        if ((frame[i] & rule->match_mask[i]) != rule->match_value[i]) {
            return false;
        }
    }
    return true;
}

#include "control_core_startup_prime.inc.h"

#include "control_core_publish.inc.h"

#include "control_core_service_api.inc.h"

#include "control_core_injection_api.inc.h"

bool coffee_control_direction_enabled(const coffee_control_core_t *core,
                                      coffee_direction_t direction) {
    if (core == NULL || !valid_direction(direction)) return false;
    const coffee_control_framer_t *framer = &core->framers[direction];
    return framer->candidate.pinned || framer->rescan.count != 0 ||
        (direction == COFFEE_DIR_LCC_TO_GICAR &&
         (core->startup_prime.active ||
          core->startup_prime.safe_off_pending)) ||
        core->service_descriptor_set[direction] ||
        (core->steam_water.active &&
         core->steam_water.descriptors[direction].length != 0) ||
        (core->preinfusion.enabled[direction] &&
         ((direction == COFFEE_DIR_LCC_TO_GICAR &&
           core->preinfusion.active) ||
          (direction == COFFEE_DIR_GICAR_TO_LCC &&
           core->preinfusion.stop_pending &&
           !core->preinfusion.stop_attempted))) ||
        (core->session.active &&
         core->banks[core->active_bank].plan.enabled[direction]);
}

#include "control_core_frame_processor.inc.h"

#include "control_core_event_authority.inc.h"

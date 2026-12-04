#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "control_core.h"

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 2;
    FILE *source = fopen(argv[1], "rb");
    if (source == NULL) return 3;
    uint8_t bytes[COFFEE_CONTROL_PLAN_WIRE_MAX_BYTES];
    size_t length = fread(bytes, 1, sizeof(bytes), source);
    int read_error = ferror(source);
    fclose(source);
    coffee_control_plan_t *plan = calloc(1, sizeof(*plan));
    if (plan == NULL) return 4;
    bool valid = !read_error && coffee_control_decode_plan(bytes, length, plan);
    bool custom = argc == 3 && strcmp(argv[2], "custom") == 0;
    bool observation = argc == 3 && strcmp(argv[2], "observation") == 0;
    if (argc == 3 && !custom && !observation) {
        free(plan);
        return 2;
    }
    if (observation) {
        bool matches = valid &&
            plan->enabled[COFFEE_DIR_LCC_TO_GICAR] &&
            !plan->enabled[COFFEE_DIR_GICAR_TO_LCC] &&
            plan->descriptors[0].length == 7 &&
            plan->descriptors[0].header == 0xa2 &&
            plan->descriptors[0].hold_us == 7000 &&
            plan->rule_count[0] == 0;
        free(plan);
        if (!matches) return 1;
        puts("PASS custom observation-only plan matches native decoder");
        return 0;
    }
    if (custom) {
        bool matches = valid &&
            plan->enabled[COFFEE_DIR_LCC_TO_GICAR] &&
            !plan->enabled[COFFEE_DIR_GICAR_TO_LCC] &&
            plan->descriptors[0].length == 7 &&
            plan->descriptors[0].header == 0xa2 &&
            plan->descriptors[0].checksum_start == 0 &&
            plan->descriptors[0].checksum_end == 5 &&
            plan->descriptors[0].checksum_offset == 6 &&
            plan->descriptors[0].checksum_mask == 0xff &&
            plan->descriptors[0].hold_us == 7000 &&
            plan->rule_count[0] == 2;
        bool explicit_rule = false;
        bool signal_rule = false;
        for (unsigned i = 0; matches && i < plan->rule_count[0]; i++) {
            const coffee_control_rule_t *rule = &plan->rules[0][i];
            if (rule->id == 77) {
                explicit_rule = rule->action == COFFEE_CONTROL_ACTION_PATCH &&
                    rule->edit_mask[1] == 0x03 && rule->edit_value[1] == 0x02;
            } else if (rule->id == 0xc001) {
                signal_rule = rule->action == COFFEE_CONTROL_ACTION_PATCH &&
                    rule->edit_mask[3] == 0x0f && rule->edit_value[3] == 9 &&
                    rule->edit_mask[4] == 0xf0 && rule->edit_value[4] == 0xa0;
            }
        }
        free(plan);
        if (!matches || !explicit_rule || !signal_rule) return 1;
        puts("PASS custom one-direction Python plan matches native decoder");
        return 0;
    }
    if (!valid || !plan->enabled[COFFEE_DIR_LCC_TO_GICAR] ||
        !plan->enabled[COFFEE_DIR_GICAR_TO_LCC] ||
        plan->descriptors[0].length != 5 ||
        plan->descriptors[1].length != 18 ||
        plan->rule_count[0] != 1 || plan->rule_count[1] != 1 ||
        plan->rules[0][0].id != 0xc001 ||
        plan->rules[0][0].action != COFFEE_CONTROL_ACTION_PATCH ||
        plan->rules[0][0].edit_mask[2] != 0x08 ||
        plan->rules[0][0].edit_value[2] != 0 ||
        plan->rules[1][0].id != 23 ||
        plan->rules[1][0].action != COFFEE_CONTROL_ACTION_PATCH ||
        plan->rules[1][0].edit_mask[3] != 0x04 ||
        plan->rules[1][0].edit_value[3] != 0x04) {
        free(plan);
        return 1;
    }
    free(plan);
    puts("PASS Python control plan wire matches native decoder");
    return 0;
}

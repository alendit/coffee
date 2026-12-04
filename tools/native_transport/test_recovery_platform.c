#include "recovery_platform.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

typedef struct {
    uint8_t aw[256];
    uint8_t axp[256];
    uint8_t write_address[8];
    uint8_t write_reg[8];
    uint8_t write_value[8];
    unsigned writes;
    bool fail_reads;
    bool fail_writes;
} fake_i2c_t;

static uint8_t *register_bank(fake_i2c_t *fake, uint8_t address) {
    if (address == 0x58) return fake->aw;
    if (address == 0x34) return fake->axp;
    return NULL;
}

static bool fake_read(void *context, uint8_t address, uint8_t reg,
                      uint8_t *value) {
    fake_i2c_t *fake = context;
    uint8_t *bank = register_bank(fake, address);
    if (fake->fail_reads || bank == NULL || value == NULL) return false;
    *value = bank[reg];
    return true;
}

static bool fake_write(void *context, uint8_t address, uint8_t reg,
                       uint8_t value) {
    fake_i2c_t *fake = context;
    uint8_t *bank = register_bank(fake, address);
    if (fake->fail_writes || bank == NULL || fake->writes >= 8) return false;
    fake->write_address[fake->writes] = address;
    fake->write_reg[fake->writes] = reg;
    fake->write_value[fake->writes] = value;
    fake->writes++;
    bank[reg] = value;
    return true;
}

static void seed_valid_power(fake_i2c_t *fake) {
    memset(fake, 0, sizeof(*fake));
    fake->aw[0x10] = 0x23;
    fake->aw[0x03] = 0x15;
    fake->aw[0x05] = 0xD5;
    fake->axp[0x03] = 0x4A;
    fake->axp[0x95] = 0xA5;
    fake->axp[0x90] = 0x35;
}

static int test_sd_power_preserves_unrelated_register_bits(void) {
    fake_i2c_t fake;
    seed_valid_power(&fake);
    const coffee_recovery_register_io_t io = {
        .context = &fake,
        .read_register = fake_read,
        .write_register = fake_write,
    };

    CHECK(coffee_recovery_enable_core_s3_sd_power(&io) ==
          COFFEE_RECOVERY_POWER_OK);
    CHECK(fake.aw[0x03] == 0x95);  // Only AW P1.7 boost output is raised.
    CHECK(fake.aw[0x05] == 0x55);  // Only P1.7 direction changes to output.
    CHECK(fake.axp[0x95] == 0xBC); // ALDO4=3.3V; reserved bits survive.
    CHECK(fake.axp[0x90] == 0x3D); // Enable ALDO4; other rail bits survive.
    CHECK(fake.writes == 4);
    CHECK(fake.write_address[0] == 0x58 && fake.write_reg[0] == 0x03);
    CHECK(fake.write_address[1] == 0x58 && fake.write_reg[1] == 0x05);
    CHECK(fake.write_address[2] == 0x34 && fake.write_reg[2] == 0x95);
    CHECK(fake.write_address[3] == 0x34 && fake.write_reg[3] == 0x90);

    fake.writes = 0;
    CHECK(coffee_recovery_enable_core_s3_sd_power(&io) ==
          COFFEE_RECOVERY_POWER_OK);
    CHECK(fake.writes == 0); // Re-entry is idempotent.
    return 0;
}

static int test_power_identity_fails_before_any_write(void) {
    fake_i2c_t fake;
    seed_valid_power(&fake);
    const coffee_recovery_register_io_t io = {
        .context = &fake,
        .read_register = fake_read,
        .write_register = fake_write,
    };
    fake.aw[0x10] = 0;
    CHECK(coffee_recovery_enable_core_s3_sd_power(&io) ==
          COFFEE_RECOVERY_POWER_AW9523_ID);
    CHECK(fake.writes == 0);

    seed_valid_power(&fake);
    fake.axp[0x03] = 0;
    CHECK(coffee_recovery_enable_core_s3_sd_power(&io) ==
          COFFEE_RECOVERY_POWER_AXP2101_ID);
    CHECK(fake.writes == 0);

    seed_valid_power(&fake);
    fake.fail_reads = true;
    CHECK(coffee_recovery_enable_core_s3_sd_power(&io) ==
          COFFEE_RECOVERY_POWER_AW9523_READ);
    CHECK(fake.writes == 0);
    return 0;
}

static int test_progress_yield_boundaries(void) {
    uint32_t next = COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
    CHECK(!coffee_recovery_progress_due(65535, &next));
    CHECK(coffee_recovery_progress_due(65536, &next));
    CHECK(next == 131072);
    CHECK(!coffee_recovery_progress_due(131071, &next));
    CHECK(coffee_recovery_progress_due(131072, &next));
    CHECK(next == 196608);
    CHECK(coffee_recovery_progress_due(400000, &next));
    CHECK(next == 458752);
    CHECK(!coffee_recovery_progress_due(400001, &next));
    CHECK(!coffee_recovery_progress_due(500000, NULL));
    next = 0;
    CHECK(!coffee_recovery_progress_due(UINT32_MAX, &next));
    return 0;
}

int main(void) {
    CHECK(test_sd_power_preserves_unrelated_register_bits() == 0);
    CHECK(test_power_identity_fails_before_any_write() == 0);
    CHECK(test_progress_yield_boundaries() == 0);
    return 0;
}

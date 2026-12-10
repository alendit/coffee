/* The ESP32 MicroPython integer is signed and 32 bits wide. */
#include "brew_runtime.h"
#include <assert.h>
#include <setjmp.h>
#include <stddef.h>
#include <string.h>

typedef int32_t mp_int_t;
typedef uint32_t mp_uint_t;
typedef int32_t mp_obj_t;
#define mp_const_true INT32_MIN
#define mp_const_false (INT32_MIN + 1)
#define MP_ERROR_TEXT(s) (s)
static jmp_buf rejected;
static unsigned issued;
static mp_int_t mp_obj_get_int(mp_obj_t obj) { return obj; }
static void mp_raise_ValueError(const char *msg) { longjmp(rejected, 1); }
static void mp_raise_TypeError(const char *msg) { longjmp(rejected, 1); }
static void copy_text_arg(char *dest, size_t size, mp_obj_t arg, bool empty_ok) {
    assert(size > strlen("session"));
    strcpy(dest, "session");
}
static mp_obj_t brew_issue_command(const coffee_brew_command_t *command, uint32_t timeout) {
    assert(command->kind == COFFEE_BREW_CMD_ARM && command->owner_id == COFFEE_BREW_OWNER_ID);
    assert(strcmp(command->session_id, "session") == 0 && timeout == 500);
    ++issued;
    return 17;
}

#include "binding.inc"

int main(void) {
    mp_obj_t args[] = {0, COFFEE_BREW_OWNER_ID, 500};
    if (setjmp(rejected) != 0) return 1;
    assert(coffee_uart_brew_arm(3, args) == 17);
    const mp_obj_t invalid[] = {COFFEE_BREW_OWNER_ID + 1, -1, mp_const_true};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        args[1] = invalid[i];
        if (setjmp(rejected) == 0) {
            coffee_uart_brew_arm(3, args);
            return 1;
        }
    }
    assert(issued == 1);
}

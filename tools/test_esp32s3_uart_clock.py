#!/usr/bin/env python3
"""Compile the actual SDK UART clock check against isolated register banks."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf-root", required=True, type=Path)
    args = parser.parse_args()
    header = args.idf_root / "components/hal/esp32s3/include/hal/uart_ll.h"
    registers = args.idf_root / "components/soc/esp32s3/register/soc/system_reg.h"
    source = header.read_text()
    start = source.index("FORCE_INLINE_ATTR bool uart_ll_is_enabled(")
    function = source[start:source.index("\n}", start) + 2]
    names = set(re.findall(r"\bSYSTEM_[A-Z0-9_]+", function))
    names.update(("SYSTEM_PERIP_CLK_EN1_REG", "SYSTEM_PERIP_RST_EN1_REG"))
    definitions = []
    for name in sorted(names):
        match = re.search(r"^#define " + name + r"\s+(.+)$",
                          registers.read_text(), re.MULTILINE)
        if not match:
            raise ValueError("missing SDK register definition: " + name)
        definitions.append("#define " + name + " " + match[1])
    witness = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#define FORCE_INLINE_ATTR static inline
#define BIT(n) (1U << (n))
#define DR_REG_SYSTEM_BASE 0
static uint32_t regs[16];
#define DPORT_REG_GET_BIT(reg, mask) (regs[(reg) / 4] & (mask))
""" + "\n".join(definitions) + "\n" + function + r"""
int main(void) {
    for (unsigned port = 0; port < 3; port++) {
        unsigned bank = port == 2;
        unsigned clk = (bank ? SYSTEM_PERIP_CLK_EN1_REG : SYSTEM_PERIP_CLK_EN0_REG) / 4;
        unsigned rst = (bank ? SYSTEM_PERIP_RST_EN1_REG : SYSTEM_PERIP_RST_EN0_REG) / 4;
        unsigned bit = port == 0 ? 2 : port == 1 ? 5 : 9;
        for (unsigned opposite = 0; opposite < 2; opposite++) {
            for (unsigned i = 0; i < 16; i++) regs[i] = opposite ? UINT32_MAX : 0;
            regs[clk] = 1U << bit; regs[rst] = 0;
            assert(uart_ll_is_enabled(port));
            regs[clk] = 0;
            assert(!uart_ll_is_enabled(port));
            regs[clk] = 1U << bit; regs[rst] = 1U << bit;
            assert(!uart_ll_is_enabled(port));
        }
    }
}
"""
    with tempfile.TemporaryDirectory(prefix="coffee-uart-clock-") as directory:
        root = Path(directory)
        (root / "witness.c").write_text(witness)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        str(root / "witness.c"), "-o", str(root / "witness")], check=True)
        subprocess.run([str(root / "witness")], check=True)
    print("UART0/1/2 clock and reset register-bank witness passed")


if __name__ == "__main__":
    main()

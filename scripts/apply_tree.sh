#!/usr/bin/env bash
set -euo pipefail

KERNEL_DIR="${1:?Usage: apply_tree.sh <linux-src-dir>}"
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"

echo "Applying MT6993 mainline bringup files to $KERNEL_DIR..."
cp -rv "$REPO_DIR/files/"* "$KERNEL_DIR/"

DTS_MAKEFILE="$KERNEL_DIR/arch/arm64/boot/dts/mediatek/Makefile"
if ! grep -q "mt6993-vivo-pd2502.dtb" "$DTS_MAKEFILE"; then
    echo 'dtb-$(CONFIG_ARCH_MEDIATEK) += mt6993-vivo-pd2502.dtb' >> "$DTS_MAKEFILE"
    echo "Added mt6993-vivo-pd2502.dtb to $DTS_MAKEFILE"
fi

SOC_MAKEFILE="$KERNEL_DIR/drivers/soc/mediatek/Makefile"
if ! grep -q "mt6993_early_ramoops.o" "$SOC_MAKEFILE"; then
    echo 'obj-$(CONFIG_ARCH_MEDIATEK) += mt6993_early_ramoops.o' >> "$SOC_MAKEFILE"
    echo "Added mt6993_early_ramoops.o to $SOC_MAKEFILE"
fi

if compgen -G "$REPO_DIR/patches/*.patch" > /dev/null; then
    for p in "$REPO_DIR/patches/"*.patch; do
        echo "Applying patch: $(basename "$p")"
        git -C "$KERNEL_DIR" apply "$p"
    done
fi

echo "Injecting early_ioremap checkpoints into arch/arm64/kernel/setup.c..."
python3 - "$KERNEL_DIR/arch/arm64/kernel/setup.c" << 'PYEOF'
import sys
path = sys.argv[1]
with open(path, "r") as f:
    src = f.read()

if "mt6993_ckpt" not in src:
    helper = """
#include <asm/early_ioremap.h>
static u32 __initdata mt6993_ckpt_pos;
static __init noinline void mt6993_ckpt(const char *msg)
{
	struct { u32 sig; u32 start; u32 size; char data[4084]; } *b;
	size_t n = strlen(msg);
	b = early_memremap(0xaec00000UL, 4096);
	if (!b)
		return;
	if (mt6993_ckpt_pos == 0) {
		b->sig = 0x43474244U;
		b->start = 0;
		b->size = 0;
	}
	if (mt6993_ckpt_pos + n < sizeof(b->data)) {
		memcpy(&b->data[mt6993_ckpt_pos], msg, n);
		mt6993_ckpt_pos += n;
		b->size = mt6993_ckpt_pos;
	}
	asm volatile("dc cvac, %0" : : "r" (b) : "memory");
	asm volatile("dc cvac, %0" : : "r" (&b->data[mt6993_ckpt_pos ? mt6993_ckpt_pos - 1 : 0]) : "memory");
	dsb(sy);
	early_memunmap(b, 4096);
}
"""
    src = src.replace("void __init __no_sanitize_address setup_arch", helper + "\nvoid __init __no_sanitize_address setup_arch", 1)
    for target, label in [
        ("early_ioremap_init();", "CKPT1: early_ioremap_init\\n"),
        ("setup_machine_fdt(__fdt_pointer);", "CKPT2: setup_machine_fdt\\n"),
        ("parse_early_param();", "CKPT3: parse_early_param\\n"),
        ("arm64_memblock_init();", "CKPT4: arm64_memblock_init\\n"),
        ("paging_init();", "CKPT5: paging_init\\n"),
        ("unflatten_device_tree();", "CKPT6: unflatten_device_tree\\n"),
        ("psci_dt_init();", "CKPT7: psci_dt_init\\n"),
    ]:
        if target in src:
            src = src.replace(target, f'{target}\n\tmt6993_ckpt("{label}");', 1)
        else:
            print(f"WARNING: {target} not found in setup.c")
    with open(path, "w") as f:
        f.write(src)
    print("Injected mt6993_ckpt into arch/arm64/kernel/setup.c")
PYEOF

echo "Done."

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
#include <asm/vectors.h>
static __init noinline void mt6993_ckpt(const char *msg)
{
	struct { u32 sig; u32 start; u32 size; char data[4084]; } *b;
	size_t n = strlen(msg);
	u32 pos;
	b = early_memremap(0xaec0f000UL, 4096);
	if (!b)
		return;
	if (b->sig != 0x43474244U) {
		b->sig = 0x43474244U;
		b->start = 0;
		b->size = 0;
	}
	if (b->start != 0 || b->size >= sizeof(b->data)) {
		early_memunmap(b, 4096);
		return;
	}
	pos = b->size;
	if (pos + n < sizeof(b->data)) {
		memcpy(&b->data[pos], msg, n);
		b->size = pos + n;
		asm volatile("dc cvac, %0" : : "r" (&b->data[pos]) : "memory");
		if (n > 1)
			asm volatile("dc cvac, %0" : : "r" (&b->data[pos + n - 1]) : "memory");
	}
	asm volatile("dc cvac, %0" : : "r" (b) : "memory");
	dsb(sy);
	early_memunmap(b, 4096);
}
"""
    src = src.replace("void __init __no_sanitize_address setup_arch", helper + "\nvoid __init __no_sanitize_address setup_arch", 1)
    for target, call in [
        ("early_ioremap_init();", 'mt6993_ckpt("CKPT1: early_ioremap_init\\n");'),
        ("setup_machine_fdt(__fdt_pointer);", 'mt6993_ckpt("CKPT2: setup_machine_fdt\\n");'),
        ("parse_early_param();", 'pr_info("CKPT3: parse_early_param\\n");'),
        ("arm64_memblock_init();", 'pr_info("CKPT4: arm64_memblock_init\\n");'),
        ("paging_init();", 'pr_info("CKPT5: paging_init\\n");'),
        ("local_daif_restore(DAIF_PROCCTX_NOIRQ);", 'write_sysreg((u64)vectors, vbar_el1);\n\tisb();\n\tlocal_daif_restore(DAIF_PROCCTX_NOIRQ);'),
    ]:
        if target in src:
            if "local_daif_restore" in target:
                src = src.replace(target, call, 1)
            else:
                src = src.replace(target, f"{target}\n\t{call}", 1)
        else:
            print(f"WARNING: {target} not found in setup.c")
    with open(path, "w") as f:
        f.write(src)
    print("Injected mt6993_ckpt into arch/arm64/kernel/setup.c")
PYEOF

echo "Done."

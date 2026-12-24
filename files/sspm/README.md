# SSPM client

SSPM is the power management processor of the MT6993. The bootloader starts it. This module says hello
over SCMI, gives it shared memory and the time, and checks every 10 seconds that it still answers.
Its log can be read from `/sys/kernel/debug/mt6993_sspm/log`. No power feature uses it yet.

Written from MediaTek's GPL-2.0 `sspm`, `tinysys-scmi` and `mtk-mbox-mailbox` drivers.

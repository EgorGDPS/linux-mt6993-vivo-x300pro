# Who configures Wi-Fi memory on the PD2502

Both local LK images have SHA-256 150c8d00c45e8419cc52a4578669947609fe1a2a3a2856971380f2e1e0c0b07c. The analysis below refers to the executable after its 512-byte header. It uses the local images, stock device tree and selected records from the Linux boot log.

LK parses the emi-mpu-region triples in connsys_load_emi_settings. The first triple covers layout entry 0 and uses MPU region 62. The Linux boot log showed the first range starting at 0xea000000 and ending at 0xeac00000, exclusive. Its 12 MiB length agrees with the Wi-Fi reservation. The log index MPU[0] identifies the first triple.

The platform_load_connsys loop calls the region helper at offset 0x51ad4 before printing each range. The platform selector returns 2 in these images, selecting the secure monitor path. The helper does not check the monitor's result on that path. The subsequent address log establishes that LK attempted configuration. It cannot prove which permissions were effective.

The successful conninfra_smc_set_emi_addr record refers to a separate operation. The stock emi-region-to-atf property selects entries 1 through 7. Their combined length matches the logged 0x630000 and their start immediately follows the Wi-Fi allocation. This success cannot validate region 62. Both MPU callbacks in the shipping Android Wi-Fi module return immediately.

A USB boot reported BR_USB and lacked Wi-Fi reservations in the available log. Linux used its 8 MiB fallback. No radio probe was attempted on that boot. Missing records do not establish whether LK omitted initialization or whether the log was incomplete. Earlier timeouts on verified 25 MiB boots remain unexplained.

The offline script emi-owner/check-layout.py in the downstream workspace reconstructs both stock layouts. Pass the filtered output of log-select.py to compare one boot. No access controls or firmware settings were changed.

After a warm slot B boot the verifier matched all five MPU ranges and the separate ATF length. The retained filtered record is emi-owner/linux-layout.txt.

# Hardware video

Encoder and decoder of the MT6993 as normal V4L2 devices (stateful, memory to memory), for GStreamer and ffmpeg.

| Module | What it does |
|---|---|
| `mt6993-dvfsrc` | starts DVFSRC, the hardware that sets core voltage and memory speed of the whole phone; load it first |
| `mt6993-vcp` | starts VCP, the helper processor with the video firmware, with its memory unit and messages; once per boot, cannot be unloaded |
| `mt6993-vcodec` | the two video devices |

The bootloader leaves the firmware in memory, no file is needed. The boot service is `pmos/video/mt6993-video.initd`.

- **Decoder:** H.264, HEVC (8 and 10 bit), VP9, AV1 to NV12 or P010. 1080p H.264: about 160 pictures a second.
- **Encoder:** H.264, HEVC from NV12, NV21, I420. 1080p: about 110 (H.264) and 130 (HEVC) pictures a second, 4K 60.

Decoded pictures were compared with those of the CPU and are identical. Also tested: both at once, a new picture size within a
stream, killed programs, sleep in the middle of it, four minutes without a pause (47 °C). Only at EL2.

## Memory speed

Without DVFSRC memory stays slow (9.7 GB/s copied by four cores) and the encoder at 250 of 832 MHz. Hardware blocks raise the level
themselves, programs do not, so there is a floor: `/sys/module/mt6993_dvfsrc/parameters/floor`, at boot from `/etc/conf.d/mt6993-video`.

| floor | memory copy |
|---|---|
| `0x2001`, Android at rest | 13.9 GB/s |
| `0x4013`, default | 18 GB/s |
| `0x6014` | 21 GB/s |
| `0x8045` | 25 GB/s |

Bits 12-15 are the memory level (0-10), 4-6 the core voltage (0-5), 0-3 the memory controller (0-5). In sleep it goes down to `0x2001`.
What a higher floor costs in battery is not measured.

## Known problems

- **Green picture in GTK programs:** Mesa 26.3 reads NV12 as zeros on the Mali-G1 when both planes are imported as one image, also from memory
  that has nothing to do with this driver. So the decoder does not share its pictures with the GPU, and programs copy each one instead.
  `share=1` (parameter of `mt6993-vcodec`) allows sharing again, for a Mesa without this fault.
- **Firefox decodes on the CPU:** it wants DRM PRIME pictures from ffmpeg's V4L2 decoders, which only patched ffmpeg versions give.
- ffmpeg knows no 10-bit format for such decoders and gets 8 bits.
- ffmpeg sometimes aborts at the end of a file (`Assertion pkt failed`), about 1 time in 50. That is in ffmpeg; GStreamer is not affected.
- If VCP crashes, video works again only after a restart.

Written from MediaTek's GPL-2.0 `mtk-vcodec` and `vcp` drivers and from what the phone's own modules do.

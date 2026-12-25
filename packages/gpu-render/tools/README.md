# venus probes

Diagnostics for the msm8916 venus codec (`/dev/video1` = encoder,
`/dev/video0` = decoder).  Not installed by the package.

    aarch64-openwrt-linux-musl-gcc -O2 -o venus-probe tools/venus-probe.c
    aarch64-openwrt-linux-musl-gcc -O2 -o venus-enc   tools/venus-enc.c

- `venus-probe` only queries capabilities/formats (read-only, safe).
- `venus-enc` encodes one NV12 frame to H.264 and writes Annex-B.

Findings on MF32L_CT 20221129 / kernel 6.12.112:

- OUTPUT (raw) accepts **NV12 only**, 96x64 .. 1920x1920.
- CAPTURE (coded) offers **H264, VP8, MPEG-4 part 2, H.263** — no MJPEG,
  so a browser needs `<video>` + H.264 (fMP4/MSE), not `<img>`.
- The driver allocates **5 buffers** for the output queue even when 2 are
  requested; size any buffer table for that or the V4L2 structs get clobbered.
- NV12 arrives as a **single plane** whose `sizeimage` is `W*H*3/2` plus
  padding (640x480 -> 462848).
- Encoded heights are rounded up to a multiple of 16: 640x480 stays 480,
  1280x720 comes out as 1280x**736**, 1920x1080 as 1920x**1088**.

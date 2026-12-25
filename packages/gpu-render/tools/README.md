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

## venus-dmabuf.c — zero-copy input (verified 2026-12-25)

`venus-dmabuf out.h264 [W] [H]` clears an NV12 frame **on the GPU** straight into
the buffer venus encodes from.  `RESULT: ZERO-COPY OK` means no CPU touched a
pixel: 640x480 -> 1257 B, 1280x720 -> 5726 B (flat frames, so tiny).

Three things had to be established the hard way:

1. **The driver cannot allocate for us.**  `VIDIOC_EXPBUF` on a `REQBUFS(MMAP)`
   queue does work and yields a real dmabuf fd, but handing that same buffer
   back with `V4L2_MEMORY_DMABUF` fails with `EINVAL` — VB2 keeps one memory
   type per queue.  The GPU must own the allocation and the queue must be
   created with `REQBUFS(DMABUF)` from the start.
2. **A linear R8 BO of `pitch x (H*3/2)` is exactly an NV12 frame.**  venus
   asked for `bytesperline=640, sizeimage=462848`; `gbm_bo_create(640, 724,
   GBM_FORMAT_R8, LINEAR|RENDERING)` returned stride 640, size 463360 — stride
   matched, size covered the padding.  Always check stride == bytesperline and
   fail loudly if not.
3. **NV12 has to be rendered as two views of one fd.**  Mesa cannot render NV12
   as a single target, so the same dmabuf is imported twice:
   `DRM_FORMAT_R8` at offset 0 for luma and `DRM_FORMAT_GR88` at offset
   `pitch*H` for interleaved chroma.  `DRM_FORMAT_RG88` is rejected with
   `EGL_BAD_MATCH` (0x3009); `GR88` is accepted and writes U into byte 0, V into
   byte 1 — exactly the NV12 order.

Verified layout check (GPU wrote, CPU only read back to confirm):
`Y[0]=64, Y[mid]=64, UV[0]=128, UV[1]=192` for clear values Y=64 U=128 V=192.

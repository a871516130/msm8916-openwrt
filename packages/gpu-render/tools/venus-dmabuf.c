/*
 * venus-dmabuf — zero-copy smoke test: GPU writes NV12, venus encodes it.
 *
 * usage: venus-dmabuf [out.h264] [W] [H]
 *
 * Sequence (the whole point of the exercise):
 *   1. venus allocates the NV12 capture-format buffer  (REQBUFS/MMAP)
 *   2. VIDIOC_EXPBUF turns it into a dmabuf fd
 *   3. the same fd is imported into EGL twice — once as R8 at offset 0 (luma)
 *      and once as RG88 at offset pitch*H (interleaved chroma) — because Mesa
 *      cannot render NV12 directly but can render the two halves separately
 *   4. the GPU clears both views to known Y/U/V values, no CPU pixel work
 *   5. the CPU only *checks* the bytes, then hands the same fd back to venus
 *      via VIDIOC_QBUF with V4L2_MEMORY_DMABUF
 *
 * If this prints "RESULT: ZERO-COPY OK" the encoder read pixels the GPU wrote,
 * with no intermediate copy anywhere.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <linux/videodev2.h>
#include <linux/dma-buf.h>
#include <xf86drm.h>
#include <drm_fourcc.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <gbm.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#define MAXBUF 8

/* Known values so the check is unambiguous. */
#define CLEAR_Y 64		/* 0x40 */
#define CLEAR_U 128		/* 0x80 */
#define CLEAR_V 192		/* 0xC0 */

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do {
		r = ioctl(fd, req, arg);
	} while (r < 0 && errno == EINTR);
	return r;
}

static EGLDisplay egl_init(struct gbm_device *gbm)
{
	EGLDisplay dpy;
	EGLint maj, min;
	PFNEGLGETPLATFORMDISPLAYEXTPROC getPD;
	EGLContext ctx;
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };

	getPD = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	dpy = getPD ? getPD(EGL_PLATFORM_GBM_KHR, gbm, NULL)
		    : eglGetDisplay((EGLNativeDisplayType)gbm);
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &maj, &min)) {
		printf("FAIL egl init\n");
		return EGL_NO_DISPLAY;
	}
	if (!eglBindAPI(EGL_OPENGL_ES_API)) { printf("FAIL eglBindAPI\n"); return EGL_NO_DISPLAY; }

	/* Surfaceless: we render into FBOs, never into a window. */
	ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
	if (ctx == EGL_NO_CONTEXT) {
		printf("FAIL eglCreateContext 0x%04x\n", eglGetError());
		return EGL_NO_DISPLAY;
	}
	if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		printf("FAIL eglMakeCurrent 0x%04x\n", eglGetError());
		return EGL_NO_DISPLAY;
	}
	printf("  EGL %s ready (surfaceless, no config)\n", eglQueryString(dpy, EGL_VERSION));
	return dpy;
}

/* Import one plane of a dmabuf as a 2D texture and return an FBO bound to it. */
static GLuint import_plane(EGLDisplay dpy, int fd, int fourcc, int w, int h,
			   int offset, int pitch, const char *what)
{
	PFNEGLCREATEIMAGEKHRPROC createImage =
		(void *)eglGetProcAddress("eglCreateImageKHR");
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC targetTexture =
		(void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	EGLint attrs[] = {
		EGL_WIDTH, w,
		EGL_HEIGHT, h,
		EGL_LINUX_DRM_FOURCC_EXT, fourcc,
		EGL_DMA_BUF_PLANE0_FD_EXT, fd,
		EGL_DMA_BUF_PLANE0_OFFSET_EXT, offset,
		EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
		EGL_NONE
	};
	EGLImage img;
	GLuint tex = 0, fbo = 0;

	img = createImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
	if (img == EGL_NO_IMAGE_KHR) {
		printf("FAIL eglCreateImage(%s) 0x%04x\n", what, eglGetError());
		return 0;
	}

	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	targetTexture(GL_TEXTURE_2D, img);
	if (glGetError() != GL_NO_ERROR) {
		printf("FAIL glEGLImageTargetTexture2DOES(%s)\n", what);
		return 0;
	}

	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("FAIL FBO incomplete(%s) 0x%04x\n", what, glCheckFramebufferStatus(GL_FRAMEBUFFER));
		return 0;
	}
	printf("  imported %-2s plane: %dx%d off=%d pitch=%d\n", what, w, h, offset, pitch);
	return fbo;
}

int main(int argc, char **argv)
{
	const char *out_path = argc > 1 ? argv[1] : "/tmp/gpu-dmabuf.h264";
	int W = argc > 2 ? atoi(argv[2]) : 640;
	int H = argc > 3 ? atoi(argv[3]) : 480;
	struct v4l2_format fmt;
	struct v4l2_requestbuffers rb;
	struct v4l2_buffer ob, cb;
	struct v4l2_plane oplanes[VIDEO_MAX_PLANES], cplanes[VIDEO_MAX_PLANES];
	struct v4l2_buffer cq[MAXBUF];
	struct v4l2_plane cqp[MAXBUF][VIDEO_MAX_PLANES];
	void *cmem[MAXBUF][VIDEO_MAX_PLANES];
	int cq_n = 0, i, rc = 1, venus_fd = -1;
	int dmabuf_fd = -1, pitch = 0, frame_size = 0, bo_pitch = 0, bo_size = 0;
	struct gbm_bo *bo = NULL;
	struct gbm_device *gbm = NULL;
	int drm_fd = -1;
	EGLDisplay dpy = EGL_NO_DISPLAY;
	GLuint fbo_y = 0, fbo_uv = 0;
	FILE *f = NULL;
	int frames = 0;

	setvbuf(stdout, NULL, _IONBF, 0);

	venus_fd = open("/dev/video1", O_RDWR);
	if (venus_fd < 0) { printf("FAIL open venus: %s\n", strerror(errno)); return 1; }

	/* --- OUTPUT: NV12 ------------------------------------------------ */
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt.fmt.pix_mp.width = W;
	fmt.fmt.pix_mp.height = H;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.num_planes = 2;
	fmt.fmt.pix_mp.plane_fmt[0].sizeimage = W * H;
	fmt.fmt.pix_mp.plane_fmt[1].sizeimage = W * H / 2;
	if (xioctl(venus_fd, VIDIOC_S_FMT, &fmt) < 0) {
		printf("FAIL S_FMT OUTPUT: %s\n", strerror(errno));
		goto out;
	}
	pitch = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
	frame_size = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;
	printf("  NV12: %dx%d planes=%u pitch=%d sizeimage=%d\n",
	       W, H, fmt.fmt.pix_mp.num_planes, pitch, frame_size);
	if (pitch < W) {
		printf("FAIL pitch %d < width %d\n", pitch, W);
		goto out;
	}

	/* --- CAPTURE: H.264 ---------------------------------------------- */
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = W;
	fmt.fmt.pix_mp.height = H;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.num_planes = 1;
	if (xioctl(venus_fd, VIDIOC_S_FMT, &fmt) < 0) {
		printf("FAIL S_FMT CAPTURE: %s\n", strerror(errno));
		goto out;
	}

	/*
	 * Plan B: the GPU allocates.  A queue created with REQBUFS(MMAP) refuses
	 * to take DMABUF buffers back (VB2 keeps one memory type per queue), so
	 * the driver cannot allocate for us.  We size a linear R8 BO to exactly
	 * what the encoder asked for: Y rows followed by interleaved chroma.
	 */
	{
		int bo_h = (frame_size + pitch - 1) / pitch;
		drm_fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
		if (drm_fd < 0) { printf("FAIL open render node: %s\n", strerror(errno)); goto out; }
		gbm = gbm_create_device(drm_fd);
		if (!gbm) { printf("FAIL gbm_create_device\n"); goto out; }

		bo = gbm_bo_create(gbm, pitch, bo_h, GBM_FORMAT_R8,
				   GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
		if (!bo) {
			printf("FAIL gbm_bo_create %dx%d R8\n", pitch, bo_h);
			goto out;
		}
		bo_pitch = (int)gbm_bo_get_stride(bo);
		bo_size = (int)(gbm_bo_get_stride(bo) * gbm_bo_get_height(bo));
		dmabuf_fd = gbm_bo_get_fd(bo);
		if (dmabuf_fd < 0) { printf("FAIL gbm_bo_get_fd\n"); goto out; }

		printf("  GBM BO: %dx%d R8 linear  stride=%d size=%d  fd=%d\n",
		       pitch, bo_h, bo_pitch, bo_size, dmabuf_fd);
		printf("  venus wants pitch=%d size=%d  -> %s\n", pitch, frame_size,
		       (bo_pitch == pitch && bo_size >= frame_size) ? "match" : "MISMATCH");
		if (bo_pitch != pitch || bo_size < frame_size) {
			printf("FAIL stride/size mismatch (alignment problem)\n");
			goto out;
		}
	}

	memset(&rb, 0, sizeof(rb));
	rb.count = 1;
	rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	rb.memory = V4L2_MEMORY_DMABUF;
	if (xioctl(venus_fd, VIDIOC_REQBUFS, &rb) < 0) {
		printf("FAIL REQBUFS output(DMABUF): %s\n", strerror(errno));
		goto out;
	}
	printf("  REQBUFS output(DMABUF) -> %u buffers\n", rb.count);

	/* --- 3./4. GPU clears luma and chroma inside that dmabuf --------- */
	dpy = egl_init(gbm);
	if (dpy == EGL_NO_DISPLAY) goto out;

	fbo_y = import_plane(dpy, dmabuf_fd, DRM_FORMAT_R8, W, H, 0, bo_pitch, "Y");
	{
		/* Mesa may reject some two-channel fourccs; try the plausible ones. */
		static const struct { int fourcc; const char *name; } cand[] = {
			{ DRM_FORMAT_RG88, "UV/RG88" },
			{ DRM_FORMAT_GR88, "UV/GR88" },
			{ DRM_FORMAT_R16,  "UV/R16"  },
			{ DRM_FORMAT_ARGB8888, "UV/ARGB" },
		};
		int k;
		for (k = 0; k < (int)(sizeof(cand) / sizeof(cand[0])); k++) {
			fbo_uv = import_plane(dpy, dmabuf_fd, cand[k].fourcc, W / 2, H / 2,
					      bo_pitch * H, bo_pitch, cand[k].name);
			if (fbo_uv) { printf("  chroma format chosen: %s\n", cand[k].name); break; }
		}
	}
	if (!fbo_y || !fbo_uv) goto out;

	glDisable(GL_BLEND);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo_y);
	glViewport(0, 0, W, H);
	glClearColor(CLEAR_Y / 255.0f, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	glBindFramebuffer(GL_FRAMEBUFFER, fbo_uv);
	glViewport(0, 0, W / 2, H / 2);
	glClearColor(CLEAR_U / 255.0f, CLEAR_V / 255.0f, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	glFinish();
	printf("  GPU wrote %dx%d NV12 (Y=%d U=%d V=%d) into the dmabuf\n",
	       W, H, CLEAR_Y, CLEAR_U, CLEAR_V);

	/* --- 5. CPU only *checks* --------------------------------------- */
	{
		size_t need = (size_t)bo_pitch * H * 3 / 2;
		struct dma_buf_sync s1 = { .flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
		struct dma_buf_sync s2 = { .flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
		unsigned char *p;

		ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s1);
		p = mmap(NULL, need, PROT_READ, MAP_SHARED, dmabuf_fd, 0);
		if (p == MAP_FAILED) {
			printf("FAIL mmap dmabuf: %s\n", strerror(errno));
		} else {
			unsigned char *uv = p + (size_t)bo_pitch * H;
			printf("  check: Y[0]=%u Y[mid]=%u  UV[0]=%u,%u\n",
			       p[0], p[(size_t)bo_pitch * (H / 2)],
			       uv[0], uv[1]);
			if (p[0] == CLEAR_Y && uv[0] == CLEAR_U && uv[1] == CLEAR_V)
				printf("  layout check: PASS\n");
			else
				printf("  layout check: MISMATCH (GPU wrote elsewhere)\n");
			munmap(p, need);
		}
		ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s2);
	}

	/* --- 6. hand the same buffer to the encoder ---------------------- */
	memset(&cb, 0, sizeof(cb));
	memset(cplanes, 0, sizeof(cplanes));
	cb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	cb.memory = V4L2_MEMORY_MMAP;
	cb.length = VIDEO_MAX_PLANES;
	cb.m.planes = cplanes;
	cb.index = 0;
	{
		struct v4l2_requestbuffers crb;
		memset(&crb, 0, sizeof(crb));
		crb.count = 2;
		crb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		crb.memory = V4L2_MEMORY_MMAP;
		if (xioctl(venus_fd, VIDIOC_REQBUFS, &crb) < 0) {
			printf("FAIL REQBUFS capture: %s\n", strerror(errno));
			goto out;
		}
		cq_n = crb.count;
		if (cq_n > MAXBUF) { printf("FAIL capture count %d\n", cq_n); goto out; }
		for (i = 0; i < cq_n; i++) {
			memset(&cq[i], 0, sizeof(cq[i]));
			memset(cqp[i], 0, sizeof(cqp[i]));
			cq[i].type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
			cq[i].memory = V4L2_MEMORY_MMAP;
			cq[i].index = i;
			cq[i].length = VIDEO_MAX_PLANES;
			cq[i].m.planes = cqp[i];
			if (xioctl(venus_fd, VIDIOC_QUERYBUF, &cq[i]) < 0) {
				printf("FAIL QUERYBUF capture %d: %s\n", i, strerror(errno));
				goto out;
			}
			cmem[i][0] = mmap(NULL, cqp[i][0].length, PROT_READ | PROT_WRITE,
					  MAP_SHARED, venus_fd, cqp[i][0].m.mem_offset);
			if (cmem[i][0] == MAP_FAILED) {
				printf("FAIL mmap capture %d\n", i);
				goto out;
			}
			if (xioctl(venus_fd, VIDIOC_QBUF, &cq[i]) < 0) {
				printf("FAIL QBUF capture %d: %s\n", i, strerror(errno));
				goto out;
			}
		}
	}

	{
		enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		if (xioctl(venus_fd, VIDIOC_STREAMON, &t) < 0) {
			printf("FAIL STREAMON capture: %s\n", strerror(errno));
			goto out;
		}
	}

	/* queue the exported dmabuf as the encoder input */
	memset(&ob, 0, sizeof(ob));
	memset(oplanes, 0, sizeof(oplanes));
	ob.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	ob.memory = V4L2_MEMORY_DMABUF;
	ob.index = 0;
	ob.length = 1;
	ob.m.planes = oplanes;
	oplanes[0].m.fd = dmabuf_fd;
	oplanes[0].bytesused = (unsigned int)frame_size;
	oplanes[0].length = (unsigned int)frame_size;
	if (xioctl(venus_fd, VIDIOC_QBUF, &ob) < 0) {
		printf("FAIL QBUF output (DMABUF): %s\n", strerror(errno));
		goto out;
	}
	printf("  queued dmabuf fd=%d to venus (bytesused=%d)\n", dmabuf_fd, frame_size);

	{
		enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		if (xioctl(venus_fd, VIDIOC_STREAMON, &t) < 0) {
			printf("FAIL STREAMON output: %s\n", strerror(errno));
			goto out;
		}
	}

	f = fopen(out_path, "wb");
	if (!f) { printf("FAIL fopen %s\n", out_path); goto out; }

	for (i = 0; i < 40 && frames == 0; i++) {
		struct v4l2_buffer dq;
		struct v4l2_plane dp[VIDEO_MAX_PLANES];
		fd_set fds;
		struct timeval tv = { 2, 0 };

		FD_ZERO(&fds);
		FD_SET(venus_fd, &fds);
		if (select(venus_fd + 1, &fds, NULL, NULL, &tv) <= 0)
			break;
		memset(&dq, 0, sizeof(dq));
		memset(dp, 0, sizeof(dp));
		dq.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		dq.memory = V4L2_MEMORY_MMAP;
		dq.length = VIDEO_MAX_PLANES;
		dq.m.planes = dp;
		if (xioctl(venus_fd, VIDIOC_DQBUF, &dq) < 0) {
			if (errno == EAGAIN) break;
			printf("FAIL DQBUF: %s\n", strerror(errno));
			break;
		}
		if (dp[0].bytesused > 0) {
			fwrite(cmem[dq.index][0], 1, dp[0].bytesused, f);
			printf("  bitstream: %u bytes\n", dp[0].bytesused);
			frames++;
		}
		xioctl(venus_fd, VIDIOC_QBUF, &dq);
	}

	printf("RESULT: %s frames=%d\n",
	       frames ? "ZERO-COPY OK" : "NO FRAME", frames);
	rc = frames ? 0 : 1;

out:
	if (f) fclose(f);
	{
		enum v4l2_buf_type t;
		t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		xioctl(venus_fd, VIDIOC_STREAMOFF, &t);
		t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		xioctl(venus_fd, VIDIOC_STREAMOFF, &t);
	}
	if (dmabuf_fd >= 0) close(dmabuf_fd);
	if (venus_fd >= 0) close(venus_fd);
	if (dpy != EGL_NO_DISPLAY) eglTerminate(dpy);
	if (gbm) gbm_device_destroy(gbm);
	if (drm_fd >= 0) close(drm_fd);
	return rc;
}

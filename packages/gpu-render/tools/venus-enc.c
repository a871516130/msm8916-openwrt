/*
 * venus-enc — encode one NV12 frame to H.264 with the msm8916 venus encoder.
 *
 * usage: venus-enc out.h264 [width] [height] [bitrate]
 *
 * This is the first half of the zero-copy plan: prove that /dev/video1 really
 * produces a valid bitstream.  The frame is synthesised in system memory for
 * now; once this works the same queue can take a dmabuf from the GPU.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <linux/videodev2.h>

#define MAXBUF 8

struct q {
	struct v4l2_buffer buf[MAXBUF];
	struct v4l2_plane planes[MAXBUF][VIDEO_MAX_PLANES];
	void *mem[MAXBUF][VIDEO_MAX_PLANES];
	int nbuf;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do {
		r = ioctl(fd, req, arg);
	} while (r < 0 && errno == EINTR);
	return r;
}

static int reqbufs_mmap(int fd, struct q *q, unsigned int type, int count,
			unsigned int *sizeimage_out)
{
	struct v4l2_requestbuffers rb;
	int i, p;

	memset(&rb, 0, sizeof(rb));
	rb.count = count;
	rb.type = type;
	rb.memory = V4L2_MEMORY_MMAP;
	if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0) {
		printf("FAIL REQBUFS type=%u: %s\n", type, strerror(errno));
		return -1;
	}
	if (rb.count > MAXBUF) {
		printf("FAIL driver wants %u buffers, MAXBUF=%d\n", rb.count, MAXBUF);
		return -1;
	}
	q->nbuf = rb.count;
	for (i = 0; i < q->nbuf; i++) {
		memset(&q->buf[i], 0, sizeof(q->buf[i]));
		q->buf[i].type = type;
		q->buf[i].memory = V4L2_MEMORY_MMAP;
		q->buf[i].index = i;
		q->buf[i].length = VIDEO_MAX_PLANES;
		q->buf[i].m.planes = q->planes[i];
		if (xioctl(fd, VIDIOC_QUERYBUF, &q->buf[i]) < 0) {
			printf("FAIL QUERYBUF %u[%d]: %s\n", type, i, strerror(errno));
			return -1;
		}
		for (p = 0; p < q->buf[i].length; p++) {
			q->mem[i][p] = mmap(NULL, q->planes[i][p].length,
					    PROT_READ | PROT_WRITE, MAP_SHARED, fd,
					    q->planes[i][p].m.mem_offset);
			if (q->mem[i][p] == MAP_FAILED) {
				printf("FAIL mmap %u[%d][%d]: %s\n", type, i, p,
				       strerror(errno));
				return -1;
			}
			if (sizeimage_out && *sizeimage_out == 0)
				*sizeimage_out = q->planes[i][p].length;
		}
	}
	return 0;
}

/* fill NV12: horizontal gradient luma + constant chroma */
static void fill_nv12(unsigned char *y_plane, unsigned char *uv_plane, int W, int H)
{
	int x, y;

	for (y = 0; y < H; y++)
		for (x = 0; x < W; x++)
			y_plane[y * W + x] = (x * 255) / (W - 1);

	for (y = 0; y < H / 2; y++)
		for (x = 0; x < W / 2; x++) {
			uv_plane[y * W + x * 2 + 0] = 128;	/* U */
			uv_plane[y * W + x * 2 + 1] = 64;	/* V */
		}
}

int main(int argc, char **argv)
{
	const char *out_path = argc > 1 ? argv[1] : "/tmp/out.h264";
	int W = argc > 2 ? atoi(argv[2]) : 640;
	int H = argc > 3 ? atoi(argv[3]) : 480;
	int bitrate = argc > 4 ? atoi(argv[4]) : 2000000;
	struct v4l2_format fmt;
	struct q outq, capq;
	int fd, i, rc = 1;
	unsigned int cap_size = 0;
	FILE *f = NULL;
	struct timeval tv;
	fd_set fds;
	int frames = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	memset(&outq, 0, sizeof(outq));
	memset(&capq, 0, sizeof(capq));

	fd = open("/dev/video1", O_RDWR);
	if (fd < 0) {
		printf("FAIL open: %s\n", strerror(errno));
		return 1;
	}

	/* OUTPUT: NV12 */
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	fmt.fmt.pix_mp.width = W;
	fmt.fmt.pix_mp.height = H;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.num_planes = 2;
	fmt.fmt.pix_mp.plane_fmt[0].sizeimage = W * H;
	fmt.fmt.pix_mp.plane_fmt[1].sizeimage = W * H / 2;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
		printf("FAIL S_FMT OUTPUT: %s\n", strerror(errno));
		goto out;
	}
	printf("  output planes=%u plane0=%u plane1=%u\n", fmt.fmt.pix_mp.num_planes,
	       fmt.fmt.pix_mp.plane_fmt[0].sizeimage,
	       fmt.fmt.pix_mp.plane_fmt[1].sizeimage);

	printf("  [step] S_FMT CAPTURE\n");
	/* CAPTURE: H.264 */
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = W;
	fmt.fmt.pix_mp.height = H;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.num_planes = 1;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
		printf("FAIL S_FMT CAPTURE: %s\n", strerror(errno));
		goto out;
	}
	cap_size = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;
	printf("  capture sizeimage=%u\n", cap_size);

	if (bitrate > 0) {
		struct v4l2_ext_control ec;
		struct v4l2_ext_controls ecs;
		memset(&ec, 0, sizeof(ec));
		memset(&ecs, 0, sizeof(ecs));
		ec.id = V4L2_CID_MPEG_VIDEO_BITRATE;
		ec.value = bitrate;
		ecs.which = V4L2_CTRL_CLASS_MPEG;
		ecs.count = 1;
		ecs.controls = &ec;
		if (xioctl(fd, VIDIOC_S_EXT_CTRLS, &ecs) < 0)
			printf("  (bitrate control rejected: %s)\n", strerror(errno));
	}

	printf("  [step] REQBUFS output\n");
	if (reqbufs_mmap(fd, &outq, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, 2, NULL) < 0)
		goto out;
	printf("  [step] REQBUFS capture\n");
	if (reqbufs_mmap(fd, &capq, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, 2, &cap_size) < 0)
		goto out;

	printf("  [step] QBUF capture x%d\n", capq.nbuf);
	for (i = 0; i < capq.nbuf; i++)
		if (xioctl(fd, VIDIOC_QBUF, &capq.buf[i]) < 0) {
			printf("FAIL QBUF capture %d: %s\n", i, strerror(errno));
			goto out;
		}

	printf("  [step] STREAMON capture\n");
	{
		enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		if (xioctl(fd, VIDIOC_STREAMON, &t) < 0) {
			printf("FAIL STREAMON capture: %s\n", strerror(errno));
			goto out;
		}
	}

	/* queue one raw frame, honouring whatever plane layout the driver chose */
	{
		unsigned char *frame = malloc((size_t)W * H * 3 / 2);
		unsigned int drv_np = outq.buf[0].length;
		int np = outq.mem[0][1] ? 2 : 1;

		printf("  layout: driver_planes=%u mapped=%d plane0_len=%u plane1_len=%u\n",
		       drv_np, np, outq.planes[0][0].length,
		       np > 1 ? outq.planes[0][1].length : 0);

		if (!frame) {
			printf("FAIL malloc\n");
			goto out;
		}
		fill_nv12(frame, frame + (size_t)W * H, W, H);

		memset(&outq.buf[0], 0, sizeof(outq.buf[0]));
		outq.buf[0].type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		outq.buf[0].memory = V4L2_MEMORY_MMAP;
		outq.buf[0].index = 0;
		outq.buf[0].length = (unsigned int)np;
		outq.buf[0].m.planes = outq.planes[0];

		if (np < 2) {
			memcpy(outq.mem[0][0], frame, (size_t)W * H * 3 / 2);
			outq.buf[0].m.planes[0].bytesused = W * H * 3 / 2;
		} else {
			memcpy(outq.mem[0][0], frame, (size_t)W * H);
			memcpy(outq.mem[0][1], frame + (size_t)W * H, (size_t)W * H / 2);
			outq.buf[0].m.planes[0].bytesused = W * H;
			outq.buf[0].m.planes[1].bytesused = W * H / 2;
		}
		free(frame);
		printf("  queued frame: %d plane(s)\n", np);
	}
	if (xioctl(fd, VIDIOC_QBUF, &outq.buf[0]) < 0) {
		printf("FAIL QBUF output: %s\n", strerror(errno));
		goto out;
	}

	{
		enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		if (xioctl(fd, VIDIOC_STREAMON, &t) < 0) {
			printf("FAIL STREAMON output: %s\n", strerror(errno));
			goto out;
		}
	}

	f = fopen(out_path, "wb");
	if (!f) {
		printf("FAIL open %s\n", out_path);
		goto out;
	}

	/* drain the coded buffers until the encoder goes quiet */
	for (i = 0; i < 30; i++) {
		struct v4l2_buffer cb;
		struct v4l2_plane cplanes[VIDEO_MAX_PLANES];

		FD_ZERO(&fds);
		FD_SET(fd, &fds);
		tv.tv_sec = 2;
		tv.tv_usec = 0;
		if (select(fd + 1, &fds, NULL, NULL, &tv) <= 0)
			break;

		memset(&cb, 0, sizeof(cb));
		memset(cplanes, 0, sizeof(cplanes));
		cb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		cb.memory = V4L2_MEMORY_MMAP;
		cb.length = VIDEO_MAX_PLANES;
		cb.m.planes = cplanes;
		if (xioctl(fd, VIDIOC_DQBUF, &cb) < 0) {
			if (errno == EAGAIN)
				break;
			printf("FAIL DQBUF capture: %s\n", strerror(errno));
			break;
		}
		if (cplanes[0].bytesused > 0) {
			fwrite(capq.mem[cb.index][0], 1, cplanes[0].bytesused, f);
			printf("  frame %d: %u bytes\n", frames, cplanes[0].bytesused);
			frames++;
		}
		xioctl(fd, VIDIOC_QBUF, &cb);
		if (frames > 0)
			break;	/* one frame is enough for the smoke test */
	}

	printf("RESULT: %s frames=%d\n", frames ? "ENCODE OK" : "NO FRAME", frames);
	rc = frames ? 0 : 1;

out:
	if (f) fclose(f);
	{
		enum v4l2_buf_type t;
		t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		xioctl(fd, VIDIOC_STREAMOFF, &t);
		t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		xioctl(fd, VIDIOC_STREAMOFF, &t);
	}
	close(fd);
	return rc;
}

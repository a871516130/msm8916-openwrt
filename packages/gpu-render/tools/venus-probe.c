/*
 * venus-probe — what can the msm8916 venus encoder actually do?
 *
 * Opens the V4L2 mem2mem encoder, prints the driver/card/capabilities, every
 * pixel format on both queues with its frame sizes, and the control list.
 * Read-only: it never queues a buffer, so it cannot wedge the hardware.
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <linux/videodev2.h>

static const char *dev = "/dev/video1";

static void fourcc_str(unsigned int f, char out[8])
{
	out[0] = f & 0xff;
	out[1] = (f >> 8) & 0xff;
	out[2] = (f >> 16) & 0xff;
	out[3] = (f >> 24) & 0xff;
	out[4] = 0;
}

static void enum_formats(int fd, unsigned int type, const char *label)
{
	struct v4l2_fmtdesc fmt;
	int i;

	printf("  %s formats:\n", label);
	for (i = 0;; i++) {
		char cc[8];
		memset(&fmt, 0, sizeof(fmt));
		fmt.type = type;
		fmt.index = i;
		if (ioctl(fd, VIDIOC_ENUM_FMT, &fmt) < 0)
			break;
		fourcc_str(fmt.pixelformat, cc);
		printf("    %-6s %s%s%s\n", cc, (const char *)fmt.description,
		       (fmt.flags & V4L2_FMT_FLAG_COMPRESSED) ? " [compressed]" : "",
		       (fmt.flags & V4L2_FMT_FLAG_EMULATED) ? " [emulated]" : "");

		struct v4l2_frmsizeenum fs;
		int j;
		for (j = 0;; j++) {
			memset(&fs, 0, sizeof(fs));
			fs.index = j;
			fs.pixel_format = fmt.pixelformat;
			if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) < 0)
				break;
			if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE)
				printf("           %ux%u\n", fs.discrete.width,
				       fs.discrete.height);
			else if (fs.type == V4L2_FRMSIZE_TYPE_STEPWISE ||
				 fs.type == V4L2_FRMSIZE_TYPE_CONTINUOUS)
				printf("           %ux%u .. %ux%u step %ux%u\n",
				       fs.stepwise.min_width, fs.stepwise.min_height,
				       fs.stepwise.max_width, fs.stepwise.max_height,
				       fs.stepwise.step_width, fs.stepwise.step_height);
		}
	}
}

int main(int argc, char **argv)
{
	struct v4l2_capability cap;
	struct v4l2_control ctl;
	int fd;

	if (argc > 1)
		dev = argv[1];

	fd = open(dev, O_RDWR);
	if (fd < 0) {
		printf("FAIL open %s: %s\n", dev, strerror(errno));
		return 1;
	}

	memset(&cap, 0, sizeof(cap));
	if (ioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
		printf("FAIL QUERYCAP: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	printf("OK   %s\n", dev);
	printf("  driver=%s card=%s bus=%s\n", cap.driver, cap.card, cap.bus_info);
	printf("  caps=0x%08x%s%s%s\n", cap.capabilities,
	       (cap.capabilities & V4L2_CAP_VIDEO_M2M) ? " M2M" : "",
	       (cap.capabilities & V4L2_CAP_VIDEO_M2M_MPLANE) ? " M2M_MPLANE" : "",
	       (cap.capabilities & V4L2_CAP_STREAMING) ? " STREAMING" : "");
	printf("  device_caps=0x%08x\n", cap.device_caps);

	enum_formats(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, "OUTPUT (raw in)");
	enum_formats(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, "CAPTURE (coded out)");

	printf("  controls:\n");
	for (ctl.id = V4L2_CID_BASE; ctl.id < V4L2_CID_LASTP1; ctl.id++) {
		if (ioctl(fd, VIDIOC_G_CTRL, &ctl) == 0)
			printf("    id=0x%08x value=%d\n", ctl.id, ctl.value);
	}

	close(fd);
	printf("RESULT: PROBE OK\n");
	return 0;
}

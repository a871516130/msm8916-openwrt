/*
 * gpu-stream — GPU renders NV12 into a dmabuf, venus encodes it, we mux fMP4.
 *
 * usage: gpu-stream out.fmp4 [W] [H] [fps] [frames] [bitrate]
 *
 * Nothing touches pixels on the CPU:
 *   pass 1  scene          -> RGBA texture
 *   pass 2  sample RGBA    -> Y  plane  (R8   view of the BO)
 *   pass 3  2x2 average    -> UV plane  (GR88 view of the BO)
 *   then the same BO goes to /dev/video1 as V4L2_MEMORY_DMABUF.
 *
 * The output is a fragmented MP4 (ftyp + moov, then moof+mdat per frame) so a
 * browser can play it through MediaSource.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <linux/videodev2.h>
#include <linux/dma-buf.h>
#include <drm_fourcc.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <gbm.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#define MAXBUF 8
#define TIMESCALE 90000

/* ------------------------------------------------------------------ utils */

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do { r = ioctl(fd, req, arg); } while (r < 0 && errno == EINTR);
	return r;
}

/* big-endian byte writer with bounds checking */
struct bw {
	unsigned char *p;
	size_t cap, len;
	int err;
};

static void w8(struct bw *b, unsigned v)
{
	if (b->len + 1 > b->cap) { b->err = 1; return; }
	b->p[b->len++] = (unsigned char)v;
}

static void w16(struct bw *b, unsigned v)
{
	w8(b, v >> 8); w8(b, v);
}

static void w32(struct bw *b, unsigned long v)
{
	w16(b, (unsigned)(v >> 16)); w16(b, (unsigned)(v & 0xffff));
}

static void w64(struct bw *b, unsigned long long v)
{
	w32(b, (unsigned long)(v >> 32)); w32(b, (unsigned long)(v & 0xffffffffULL));
}

static void wmem(struct bw *b, const void *src, size_t n)
{
	if (b->len + n > b->cap) { b->err = 1; return; }
	memcpy(b->p + b->len, src, n);
	b->len += n;
}

static void wzero(struct bw *b, size_t n)
{
	if (b->len + n > b->cap) { b->err = 1; return; }
	memset(b->p + b->len, 0, n);
	b->len += n;
}

/* ------------------------------------------------------------------- EGL  */

static const char *VS =
	"attribute vec2 pos;\n"
	"varying vec2 vuv;\n"
	"void main() { vuv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";

/* The scene is evaluated twice (once at full res for luma, once at half res
 * for chroma) instead of rendering to an RGBA texture and sampling it.  That
 * removes one full-resolution pass. */
#define SCENE_BODY \
	"vec3 scene(vec2 uv) {\n" \
	"  vec3 c = mix(vec3(0.04, 0.07, 0.14), vec3(0.16, 0.30, 0.55), uv.y);\n" \
	"  float s = step(0.5, fract((uv.x + uv.y) * 10.0 + phase));\n" \
	"  c = mix(c, mix(vec3(0.10), vec3(0.85), s), step(0.78, uv.y));\n" \
	"  float k = floor(uv.x * 8.0);\n" \
	"  vec3 bars = vec3(0.0);\n" \
	"  bars += vec3(1.0, 1.0, 1.0) * (1.0 - step(0.5, k));\n" \
	"  bars += vec3(1.0, 1.0, 0.0) * (step(0.5, k) - step(1.5, k));\n" \
	"  bars += vec3(0.0, 1.0, 1.0) * (step(1.5, k) - step(2.5, k));\n" \
	"  bars += vec3(0.0, 1.0, 0.0) * (step(2.5, k) - step(3.5, k));\n" \
	"  bars += vec3(1.0, 0.0, 1.0) * (step(3.5, k) - step(4.5, k));\n" \
	"  bars += vec3(1.0, 0.0, 0.0) * (step(4.5, k) - step(5.5, k));\n" \
	"  bars += vec3(0.0, 0.0, 1.0) * (step(5.5, k) - step(6.5, k));\n" \
	"  c = mix(c, bars, 1.0 - step(0.22, uv.y));\n" \
	"  vec2 d = uv - vec2(0.5, 0.5);\n" \
	"  float r = length(d);\n" \
	"  vec3 dc = vec3(0.15 + 0.85 * (1.0 - r / 0.20)) * vec3(1.0, 0.85, 0.55);\n" \
	"  c = mix(c, dc, 1.0 - step(0.20, r));\n" \
	"  float a2 = phase * 2.0;\n" \
	"  vec2 dir = vec2(cos(a2), sin(a2));\n" \
	"  float along = dot(d, dir);\n" \
	"  float across = abs(d.x * dir.y - d.y * dir.x);\n" \
	"  float hand = (1.0 - step(0.005, across)) * step(0.0, along) * step(along, 0.17);\n" \
	"  c = mix(c, vec3(0.95), hand * step(0.03, r));\n" \
	"  return c;\n" \
	"}\n"

static const char *FS_SCENE_Y =
	"precision mediump float;\n"
	"uniform float phase;\n"
	"varying vec2 vuv;\n"
	SCENE_BODY
	"void main() {\n"
	"  vec3 c = scene(vuv);\n"
	"  float y = 16.0/255.0 + 0.257*c.r + 0.504*c.g + 0.098*c.b;\n"
	"  gl_FragColor = vec4(y, 0.0, 0.0, 1.0);\n"
	"}\n";

static const char *FS_SCENE_UV =
	"precision mediump float;\n"
	"uniform float phase;\n"
	"varying vec2 vuv;\n"
	SCENE_BODY
	"void main() {\n"
	"  vec3 c = scene(vuv);\n"
	"  float u = 128.0/255.0 - 0.148*c.r - 0.291*c.g + 0.439*c.b;\n"
	"  float v = 128.0/255.0 + 0.439*c.r - 0.368*c.g - 0.071*c.b;\n"
	"  gl_FragColor = vec4(u, v, 0.0, 1.0);\n"
	"}\n";

static GLuint compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512] = "";
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		fprintf(stderr, "shader: %s\n", log);
		return 0;
	}
	return s;
}

static GLuint program(const char *fs)
{
	GLuint v = compile(GL_VERTEX_SHADER, VS), f = compile(GL_FRAGMENT_SHADER, fs);
	GLuint p = glCreateProgram();
	GLint ok = 0;
	if (!v || !f) return 0;
	glAttachShader(p, v);
	glAttachShader(p, f);
	glBindAttribLocation(p, 0, "pos");
	glLinkProgram(p);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[512] = "";
		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		fprintf(stderr, "link: %s\n", log);
		return 0;
	}
	return p;
}

static EGLDisplay egl_up(struct gbm_device *gbm)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC getPD =
		(void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	EGLint maj, min;
	EGLContext ctx;
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLDisplay dpy = getPD ? getPD(EGL_PLATFORM_GBM_KHR, gbm, NULL)
			       : eglGetDisplay((EGLNativeDisplayType)gbm);

	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &maj, &min)) return EGL_NO_DISPLAY;
	if (!eglBindAPI(EGL_OPENGL_ES_API)) return EGL_NO_DISPLAY;
	ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
	if (ctx == EGL_NO_CONTEXT) {
		fprintf(stderr, "eglCreateContext 0x%04x\n", eglGetError());
		return EGL_NO_DISPLAY;
	}
	if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		fprintf(stderr, "eglMakeCurrent 0x%04x\n", eglGetError());
		return EGL_NO_DISPLAY;
	}
	return dpy;
}

/* ------------------------------------------------------------------- MP4  */

static void patch32(unsigned char *p, size_t off, unsigned long v)
{
	p[off + 0] = (unsigned char)(v >> 24);
	p[off + 1] = (unsigned char)(v >> 16);
	p[off + 2] = (unsigned char)(v >> 8);
	p[off + 3] = (unsigned char)v;
}

static size_t box_begin(struct bw *w, const char *type)
{
	size_t off = w->len;
	w32(w, 0);
	wmem(w, type, 4);
	return off;
}

static void box_end(struct bw *w, size_t off)
{
	patch32(w->p, off, (unsigned long)(w->len - off));
}

struct track_info {
	int w, h;
	const unsigned char *sps;
	int sps_len;
	const unsigned char *pps;
	int pps_len;
};

/*
 * Apple's VideoToolbox rejects venus streams outright (-12909) unless the SPS
 * says max_num_ref_frames >= 2, leaves gaps_in_frame_num_value_allowed clear
 * and carries no VUI.  Rewrite those three fields and drop the VUI block; the
 * slice data itself is untouched, so the decoded picture is unchanged.
 */
struct bitrd { const unsigned char *b; int bit; };
struct bitwr { unsigned char *b; int bit; };

static int rd_u(struct bitrd *r, int n)
{
	int v = 0;
	for (int i = 0; i < n; i++) {
		v = (v << 1) | ((r->b[r->bit >> 3] >> (7 - (r->bit & 7))) & 1);
		r->bit++;
	}
	return v;
}

static int rd_ue(struct bitrd *r)
{
	int z = 0;
	while (rd_u(r, 1) == 0)
		z++;
	return (1 << z) - 1 + (z ? rd_u(r, z) : 0);
}

static int rd_se(struct bitrd *r)
{
	int v = rd_ue(r);
	return (v & 1) ? (v + 1) / 2 : -(v / 2);
}

static void wr_u(struct bitwr *w, int n, int v)
{
	for (int i = n - 1; i >= 0; i--) {
		if ((v >> i) & 1)
			w->b[w->bit >> 3] |= (unsigned char)(1 << (7 - (w->bit & 7)));
		w->bit++;
	}
}

static void wr_ue(struct bitwr *w, int v)
{
	unsigned x = (unsigned)v + 1;
	int n = 0;
	while ((x >> (n + 1)) != 0)
		n++;
	for (int i = 0; i < n; i++)
		wr_u(w, 1, 0);
	wr_u(w, n + 1, (int)x);
}

static void wr_se(struct bitwr *w, int v)
{
	wr_ue(w, v > 0 ? 2 * v - 1 : -2 * v);
}

/* Returns the new SPS length, or -1 if the NAL was not rewritten. */
static int sps_rewrite(unsigned char *sps, int len)
{
	struct bitrd r = { sps + 1, 0 };
	int profile = rd_u(&r, 8), cons = rd_u(&r, 8), level = rd_u(&r, 8);
	int high = (profile == 100 || profile == 110 || profile == 122 ||
		    profile == 244 || profile == 44 || profile == 83 ||
		    profile == 86 || profile == 118 || profile == 128 ||
		    profile == 138 || profile == 139 || profile == 134);
	int chroma = 0, sep = 0, bdl = 0, bdc = 0, qpp = 0;

	if (high) {
		chroma = rd_ue(&r);
		if (chroma == 3)
			sep = rd_u(&r, 1);
		bdl = rd_ue(&r);
		bdc = rd_ue(&r);
		qpp = rd_u(&r, 1);
	}

	int sps_id = rd_ue(&r), log2_fn = rd_ue(&r), poc_type = rd_ue(&r);
	int log2_poc = 0, dpoazf = 0, off_nr = 0, off_tb = 0, ncyc = 0;
	int cyc[32];

	if (poc_type == 0) {
		log2_poc = rd_ue(&r);
	} else if (poc_type == 1) {
		dpoazf = rd_u(&r, 1);
		off_nr = rd_se(&r);
		off_tb = rd_se(&r);
		ncyc = rd_ue(&r);
		if (ncyc < 0 || ncyc > 32)
			return -1;
		for (int i = 0; i < ncyc; i++)
			cyc[i] = rd_se(&r);
	}

	rd_ue(&r);		/* max_num_ref_frames, replaced below */
	rd_u(&r, 1);		/* gaps flag, replaced below */

	int w = rd_ue(&r), h = rd_ue(&r);
	int fmo = rd_u(&r, 1), mbaff = 0;
	if (!fmo)
		mbaff = rd_u(&r, 1);
	int d8x8 = rd_u(&r, 1), crop = rd_u(&r, 1);
	int cl = 0, cr = 0, ct = 0, cb = 0;

	if (crop) {
		cl = rd_ue(&r);
		cr = rd_ue(&r);
		ct = rd_ue(&r);
		cb = rd_ue(&r);
	}

	if (r.bit > len * 8)
		return -1;

	unsigned char out[128];
	memset(out, 0, sizeof(out));
	struct bitwr bw = { out, 0 };

	wr_u(&bw, 8, profile);
	wr_u(&bw, 8, cons);
	wr_u(&bw, 8, level);
	if (high) {
		wr_ue(&bw, chroma);
		if (chroma == 3)
			wr_u(&bw, 1, sep);
		wr_ue(&bw, bdl);
		wr_ue(&bw, bdc);
		wr_u(&bw, 1, qpp);
	}
	wr_ue(&bw, sps_id);
	wr_ue(&bw, log2_fn);
	wr_ue(&bw, poc_type);
	if (poc_type == 0) {
		wr_ue(&bw, log2_poc);
	} else if (poc_type == 1) {
		wr_u(&bw, 1, dpoazf);
		wr_se(&bw, off_nr);
		wr_se(&bw, off_tb);
		wr_ue(&bw, ncyc);
		for (int i = 0; i < ncyc; i++)
			wr_se(&bw, cyc[i]);
	}
	wr_ue(&bw, 4);		/* max_num_ref_frames */
	wr_u(&bw, 1, 0);	/* gaps_in_frame_num_value_allowed */
	wr_ue(&bw, w);
	wr_ue(&bw, h);
	wr_u(&bw, 1, fmo);
	if (!fmo)
		wr_u(&bw, 1, mbaff);
	wr_u(&bw, 1, d8x8);
	if (crop) {
		wr_u(&bw, 1, 1);
		wr_ue(&bw, cl);
		wr_ue(&bw, cr);
		wr_ue(&bw, ct);
		wr_ue(&bw, cb);
	} else {
		wr_u(&bw, 1, 0);
	}
	wr_u(&bw, 1, 0);	/* vui_parameters_present_flag */
	wr_u(&bw, 1, 1);	/* rbsp_stop_one_bit */

	int nbytes = (bw.bit + 7) / 8;
	for (int i = 0; i + 2 < nbytes; i++)
		if (out[i] == 0 && out[i + 1] == 0 && out[i + 2] < 4)
			return -1;	/* would need emulation prevention */

	memcpy(sps + 1, out, (size_t)nbytes);
	return 1 + nbytes;
}

static size_t box_ftyp(unsigned char *b, size_t cap)
{
	struct bw w = { b, cap, 0, 0 };
	w32(&w, 0);
	wmem(&w, "ftyp", 4);
	wmem(&w, "iso5", 4);
	w32(&w, 512);
	wmem(&w, "iso5", 4);
	wmem(&w, "iso6", 4);
	wmem(&w, "avc1", 4);
	wmem(&w, "mp41", 4);
	patch32(b, 0, (unsigned long)w.len);
	return w.len;
}

static size_t box_moov(unsigned char *b, size_t cap, const struct track_info *t)
{
	struct bw w = { b, cap, 0, 0 };
	size_t moov = box_begin(&w, "moov");
	size_t sub;

	/* mvhd */
	sub = box_begin(&w, "mvhd");
	w32(&w, 0); w32(&w, 0); w32(&w, 0);
	w32(&w, 1000);
	w32(&w, 0);
	w32(&w, 0x00010000);
	w16(&w, 0x0100); w16(&w, 0);
	w32(&w, 0); w32(&w, 0);
	w32(&w, 0x00010000); w32(&w, 0); w32(&w, 0);
	w32(&w, 0); w32(&w, 0x00010000); w32(&w, 0);
	w32(&w, 0); w32(&w, 0); w32(&w, 0x40000000);
	wzero(&w, 24);
	w32(&w, 2);
	box_end(&w, sub);

	size_t trak = box_begin(&w, "trak");

	sub = box_begin(&w, "tkhd");
	w32(&w, 0x00000007);
	w32(&w, 0); w32(&w, 0);
	w32(&w, 1);
	w32(&w, 0);
	w32(&w, 0); w32(&w, 0); w32(&w, 0);
	w16(&w, 0); w16(&w, 0);
	w16(&w, 0); w16(&w, 0);
	w32(&w, 0x00010000); w32(&w, 0); w32(&w, 0);
	w32(&w, 0); w32(&w, 0x00010000); w32(&w, 0);
	w32(&w, 0); w32(&w, 0); w32(&w, 0x40000000);
	w32(&w, (unsigned long)t->w << 16);
	w32(&w, (unsigned long)t->h << 16);
	box_end(&w, sub);

	size_t mdia = box_begin(&w, "mdia");

	sub = box_begin(&w, "mdhd");
	w32(&w, 0);
	w32(&w, 0); w32(&w, 0);
	w32(&w, TIMESCALE);
	w32(&w, 0);
	w16(&w, 0x55C4);
	w16(&w, 0);
	box_end(&w, sub);

	sub = box_begin(&w, "hdlr");
	w32(&w, 0);
	w32(&w, 0);
	wmem(&w, "vide", 4);
	wzero(&w, 12);
	wmem(&w, "VideoHandler", 13);
	box_end(&w, sub);

	size_t minf = box_begin(&w, "minf");

	sub = box_begin(&w, "vmhd");
	w32(&w, 0x00000001);
	w16(&w, 0); w16(&w, 0); w16(&w, 0); w16(&w, 0);
	box_end(&w, sub);

	size_t dinf = box_begin(&w, "dinf");
	sub = box_begin(&w, "dref");
	w32(&w, 0);
	w32(&w, 1);
	{
		size_t url = box_begin(&w, "url ");
		w32(&w, 1);
		box_end(&w, url);
	}
	box_end(&w, sub);
	box_end(&w, dinf);

	size_t stbl = box_begin(&w, "stbl");

	sub = box_begin(&w, "stsd");
	w32(&w, 0);
	w32(&w, 1);
	{
		size_t avc1 = box_begin(&w, "avc1");
		wzero(&w, 6);
		w16(&w, 1);
		wzero(&w, 16);
		w16(&w, (unsigned)t->w);
		w16(&w, (unsigned)t->h);
		w32(&w, 0x00480000);
		w32(&w, 0x00480000);
		w32(&w, 0);
		w16(&w, 1);
		wzero(&w, 32);
		w16(&w, 0x0018);
		w16(&w, 0xFFFF);
		{
			size_t avcC = box_begin(&w, "avcC");
			w8(&w, 1);
			w8(&w, t->sps[1]);
			w8(&w, t->sps[2]);
			w8(&w, t->sps[3]);
			w8(&w, 0xFF);
			w8(&w, 0xE1);
			w16(&w, (unsigned)t->sps_len);
			wmem(&w, t->sps, (size_t)t->sps_len);
			w8(&w, 1);
			w16(&w, (unsigned)t->pps_len);
			wmem(&w, t->pps, (size_t)t->pps_len);
			/* High profile records must carry the chroma/bit-depth
			 * extension.  Without it Apple's decoder reads the SPS
			 * bytes as those fields and rejects the stream with
			 * VideoToolbox -12909 (bad data). */
			{
				unsigned pr = t->sps[1];
				if (pr == 100 || pr == 110 || pr == 122 || pr == 144) {
					w8(&w, 0xFC | 1);	/* chroma_format_idc = 4:2:0 */
					w8(&w, 0xF8 | 0);	/* bit_depth_luma_minus8 */
					w8(&w, 0xF8 | 0);	/* bit_depth_chroma_minus8 */
					w8(&w, 0);		/* numOfSequenceParameterSetExt */
				}
			}
			box_end(&w, avcC);
		}
		box_end(&w, avc1);
	}
	box_end(&w, sub);

	sub = box_begin(&w, "stts"); w32(&w, 0); w32(&w, 0); box_end(&w, sub);
	sub = box_begin(&w, "stsc"); w32(&w, 0); w32(&w, 0); box_end(&w, sub);
	sub = box_begin(&w, "stsz"); w32(&w, 0); w32(&w, 0); w32(&w, 0); box_end(&w, sub);
	sub = box_begin(&w, "stco"); w32(&w, 0); w32(&w, 0); box_end(&w, sub);

	box_end(&w, stbl);
	box_end(&w, minf);
	box_end(&w, mdia);
	box_end(&w, trak);

	size_t mvex = box_begin(&w, "mvex");
	sub = box_begin(&w, "trex");
	w32(&w, 0);
	w32(&w, 1);
	w32(&w, 1);
	w32(&w, 0);
	w32(&w, 0);
	w32(&w, 0);
	box_end(&w, sub);
	box_end(&w, mvex);

	box_end(&w, moov);
	return w.len;
}

/* Walk the length-prefixed NALs of one encoded frame and report whether it
 * carries an IDR slice (or the SPS that always precedes one). */
static int frame_is_idr(const unsigned char *p, unsigned len)
{
	unsigned off = 0;

	while (off + 4 <= len) {
		unsigned n = ((unsigned)p[off] << 24) | ((unsigned)p[off + 1] << 16) |
			     ((unsigned)p[off + 2] << 8) | p[off + 3];
		int t;

		if (n == 0 || off + 4 + n > len)
			break;
		t = p[off + 4] & 0x1f;
		if (t == 5 || t == 7)
			return 1;
		if (t == 1)
			return 0;
		off += 4 + n;
	}
	return 0;
}

static size_t box_moof(unsigned char *b, size_t cap, unsigned seq,
		       unsigned long long dts, unsigned dur, unsigned size,
		       int is_idr)
{
	struct bw w = { b, cap, 0, 0 };
	size_t moof = box_begin(&w, "moof");
	size_t sub = box_begin(&w, "mfhd");
	w32(&w, 0);
	w32(&w, seq);
	box_end(&w, sub);

	size_t traf = box_begin(&w, "traf");

	sub = box_begin(&w, "tfhd");
	w32(&w, 0x020000);
	w32(&w, 1);
	box_end(&w, sub);

	sub = box_begin(&w, "tfdt");
	w32(&w, 0x01000000);
	w64(&w, dts);
	box_end(&w, sub);

	sub = box_begin(&w, "trun");
	w32(&w, 0x000701);
	w32(&w, 1);
	{
		size_t off_pos = w.len;
		w32(&w, 0);
		w32(&w, dur);
		w32(&w, size);
		/* I frames are self-contained sync samples; P frames depend on
		 * the previous frame and must not be flagged as sync. */
		w32(&w, is_idr ? 0x02000000 : 0x01010000);
		box_end(&w, sub);
		box_end(&w, traf);
		box_end(&w, moof);
		patch32(b, off_pos, (unsigned long)(w.len + 8));
	}
	return w.len;
}

static void write_mdat(FILE *f, const unsigned char *data, size_t len)
{
	unsigned char hdr[8];
	unsigned long sz = (unsigned long)len + 8;
	patch32(hdr, 0, sz);
	memcpy(hdr + 4, "mdat", 4);
	fwrite(hdr, 1, 8, f);
	fwrite(data, 1, len, f);
}

/* Annex-B -> AVCC (4-byte lengths), extracting SPS/PPS for avcC. */
static int annexb_to_avcc(const unsigned char *in, size_t inlen,
			  unsigned char *out, size_t outcap, size_t *outlen,
			  unsigned char *sps, int *sps_len,
			  unsigned char *pps, int *pps_len)
{
	size_t i = 0, o = 0;
	int seen_sps = 0, seen_pps = 0;

	while (i + 4 <= inlen) {
		size_t start, nal_len;

		/* find start code */
		if (in[i] == 0 && in[i + 1] == 0 && in[i + 2] == 1) {
			start = i + 3;
		} else if (i + 4 <= inlen && in[i] == 0 && in[i + 1] == 0 &&
			   in[i + 2] == 0 && in[i + 3] == 1) {
			start = i + 4;
		} else {
			i++;
			continue;
		}
		/* find next start code */
		{
			size_t j = start;
			while (j + 3 <= inlen) {
				if (in[j] == 0 && in[j + 1] == 0 && in[j + 2] == 1)
					break;
				if (j + 4 <= inlen && in[j] == 0 && in[j + 1] == 0 &&
				    in[j + 2] == 0 && in[j + 3] == 1)
					break;
				j++;
			}
			nal_len = j - start;
			i = j;
		}
		if (nal_len < 1) continue;

		{
			int type = in[start] & 0x1f;

			if (type == 7) {
				if (nal_len > 256) continue;
				memcpy(sps, in + start, nal_len);
				*sps_len = (int)nal_len;
				seen_sps = 1;
				continue;
			}
			if (type == 8) {
				if (nal_len > 256) continue;
				memcpy(pps, in + start, nal_len);
				*pps_len = (int)nal_len;
				seen_pps = 1;
				continue;
			}
			if (o + 4 + nal_len > outcap) return -1;
			patch32(out, o, (unsigned long)nal_len);
			o += 4;
			memcpy(out + o, in + start, nal_len);
			o += nal_len;
		}
	}
	*outlen = o;
	return o > 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ main  */

int main(int argc, char **argv)
{
	const char *out_path = argc > 1 ? argv[1] : "/tmp/gpu.fmp4";
	int W = argc > 2 ? atoi(argv[2]) : 640;
	int H = argc > 3 ? atoi(argv[3]) : 480;
	int fps = argc > 4 ? atoi(argv[4]) : 15;
	int frames = argc > 5 ? atoi(argv[5]) : 60;
	int bitrate = argc > 6 ? atoi(argv[6]) : 2000000;

	struct v4l2_format fmt;
	struct v4l2_requestbuffers rb;
	struct v4l2_buffer ob, cb;
	struct v4l2_plane oplanes[VIDEO_MAX_PLANES], cplanes[VIDEO_MAX_PLANES];
	void *cmem[MAXBUF][VIDEO_MAX_PLANES];
	struct v4l2_buffer cq[MAXBUF];
	struct v4l2_plane cqp[MAXBUF][VIDEO_MAX_PLANES];
	int cq_n = 0, i, rc = 1;
	int venus_fd = -1, drm_fd = -1, dmabuf_fd[2] = { -1, -1 };
	int pitch = 0, frame_size = 0, bo_pitch = 0, bo_size = 0;
	struct gbm_device *gbm = NULL;
	struct gbm_bo *bo[2] = { NULL, NULL };
	EGLDisplay dpy = EGL_NO_DISPLAY;
	GLuint fbo_y[2] = { 0, 0 }, fbo_uv[2] = { 0, 0 };
	GLuint p_y = 0, p_uv = 0, vbo = 0;
	FILE *f = NULL;
	unsigned char *raw = NULL, *avcc = NULL;
	unsigned char sps[256], pps[256];
	int sps_len = 0, pps_len = 0;
	struct track_info ti;
	unsigned char init_seg[8192];
	size_t init_len = 0;
	unsigned char moof[1024];
	unsigned seq = 1;
	int dur = TIMESCALE / (fps > 0 ? fps : 15);
	int wrote = 0, nframes = 0;
	int streamed = 0;
	double t_start = now_ms();
	double acc[5] = {0,0,0,0,0}; /* scene, y, uv, encode, mux */

	setvbuf(stdout, NULL, _IONBF, 0);
	memset(&ti, 0, sizeof(ti));

	venus_fd = open("/dev/video1", O_RDWR);
	if (venus_fd < 0) { fprintf(stderr, "open venus: %s\n", strerror(errno)); return 1; }

	/* NV12 input format */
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
		fprintf(stderr, "S_FMT output: %s\n", strerror(errno));
		goto out;
	}
	pitch = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
	frame_size = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;

	/* H.264 output */
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	fmt.fmt.pix_mp.width = W;
	fmt.fmt.pix_mp.height = H;
	fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
	fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
	fmt.fmt.pix_mp.num_planes = 1;
	if (xioctl(venus_fd, VIDIOC_S_FMT, &fmt) < 0) {
		fprintf(stderr, "S_FMT capture: %s\n", strerror(errno));
		goto out;
	}

	/* bitrate + every frame a keyframe so each fragment stands alone */
	{
		struct v4l2_ext_control ec[2];
		struct v4l2_ext_controls ecs;
		memset(ec, 0, sizeof(ec));
		memset(&ecs, 0, sizeof(ecs));
		ec[0].id = V4L2_CID_MPEG_VIDEO_BITRATE;
		ec[0].value = bitrate;
		ecs.which = V4L2_CTRL_CLASS_MPEG;
		ecs.count = 1;
		ecs.controls = ec;
		if (xioctl(venus_fd, VIDIOC_S_EXT_CTRLS, &ecs) < 0)
			fprintf(stderr, "  (bitrate rejected: %s)\n", strerror(errno));

		ec[0].id = V4L2_CID_MPEG_VIDEO_H264_PROFILE;
		ec[0].value = V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE;
		if (xioctl(venus_fd, VIDIOC_S_EXT_CTRLS, &ecs) < 0)
			fprintf(stderr, "  (profile rejected: %s)\n", strerror(errno));
		ec[0].id = V4L2_CID_MPEG_VIDEO_H264_LEVEL;
		ec[0].value = V4L2_MPEG_VIDEO_H264_LEVEL_3_0;
		if (xioctl(venus_fd, VIDIOC_S_EXT_CTRLS, &ecs) < 0)
			fprintf(stderr, "  (level rejected: %s)\n", strerror(errno));
	}

	/* Two GPU-owned NV12 buffers: one being encoded, one being drawn. */
	{
		int bo_h = (frame_size + pitch - 1) / pitch;
		int slot;

		drm_fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
		if (drm_fd < 0) { fprintf(stderr, "open render node\n"); goto out; }
		gbm = gbm_create_device(drm_fd);
		if (!gbm) { fprintf(stderr, "gbm_create_device\n"); goto out; }

		for (slot = 0; slot < 2; slot++) {
			int sp, ss;

			bo[slot] = gbm_bo_create(gbm, pitch, bo_h, GBM_FORMAT_R8,
						 GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
			if (!bo[slot]) { fprintf(stderr, "gbm_bo_create\n"); goto out; }
			sp = (int)gbm_bo_get_stride(bo[slot]);
			ss = (int)(gbm_bo_get_stride(bo[slot]) * gbm_bo_get_height(bo[slot]));
			dmabuf_fd[slot] = gbm_bo_get_fd(bo[slot]);
			if (slot == 0) { bo_pitch = sp; bo_size = ss; }
			if (sp != pitch || ss < frame_size) {
				fprintf(stderr, "stride mismatch: bo=%d venus=%d size=%d/%d\n",
					sp, pitch, ss, frame_size);
				goto out;
			}
		}
	}

	dpy = egl_up(gbm);
	if (dpy == EGL_NO_DISPLAY) goto out;

	/* NV12 views of the dmabuf */
	{
		PFNEGLCREATEIMAGEKHRPROC createImage =
			(void *)eglGetProcAddress("eglCreateImageKHR");
		PFNGLEGLIMAGETARGETTEXTURE2DOESPROC targetTexture =
			(void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
		static const struct { int fourcc; int is_uv; const char *name; } views[] = {
			{ DRM_FORMAT_R8, 0, "Y" },
			{ DRM_FORMAT_GR88, 1, "UV" },
		};
		int k, slot;

		for (slot = 0; slot < 2; slot++)
		for (k = 0; k < 2; k++) {
			int vw = views[k].is_uv ? W / 2 : W;
			int vh = views[k].is_uv ? H / 2 : H;
			int off = views[k].is_uv ? bo_pitch * H : 0;
			EGLint attrs[] = {
				EGL_WIDTH, vw,
				EGL_HEIGHT, vh,
				EGL_LINUX_DRM_FOURCC_EXT, views[k].fourcc,
				EGL_DMA_BUF_PLANE0_FD_EXT, dmabuf_fd[slot],
				EGL_DMA_BUF_PLANE0_OFFSET_EXT, off,
				EGL_DMA_BUF_PLANE0_PITCH_EXT, bo_pitch,
				EGL_NONE
			};
			EGLImage img = createImage(dpy, EGL_NO_CONTEXT,
						   EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
			GLuint tex = 0, fbo = 0;
			if (img == EGL_NO_IMAGE_KHR) {
				fprintf(stderr, "import %s: 0x%04x\n", views[k].name, eglGetError());
				goto out;
			}
			glGenTextures(1, &tex);
			glBindTexture(GL_TEXTURE_2D, tex);
			targetTexture(GL_TEXTURE_2D, img);
			glGenFramebuffers(1, &fbo);
			glBindFramebuffer(GL_FRAMEBUFFER, fbo);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
					       GL_TEXTURE_2D, tex, 0);
			if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
				fprintf(stderr, "FBO %s incomplete\n", views[k].name);
				goto out;
			}
			if (views[k].is_uv) fbo_uv[slot] = fbo; else fbo_y[slot] = fbo;
		}
	}

	p_y = program(FS_SCENE_Y);
	p_uv = program(FS_SCENE_UV);
	if (!p_y || !p_uv) goto out;

	{
		static const GLfloat quad[] = {
			-1.f, -1.f, 1.f, -1.f, -1.f, 1.f,
			-1.f,  1.f, 1.f, -1.f, 1.f, 1.f,
		};
		glGenBuffers(1, &vbo);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	}

	/* venus queues */
	memset(&rb, 0, sizeof(rb));
	rb.count = 2;
	rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	rb.memory = V4L2_MEMORY_DMABUF;
	if (xioctl(venus_fd, VIDIOC_REQBUFS, &rb) < 0) {
		fprintf(stderr, "REQBUFS output: %s\n", strerror(errno));
		goto out;
	}
	memset(&rb, 0, sizeof(rb));
	rb.count = 2;
	rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	rb.memory = V4L2_MEMORY_MMAP;
	if (xioctl(venus_fd, VIDIOC_REQBUFS, &rb) < 0) {
		fprintf(stderr, "REQBUFS capture: %s\n", strerror(errno));
		goto out;
	}
	cq_n = rb.count;
	if (cq_n > MAXBUF) { fprintf(stderr, "too many capture buffers\n"); goto out; }
	for (i = 0; i < cq_n; i++) {
		memset(&cq[i], 0, sizeof(cq[i]));
		memset(cqp[i], 0, sizeof(cqp[i]));
		cq[i].type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		cq[i].memory = V4L2_MEMORY_MMAP;
		cq[i].index = i;
		cq[i].length = VIDEO_MAX_PLANES;
		cq[i].m.planes = cqp[i];
		if (xioctl(venus_fd, VIDIOC_QUERYBUF, &cq[i]) < 0) {
			fprintf(stderr, "QUERYBUF capture: %s\n", strerror(errno));
			goto out;
		}
		cmem[i][0] = mmap(NULL, cqp[i][0].length, PROT_READ | PROT_WRITE,
				  MAP_SHARED, venus_fd, cqp[i][0].m.mem_offset);
		if (cmem[i][0] == MAP_FAILED) { fprintf(stderr, "mmap capture\n"); goto out; }
		if (xioctl(venus_fd, VIDIOC_QBUF, &cq[i]) < 0) {
			fprintf(stderr, "QBUF capture: %s\n", strerror(errno));
			goto out;
		}
	}
	{
		enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		if (xioctl(venus_fd, VIDIOC_STREAMON, &t) < 0) {
			fprintf(stderr, "STREAMON capture: %s\n", strerror(errno));
			goto out;
		}
	}

	raw = malloc((size_t)4 << 20);
	avcc = malloc((size_t)4 << 20);
	if (!raw || !avcc) { fprintf(stderr, "malloc\n"); goto out; }

	if (strcmp(out_path, "-") == 0) {
		f = stdout;
	} else {
		f = fopen(out_path, "wb");
	}
	if (!f) { fprintf(stderr, "fopen %s\n", out_path); goto out; }

	/* Two buffers so the encoder works on frame N-1 while the GPU draws
	 * frame N.  Without the overlap the two stages simply add up. */
	for (i = 0; i < frames + 1; i++) {
		int slot = i & 1;
		int render_this = (i < frames);
		double t0 = now_ms();

		if (render_this) {
		double tp0 = now_ms();

		/* luma at full resolution, straight into the NV12 buffer */
		glBindFramebuffer(GL_FRAMEBUFFER, fbo_y[slot]);
		glViewport(0, 0, W, H);
		glUseProgram(p_y);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
		glUniform1f(glGetUniformLocation(p_y, "phase"), (float)i * 0.05f);
		glDrawArrays(GL_TRIANGLES, 0, 6);

		/* chroma at half resolution; the scene is evaluated again there */
		glBindFramebuffer(GL_FRAMEBUFFER, fbo_uv[slot]);
		glViewport(0, 0, W / 2, H / 2);
		glUseProgram(p_uv);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
		glUniform1f(glGetUniformLocation(p_uv, "phase"), (float)i * 0.05f);
		glDrawArrays(GL_TRIANGLES, 0, 6);

		glFinish();
		acc[0] += now_ms() - tp0;

		/* one IDR every 30 frames; the rest are P frames, which are far
		 * cheaper and 3-5x smaller.  fMP4 decodes them continuously. */
		if (i % 30 == 0) {
			struct v4l2_control c;
			c.id = V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME;
			c.value = 1;
			xioctl(venus_fd, VIDIOC_S_CTRL, &c);
		}

		memset(&ob, 0, sizeof(ob));
		memset(oplanes, 0, sizeof(oplanes));
		ob.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		ob.memory = V4L2_MEMORY_DMABUF;
		ob.index = (unsigned)slot;
		ob.length = 1;
		ob.m.planes = oplanes;
		oplanes[0].m.fd = dmabuf_fd[slot];
		oplanes[0].bytesused = (unsigned int)frame_size;
		oplanes[0].length = (unsigned int)frame_size;
		ob.timestamp.tv_sec = i / (fps > 0 ? fps : 15);
		ob.timestamp.tv_usec = (long)((i % (fps > 0 ? fps : 15)) *
					      1000000L / (fps > 0 ? fps : 15));
		ob.field = V4L2_FIELD_NONE;
		if (xioctl(venus_fd, VIDIOC_QBUF, &ob) < 0) {
			fprintf(stderr, "QBUF output: %s\n", strerror(errno));
			goto out;
		}
		if (!streamed) {
			enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
			if (xioctl(venus_fd, VIDIOC_STREAMON, &t) < 0) {
				fprintf(stderr, "STREAMON output: %s\n", strerror(errno));
				goto out;
			}
			streamed = 1;
		}
		}

		/* collect the frame queued one iteration ago */
		if (i >= 1) {
			int fi = i - 1;
			double te0 = now_ms();

		/* wait for the coded frame */
		{
			fd_set fds;
			struct timeval tv = { 3, 0 };
			unsigned char *dst;
			size_t dst_len = 0;

			FD_ZERO(&fds);
			FD_SET(venus_fd, &fds);
			if (select(venus_fd + 1, &fds, NULL, NULL, &tv) <= 0) {
				fprintf(stderr, "select timeout at frame %d\n", fi);
				break;
			}
			memset(&cb, 0, sizeof(cb));
			memset(cplanes, 0, sizeof(cplanes));
			cb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
			cb.memory = V4L2_MEMORY_MMAP;
			cb.length = VIDEO_MAX_PLANES;
			cb.m.planes = cplanes;
			if (xioctl(venus_fd, VIDIOC_DQBUF, &cb) < 0) {
				fprintf(stderr, "DQBUF: %s\n", strerror(errno));
				break;
			}
			if (cplanes[0].bytesused == 0) {
				xioctl(venus_fd, VIDIOC_QBUF, &cb);
				continue;
			}
			memcpy(raw, cmem[cb.index][0], cplanes[0].bytesused);
			dst = raw;
			dst_len = cplanes[0].bytesused;
			xioctl(venus_fd, VIDIOC_QBUF, &cb);

			/* the raw input buffer has to come back too, otherwise the
			 * next QBUF on that index is rejected with EINVAL */
			{
				struct v4l2_buffer db;
				struct v4l2_plane dp[VIDEO_MAX_PLANES];
				memset(&db, 0, sizeof(db));
				memset(dp, 0, sizeof(dp));
				db.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
				db.memory = V4L2_MEMORY_DMABUF;
				db.length = VIDEO_MAX_PLANES;
				db.m.planes = dp;
				if (xioctl(venus_fd, VIDIOC_DQBUF, &db) < 0)
					fprintf(stderr, "DQBUF output: %s\n", strerror(errno));
			}

			acc[3] += now_ms() - te0;
			double tm0 = now_ms();
			{
				size_t avlen = 0;
				if (annexb_to_avcc(dst, dst_len, avcc, (size_t)4 << 20, &avlen,
						   sps, &sps_len, pps, &pps_len) < 0) {
					fprintf(stderr, "frame %d: no slice data\n", fi);
					continue;
				}
				if (!wrote && (!sps_len || !pps_len)) {
					fprintf(stderr, "frame %d: first frame has no SPS/PPS\n", fi);
					continue;
				}
				if (!wrote) {
					ti.w = W; ti.h = H;
					{
						/* venus always says level 1.0; a browser
						 * rejects that for anything above QCIF. */
						unsigned mbs = ((unsigned)(W + 15) / 16) *
							       ((unsigned)(H + 15) / 16);
						unsigned lvl = mbs <= 1620 ? 30 :
							       mbs <= 3600 ? 31 :
							       mbs <= 5120 ? 32 :
							       mbs <= 8192 ? 40 : 42;
						sps[3] = (unsigned char)lvl;
					}
					{
						int nl = sps_rewrite(sps, sps_len);
						if (nl > 0)
							sps_len = nl;
					}
					ti.sps = sps; ti.sps_len = sps_len;
					ti.pps = pps; ti.pps_len = pps_len;
					init_len = box_ftyp(init_seg, sizeof(init_seg));
					init_len += box_moov(init_seg + init_len,
							     sizeof(init_seg) - init_len, &ti);
					fwrite(init_seg, 1, init_len, f);
					wrote = 1;
				}
				{
					size_t mlen = box_moof(moof, sizeof(moof), seq++,
							       (unsigned long long)fi * dur,
							       (unsigned)dur, (unsigned)avlen,
							       frame_is_idr(avcc, avlen));
					fwrite(moof, 1, mlen, f);
					write_mdat(f, avcc, avlen);
					nframes++;
				}
				acc[4] += now_ms() - tm0;
			}
		}

		}

		if (render_this) {
			double spent = now_ms() - t0;
			double budget = 1000.0 / (fps > 0 ? fps : 15);
			if (spent < budget) usleep((useconds_t)((budget - spent) * 1000.0));
		}
	}

	{
		double el = now_ms() - t_start;
		fprintf(stderr,
			"gpu-stream %dx%d fps=%d requested=%d encoded=%d  %.1f fps  "
			"%.1f MB  %.1f KB/frame\n",
			W, H, fps, frames, nframes,
			nframes * 1000.0 / (el > 1 ? el : 1),
			(double)ftell(f) / 1048576.0,
			nframes ? (double)ftell(f) / 1024.0 / nframes : 0.0);
		if (nframes) {
			fprintf(stderr,
				"  per frame: gpu=%.1f ms  encode=%.1f ms  mux=%.1f ms  "
				"total=%.1f ms\n",
				acc[0] / nframes, acc[3] / nframes, acc[4] / nframes,
				(acc[0] + acc[3] + acc[4]) / nframes);
		}
	}
	rc = nframes > 0 ? 0 : 1;

out:
	if (f && f != stdout) fclose(f);
	{
		enum v4l2_buf_type t;
		t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
		xioctl(venus_fd, VIDIOC_STREAMOFF, &t);
		t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		xioctl(venus_fd, VIDIOC_STREAMOFF, &t);
	}
	free(raw);
	free(avcc);
	if (venus_fd >= 0) close(venus_fd);
	if (dmabuf_fd[0] >= 0) close(dmabuf_fd[0]);
	if (dmabuf_fd[1] >= 0) close(dmabuf_fd[1]);
	if (dpy != EGL_NO_DISPLAY) eglTerminate(dpy);
	if (gbm) gbm_device_destroy(gbm);
	if (drm_fd >= 0) close(drm_fd);
	return rc;
}

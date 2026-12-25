/*
 * gpu-jpeg — render the test card on the GPU and emit it as JPEG.
 *
 * usage: gpu-jpeg [out.jpg|-] [width] [height] [quality] [phase]
 *
 * The point of this variant is the output path: the frame is compressed on the
 * CPU (libjpeg-turbo) before it leaves the box, so a CGI front end can stream
 * ~60 KB per 720p frame instead of 3.7 MB of raw pixels.  Timing goes to stderr
 * so stdout can stay a clean JPEG stream.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <gbm.h>
#include <GLES2/gl2.h>

#include <jpeglib.h>

static const char *VS =
	"attribute vec2 pos;\n"
	"void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";

static const char *FS =
	"precision mediump float;\n"
	"uniform vec2 res;\n"
	"uniform float phase;\n"
	"void main() {\n"
	"  vec2 uv = gl_FragCoord.xy / res;\n"
	"  vec3 c = mix(vec3(0.04, 0.07, 0.14), vec3(0.16, 0.30, 0.55), uv.y);\n"
	"  float s = step(0.5, fract((uv.x + uv.y) * 10.0 + phase));\n"
	"  c = mix(c, mix(vec3(0.10), vec3(0.85), s), step(0.78, uv.y));\n"
	"  float k = floor(uv.x * 8.0);\n"
	"  vec3 bars = vec3(0.0);\n"
	"  bars += vec3(1.0, 1.0, 1.0) * (1.0 - step(0.5, k));\n"
	"  bars += vec3(1.0, 1.0, 0.0) * (step(0.5, k) - step(1.5, k));\n"
	"  bars += vec3(0.0, 1.0, 1.0) * (step(1.5, k) - step(2.5, k));\n"
	"  bars += vec3(0.0, 1.0, 0.0) * (step(2.5, k) - step(3.5, k));\n"
	"  bars += vec3(1.0, 0.0, 1.0) * (step(3.5, k) - step(4.5, k));\n"
	"  bars += vec3(1.0, 0.0, 0.0) * (step(4.5, k) - step(5.5, k));\n"
	"  bars += vec3(0.0, 0.0, 1.0) * (step(5.5, k) - step(6.5, k));\n"
	"  c = mix(c, bars, 1.0 - step(0.22, uv.y));\n"
	"  vec2 d = uv - vec2(0.5, 0.5);\n"
	"  float r = length(d);\n"
	"  float disc = 1.0 - step(0.20, r);\n"
	"  vec3 dc = vec3(0.15 + 0.85 * (1.0 - r / 0.20)) * vec3(1.0, 0.85, 0.55);\n"
	"  c = mix(c, dc, disc);\n"
	"  gl_FragColor = vec4(c, 1.0);\n"
	"}\n";

static int open_render_node(char *out, size_t n)
{
	const char *cands[] = {
		"/dev/dri/renderD128", "/dev/dri/renderD129",
		"/dev/dri/card0", "/dev/dri/card1", NULL
	};
	for (int i = 0; cands[i]; i++) {
		int fd = open(cands[i], O_RDWR | O_CLOEXEC);
		if (fd >= 0) {
			snprintf(out, n, "%s", cands[i]);
			return fd;
		}
	}
	return -1;
}

static GLuint compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512] = "";
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		fprintf(stderr, "shader: %s\n", log);
		return 0;
	}
	return s;
}

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* Compress a bottom-up RGBA buffer straight into memory.
 *
 * JCS_EXT_RGBA lets libjpeg-turbo read the GL pixel layout as-is, and because
 * we write one scanline at a time we can walk the rows in reverse, which
 * removes the whole flip/convert pass. */
static int encode_jpeg(const unsigned char *rgba, int W, int H, int quality,
		       unsigned char **out, unsigned long *outlen)
{
	struct jpeg_compress_struct cinfo;
	struct jpeg_error_mgr jerr;

	cinfo.err = jpeg_std_error(&jerr);
	jpeg_create_compress(&cinfo);
	jpeg_mem_dest(&cinfo, out, outlen);

	cinfo.image_width = W;
	cinfo.image_height = H;
	cinfo.input_components = 4;
	cinfo.in_color_space = JCS_EXT_RGBA;
	jpeg_set_defaults(&cinfo);
	jpeg_set_quality(&cinfo, quality, TRUE);
	cinfo.comp_info[0].h_samp_factor = 2;
	cinfo.comp_info[0].v_samp_factor = 2;

	jpeg_start_compress(&cinfo, TRUE);
	while (cinfo.next_scanline < cinfo.image_height) {
		size_t src_row = (size_t)(cinfo.image_height - 1 - cinfo.next_scanline);
		JSAMPROW row = (JSAMPROW)(rgba + src_row * (size_t)W * 4);
		jpeg_write_scanlines(&cinfo, &row, 1);
	}
	jpeg_finish_compress(&cinfo);
	jpeg_destroy_compress(&cinfo);
	return 0;
}

int main(int argc, char **argv)
{
	const char *out_path = argc > 1 ? argv[1] : "-";
	int info_only = (strcmp(out_path, "-i") == 0);
	int W = argc > 2 ? atoi(argv[2]) : 1280;
	int H = argc > 3 ? atoi(argv[3]) : 720;
	int quality = argc > 4 ? atoi(argv[4]) : 80;
	float phase = argc > 5 ? (float)atof(argv[5]) : 0.0f;
	int frames = argc > 6 ? atoi(argv[6]) : 1;
	char node[64];
	int fd = -1, rc = 1;
	struct gbm_device *gbm = NULL;
	struct gbm_surface *gsurf = NULL;
	EGLDisplay dpy = EGL_NO_DISPLAY;
	EGLConfig cfg = NULL;
	EGLContext ctx = EGL_NO_CONTEXT;
	EGLSurface surf = EGL_NO_SURFACE;
	EGLint ncfg = 0;
	unsigned char *px = NULL, *jpg = NULL;
	unsigned long jlen = 0;
	GLuint vs = 0, fs = 0, prog = 0, vbo = 0;
	GLint apos = -1, ures = -1, uphase = -1;
	double t0, t1, t2, first_ms = 0, stream_fps = 0;
	unsigned long first_bytes = 0, total_bytes = 0;

	if (W <= 0 || H <= 0 || W > 4096 || H > 4096) {
		fprintf(stderr, "bad size\n");
		return 1;
	}
	if (quality < 1 || quality > 100)
		quality = 80;

	t0 = now_ms();
	fd = open_render_node(node, sizeof(node));
	if (fd < 0) {
		fprintf(stderr, "open DRM node: %s\n", strerror(errno));
		return 1;
	}

	gbm = gbm_create_device(fd);
	if (!gbm) { fprintf(stderr, "gbm_create_device\n"); goto out; }

	PFNEGLGETPLATFORMDISPLAYEXTPROC getPlatformDisplay =
		(void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	dpy = getPlatformDisplay ? getPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL)
				 : eglGetDisplay((EGLNativeDisplayType)gbm);
	if (dpy == EGL_NO_DISPLAY) { fprintf(stderr, "eglGetDisplay\n"); goto out; }

	EGLint maj, min;
	if (!eglInitialize(dpy, &maj, &min)) {
		fprintf(stderr, "eglInitialize 0x%04x\n", eglGetError());
		goto out;
	}

	EGLint wattr[] = {
		EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};
	if (!eglChooseConfig(dpy, wattr, &cfg, 1, &ncfg) || ncfg < 1) {
		fprintf(stderr, "eglChooseConfig\n");
		goto out;
	}

	gsurf = gbm_surface_create(gbm, W, H, GBM_FORMAT_XRGB8888,
				   GBM_BO_USE_RENDERING);
	if (!gsurf) { fprintf(stderr, "gbm_surface_create\n"); goto out; }
	surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)gsurf, NULL);
	if (surf == EGL_NO_SURFACE) {
		fprintf(stderr, "eglCreateWindowSurface 0x%04x\n", eglGetError());
		goto out;
	}

	eglBindAPI(EGL_OPENGL_ES_API);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
	if (ctx == EGL_NO_CONTEXT) { fprintf(stderr, "eglCreateContext\n"); goto out; }
	if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
		fprintf(stderr, "eglMakeCurrent 0x%04x\n", eglGetError());
		goto out;
	}

	if (info_only) {
		printf("vendor=%s\nrenderer=%s\nversion=%s\n",
		       glGetString(GL_VENDOR), glGetString(GL_RENDERER),
		       glGetString(GL_VERSION));
		rc = 0;
		goto out;
	}

	vs = compile(GL_VERTEX_SHADER, VS);
	fs = compile(GL_FRAGMENT_SHADER, FS);
	if (!vs || !fs) goto out;
	prog = glCreateProgram();
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glBindAttribLocation(prog, 0, "pos");
	glLinkProgram(prog);
	GLint ok = 0;
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (!ok) { fprintf(stderr, "link\n"); goto out; }
	glUseProgram(prog);
	apos = glGetAttribLocation(prog, "pos");
	ures = glGetUniformLocation(prog, "res");
	uphase = glGetUniformLocation(prog, "phase");

	static const GLfloat quad[] = {
		-1.f, -1.f,  1.f, -1.f,  -1.f, 1.f,
		-1.f,  1.f,  1.f, -1.f,   1.f, 1.f,
	};
	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(apos);
	glVertexAttribPointer(apos, 2, GL_FLOAT, GL_FALSE, 0, 0);
	glUniform2f(ures, (float)W, (float)H);
	glUniform1f(uphase, phase);
	glViewport(0, 0, W, H);

	glClear(GL_COLOR_BUFFER_BIT);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glFinish();
	t1 = now_ms();

	px = malloc((size_t)W * H * 4);
	if (!px) { fprintf(stderr, "malloc\n"); goto out; }
	glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
	if (glGetError() != GL_NO_ERROR) { fprintf(stderr, "glReadPixels\n"); goto out; }
	t2 = now_ms();

	if (encode_jpeg(px, W, H, quality, &jpg, &jlen) != 0) {
		fprintf(stderr, "jpeg encode\n");
		goto out;
	}

	if (strcmp(out_path, "-") == 0) {
		if (frames > 1)
			printf("--frame\r\nContent-Type: image/jpeg\r\n"
			       "Content-Length: %lu\r\n\r\n", jlen);
		fwrite(jpg, 1, jlen, stdout);
		if (frames > 1)
			printf("\r\n");
		fflush(stdout);
	} else {
		FILE *f = fopen(out_path, "wb");
		if (!f) { fprintf(stderr, "open %s\n", out_path); goto out; }
		fwrite(jpg, 1, jlen, f);
		fclose(f);
	}
	first_ms = t1 - t0;
	first_bytes = jlen;
	total_bytes = jlen;

	/*
	 * Streaming mode: keep the EGL context and the driver alive and emit
	 * multipart/x-mixed-replace parts, so an <img> tag animates without
	 * paying the ~180 ms cold start on every frame.
	 */
	if (frames > 1 && strcmp(out_path, "-") == 0) {
		double fs = now_ms();
		for (int i = 1; i < frames; i++) {
			double fs_frame = now_ms();
			free(jpg); jpg = NULL; jlen = 0;
			glUniform1f(uphase, phase + (float)i * 0.05f);
			glClear(GL_COLOR_BUFFER_BIT);
			glDrawArrays(GL_TRIANGLES, 0, 6);
			glFinish();
			glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
			if (encode_jpeg(px, W, H, quality, &jpg, &jlen) != 0)
				break;
			printf("--frame\r\nContent-Type: image/jpeg\r\n"
			       "Content-Length: %lu\r\n\r\n", jlen);
			fwrite(jpg, 1, jlen, stdout);
			printf("\r\n");
			fflush(stdout);
			total_bytes += jlen;
			{
				double spent = now_ms() - fs_frame;
				if (spent < 60.0)
					usleep((useconds_t)((60.0 - spent) * 1000.0));
			}
		}
		stream_fps = (frames - 1) * 1000.0 / (now_ms() - fs);
	}

	fprintf(stderr,
		"gpu-jpeg %dx%d q=%d  cold+render=%.1f ms  readback=%.1f ms  "
		"encode=%.1f ms  first=%lu B  frames=%d  total=%lu B  stream=%.1f fps\n",
		W, H, quality, first_ms, t2 - t1, now_ms() - t2,
		first_bytes, frames, total_bytes, stream_fps);
	rc = 0;
out:
	free(jpg);
	free(px);
	if (prog) glDeleteProgram(prog);
	if (vbo) glDeleteBuffers(1, &vbo);
	if (dpy != EGL_NO_DISPLAY) {
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
		if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
		eglTerminate(dpy);
	}
	if (gsurf) gbm_surface_destroy(gsurf);
	if (gbm) gbm_device_destroy(gbm);
	if (fd >= 0) close(fd);
	return rc;
}

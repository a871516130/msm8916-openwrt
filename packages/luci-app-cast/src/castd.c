// SPDX-License-Identifier: MIT
/*
 * castd - DLNA MediaRenderer + HLS relay/recorder for OpenWrt
 *
 * 设计目标（与 luci-app-gmediarender 的区别）：
 *   - 不依赖 gstreamer / ffmpeg / libav；只做协议、容器、缓存和转发。
 *   - 直接从 SOAP SetAVTransportURI 取 URL 与 dc:title，不再解析渲染器日志。
 *   - HLS 由 C 自己解析：master/media、AES-128、EXT-X-BYTERANGE、EXT-X-MAP、
 *     直播窗口；分片解密后顺序追加到单个文件，浏览器从中间层边下边播。
 *   - 设备端不转码：H.264/AAC 原样透传；HEVC/AC3 由客户端能力决定。
 *
 * 端点：
 *   DLNA:  /description.xml /scpd/{avt,cm,rc}.xml /ctl/{avt,cm,rc} /evt/{avt,cm,rc}
 *   播放:  /cast/<id>/stream  连续字节流（边下边播/直播）
 *          /cast/<id>/file    Range（已完成文件，可 seek）
 *   API:   /api/tasks /api/status /api/cast /api/task/<id>/{cancel,delete}
 *   页面:  /player?id=<id>&live=0|1&ext=ts|mp4|flv
 *
 * 依赖：libcurl + OpenSSL + jansson + pthread（均为镜像已有依赖）。
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/socket.h>
#include <sys/sendfile.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <sys/ioctl.h>
#include <dirent.h>
#ifdef __linux__
#include <syslog.h>
#endif

#include <curl/curl.h>
#include <jansson.h>
#include <openssl/evp.h>

#define CASTD_VERSION "0.1.0"
#define MAX_HTTP_HDR  32768
#define MAX_HTTP_BODY (1 << 20)
#define MAX_URL       4096
#define MAX_PATH      1024
#define MAX_NAME      192
#define MAX_TASKS     16

/* ------------------------------------------------------------------ */
/* logging / small helpers                                             */
/* ------------------------------------------------------------------ */

static int g_log_syslog = 0;

/* 上游请求头覆盖（线程内）：投屏 App 的 UA/Referer，签名 URL 常与其绑定 */
static __thread const char *g_tl_ua;
static __thread const char *g_tl_ref;

static void logmsg(const char *fmt, ...)
{
	va_list ap;
	char body[1024];
	va_start(ap, fmt);
	vsnprintf(body, sizeof body, fmt, ap);
	va_end(ap);

	char ts[32];
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
	fprintf(stderr, "[castd] %s %s\n", ts, body);
	fflush(stderr);
#ifdef __linux__
	if (g_log_syslog)
		syslog(LOG_INFO, "%s", body);
#endif
}

typedef struct {
	char *p;
	size_t len, cap;
} sbuf;

static void sb_init(sbuf *b) { b->p = NULL; b->len = b->cap = 0; }
static void sb_free(sbuf *b) { free(b->p); sb_init(b); }

static int sb_reserve(sbuf *b, size_t n)
{
	if (b->len + n + 1 <= b->cap)
		return 0;
	size_t nc = b->cap ? b->cap : 1024;
	while (nc < b->len + n + 1)
		nc *= 2;
	char *np = realloc(b->p, nc);
	if (!np)
		return -1;
	b->p = np;
	b->cap = nc;
	return 0;
}

static int sb_add(sbuf *b, const char *d, size_t n)
{
	if (sb_reserve(b, n))
		return -1;
	memcpy(b->p + b->len, d, n);
	b->len += n;
	b->p[b->len] = 0;
	return 0;
}

static int sb_puts(sbuf *b, const char *s) { return sb_add(b, s, strlen(s)); }

static char *xstrdup(const char *s)
{
	if (!s)
		return NULL;
	char *p = strdup(s);
	if (!p)
		abort();
	return p;
}

static char *trim(char *s)
{
	while (*s && isspace((unsigned char)*s))
		s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

static int contains(const char *s, const char *p)
{
	return s && strstr(s, p) != NULL;
}

static void xml_unescape(const char *in, char *out, size_t outsz)
{
	size_t o = 0;
	for (size_t i = 0; in[i] && o + 1 < outsz;) {
		if (in[i] == '&') {
			if (!strncmp(in + i, "&amp;", 5)) { out[o++] = '&'; i += 5; continue; }
			if (!strncmp(in + i, "&lt;", 4)) { out[o++] = '<'; i += 4; continue; }
			if (!strncmp(in + i, "&gt;", 4)) { out[o++] = '>'; i += 4; continue; }
			if (!strncmp(in + i, "&quot;", 6)) { out[o++] = '"'; i += 6; continue; }
			if (!strncmp(in + i, "&apos;", 6)) { out[o++] = '\''; i += 6; continue; }
			if (in[i + 1] == '#') {
				int base = 10;
				size_t j = i + 2;
				if (in[j] == 'x' || in[j] == 'X') { base = 16; j++; }
				unsigned long v = 0;
				size_t k = j;
				while (isxdigit((unsigned char)in[k]) && k < j + 8) {
					int c = in[k];
					v = v * (unsigned)base + (unsigned)(isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10));
					k++;
				}
				if (k > j && in[k] == ';' && v < 0x80) {
					out[o++] = (char)v;
					i = k + 1;
					continue;
				}
			}
		}
		out[o++] = in[i++];
	}
	out[o] = 0;
}

static void xml_escape_into(sbuf *b, const char *in)
{
	for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
		switch (*p) {
		case '&': sb_puts(b, "&amp;"); break;
		case '<': sb_puts(b, "&lt;"); break;
		case '>': sb_puts(b, "&gt;"); break;
		case '"': sb_puts(b, "&quot;"); break;
		case '\'': sb_puts(b, "&apos;"); break;
		default: sb_add(b, (const char *)p, 1); break;
		}
	}
}

/* 最小 JSON 字符串转义（用于手写发现报文） */
static void json_escape_into(sbuf *b, const char *in)
{
	for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
		switch (*p) {
		case '"': sb_puts(b, "\\\""); break;
		case '\\': sb_puts(b, "\\\\"); break;
		case '\n': sb_puts(b, "\\n"); break;
		case '\r': sb_puts(b, "\\r"); break;
		case '\t': sb_puts(b, "\\t"); break;
		default:
			if (*p < 0x20) {
				char u[8];
				snprintf(u, sizeof u, "\\u%04x", *p);
				sb_puts(b, u);
			} else {
				sb_add(b, (const char *)p, 1);
			}
			break;
		}
	}
}

static int xml_find(const char *xml, const char *tag, char *out, size_t outsz)
{
	char open[80], close[80];
	snprintf(open, sizeof open, "<%s>", tag);
	snprintf(close, sizeof close, "</%s>", tag);
	const char *s = strstr(xml, open);
	if (!s)
		return 0;
	s += strlen(open);
	const char *e = strstr(s, close);
	if (!e)
		return 0;
	size_t n = (size_t)(e - s);
	if (n >= outsz)
		n = outsz - 1;
	memcpy(out, s, n);
	out[n] = 0;
	return 1;
}

/* ------------------------------------------------------------------ */
/* config / interface                                                 */
/* ------------------------------------------------------------------ */

static struct {
	int enabled;
	char friendly[64];
	int port;
	char dir[MAX_PATH];
	int max_tasks;
	char ua[256];
	char referer[512];
	long max_bw;
	int prefetch;
	int live_window;
	int allow_public;
	int proto_enabled;
	int log_syslog;
	int proto_port;
} g_cfg;

static char g_lan_ip[64];
static unsigned g_lan_ifindex;
static char g_udn[64];
static volatile int g_running = 1;
static volatile int g_fatal;   /* 关键端口 bind 失败：进程应以非 0 退出 */
static volatile int g_http_ready; /* HTTP 已成功监听 */

static void cfg_default(void)
{
	memset(&g_cfg, 0, sizeof g_cfg);
	g_cfg.enabled = 1;
	g_cfg.friendly[0] = 0;
	g_cfg.port = 49152;
	snprintf(g_cfg.dir, sizeof g_cfg.dir, "/tmp/cast");
	g_cfg.max_tasks = 2;
	snprintf(g_cfg.ua, sizeof g_cfg.ua,
		 "Mozilla/5.0 (Linux; Android 12) AppleWebKit/537.36 "
		 "(KHTML, like Gecko) Chrome/120.0 Mobile Safari/537.36");
	g_cfg.referer[0] = 0;
	g_cfg.max_bw = 4000000;
	g_cfg.prefetch = 3;
	g_cfg.live_window = 6;
	g_cfg.allow_public = 0;
	g_cfg.proto_enabled = 1;
	g_cfg.proto_port = 49153;
	g_cfg.log_syslog = 0;
}

static void uci_get(const char *key, char *out, size_t outsz, const char *def)
{
	char cmd[256];
	snprintf(cmd, sizeof cmd, "uci -q get cast.main.%s 2>/dev/null", key);
	FILE *p = popen(cmd, "r");
	if (!p) {
		snprintf(out, outsz, "%s", def);
		return;
	}
	if (!fgets(out, (int)outsz, p))
		out[0] = 0;
	pclose(p);
	char *s = trim(out);
	if (*s == '\'' || *s == '"') {
		memmove(out, s + 1, strlen(s));
		size_t n = strlen(out);
		if (n && (out[n - 1] == '\'' || out[n - 1] == '"'))
			out[n - 1] = 0;
	} else if (s != out) {
		memmove(out, s, strlen(s) + 1);
	}
	if (!*out)
		snprintf(out, outsz, "%s", def);
}

static void cfg_load(void)
{
	cfg_default();

	char v[512];
	uci_get("enabled", v, sizeof v, "1");
	g_cfg.enabled = atoi(v) ? 1 : 0;
	uci_get("friendly_name", v, sizeof v, "");
	snprintf(g_cfg.friendly, sizeof g_cfg.friendly, "%.*s", (int)sizeof(g_cfg.friendly) - 1, v);
	uci_get("http_port", v, sizeof v, "49152");
	g_cfg.port = atoi(v);
	if (g_cfg.port <= 0 || g_cfg.port > 65535)
		g_cfg.port = 49152;
	uci_get("download_dir", v, sizeof v, "/tmp/cast");
	snprintf(g_cfg.dir, sizeof g_cfg.dir, "%s", v);
	uci_get("max_concurrent", v, sizeof v, "2");
	g_cfg.max_tasks = atoi(v);
	if (g_cfg.max_tasks < 1) g_cfg.max_tasks = 1;
	if (g_cfg.max_tasks > MAX_TASKS) g_cfg.max_tasks = MAX_TASKS;
	uci_get("user_agent", v, sizeof v, g_cfg.ua);
	snprintf(g_cfg.ua, sizeof g_cfg.ua, "%.*s", (int)sizeof(g_cfg.ua) - 1, v);
	uci_get("referer", v, sizeof v, "");
	snprintf(g_cfg.referer, sizeof g_cfg.referer, "%s", v);
	uci_get("max_bandwidth", v, sizeof v, "4000000");
	g_cfg.max_bw = atol(v);
	uci_get("prefetch", v, sizeof v, "3");
	g_cfg.prefetch = atoi(v);
	uci_get("live_window", v, sizeof v, "6");
	g_cfg.live_window = atoi(v);
	uci_get("allow_public", v, sizeof v, "0");
	g_cfg.allow_public = atoi(v) ? 1 : 0;
	uci_get("private_protocol", v, sizeof v, "1");
	g_cfg.proto_enabled = atoi(v) ? 1 : 0;
	uci_get("private_port", v, sizeof v, "49153");
	g_cfg.proto_port = atoi(v);
	if (g_cfg.proto_port <= 0 || g_cfg.proto_port > 65535)
		g_cfg.proto_port = 49153;
	uci_get("log_syslog", v, sizeof v, "0");
	g_cfg.log_syslog = atoi(v) ? 1 : 0;

	/* host 测试覆盖 */
	const char *e;
	if ((e = getenv("CASTD_PORT"))) g_cfg.port = atoi(e);
	if ((e = getenv("CASTD_DIR"))) snprintf(g_cfg.dir, sizeof g_cfg.dir, "%s", e);
	if ((e = getenv("CASTD_UA"))) snprintf(g_cfg.ua, sizeof g_cfg.ua, "%s", e);
	if ((e = getenv("CASTD_REFERER"))) snprintf(g_cfg.referer, sizeof g_cfg.referer, "%s", e);
	if ((e = getenv("CASTD_MAXBW"))) g_cfg.max_bw = atol(e);
	if ((e = getenv("CASTD_MAXTASKS"))) g_cfg.max_tasks = atoi(e);
	if ((e = getenv("CASTD_PROTO_PORT"))) g_cfg.proto_port = atoi(e);
	if ((e = getenv("CASTD_NO_PROTO"))) g_cfg.proto_enabled = 0;
	if ((e = getenv("CASTD_LOG_SYSLOG"))) g_cfg.log_syslog = atoi(e) ? 1 : 0;
}

static int is_private_ip(uint32_t a)
{
	uint32_t h = ntohl(a);
	if ((h >> 24) == 127) return 1;
	if ((h >> 24) == 10) return 1;
	if ((h >> 20) == ((172 << 4) | 1)) return 1; /* 172.16/12 */
	if ((h >> 16) == ((192 << 8) | 168)) return 1;
	if ((h >> 16) == ((169 << 8) | 254)) return 1;
	return 0;
}

static void detect_lan_ip(void)
{
	struct ifaddrs *ifa = NULL, *p;
	g_lan_ip[0] = 0;
	char fallback[64] = "";
	char fallback_if[IFNAMSIZ] = "";
	if (getifaddrs(&ifa) != 0)
		return;
	for (p = ifa; p; p = p->ifa_next) {
		if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET)
			continue;
		struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
		uint32_t a = sin->sin_addr.s_addr;
		if (!is_private_ip(a))
			continue;
		char ip[64];
		inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof ip);
		if (!fallback[0] && (a >> 24) != 127) {
			snprintf(fallback, sizeof fallback, "%s", ip);
			snprintf(fallback_if, sizeof fallback_if, "%s", p->ifa_name);
		}
		if (!strcmp(p->ifa_name, "br-lan")) {
			snprintf(g_lan_ip, sizeof g_lan_ip, "%s", ip);
			g_lan_ifindex = if_nametoindex(p->ifa_name);
			break;
		}
	}
	if (!g_lan_ip[0] && fallback[0]) {
		snprintf(g_lan_ip, sizeof g_lan_ip, "%s", fallback);
		g_lan_ifindex = if_nametoindex(fallback_if);
	}
	if (!g_lan_ip[0])
		snprintf(g_lan_ip, sizeof g_lan_ip, "127.0.0.1");
	freeifaddrs(ifa);
}

static void detect_udn(void)
{
	char mac[64] = "000000000000";
	char host[128] = "castd";
	gethostname(host, sizeof host);
	for (const char *p = host; *p; p++)
		if (*p == '.') { ((char *)host)[p - host] = 0; break; }
	/* 从 br-lan 读 MAC，读不到就用 hostname */
	FILE *f = fopen("/sys/class/net/br-lan/address", "r");
	if (!f)
		f = fopen("/sys/class/net/eth0/address", "r");
	if (f) {
		if (fgets(mac, sizeof mac, f)) {
			char *s = trim(mac);
			memmove(mac, s, strlen(s) + 1);
		}
		fclose(f);
	}
	unsigned char digest[16];
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	unsigned int dl = 0;
	EVP_DigestInit_ex(ctx, EVP_md5(), NULL);
	EVP_DigestUpdate(ctx, host, strlen(host));
	EVP_DigestUpdate(ctx, mac, strlen(mac));
	EVP_DigestFinal_ex(ctx, digest, &dl);
	EVP_MD_CTX_free(ctx);
	snprintf(g_udn, sizeof g_udn,
		 "uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		 digest[0], digest[1], digest[2], digest[3],
		 digest[4], digest[5], digest[6], digest[7],
		 digest[8], digest[9], digest[10], digest[11],
		 digest[12], digest[13], digest[14], digest[15]);
}

static void rmtree(const char *path)
{
	DIR *d = opendir(path);
	if (!d) {
		unlink(path);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char p[MAX_PATH];
		snprintf(p, sizeof p, "%s/%s", path, de->d_name);
		struct stat st;
		if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
			rmtree(p);
		else
			unlink(p);
	}
	closedir(d);
	rmdir(path);
}

static void ensure_dir(const char *path)
{
	char tmp[MAX_PATH];
	snprintf(tmp, sizeof tmp, "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = 0;
			mkdir(tmp, 0755);
			*p = '/';
		}
	}
	mkdir(tmp, 0755);
}

/* 返回 path 所在文件系统可用字节；失败返回 -1 */
static long long disk_free_bytes(const char *path)
{
	struct statvfs vfs;
	if (statvfs(path, &vfs) != 0)
		return -1;
	return (long long)vfs.f_bavail * (long long)vfs.f_frsize;
}

/* 低于阈值返回 0（空间不足），无法判断时按充足处理 */
static int disk_has_room(const char *path, long long need)
{
	long long freeb = disk_free_bytes(path);
	if (freeb < 0)
		return 1;
	long long reserve = 32LL * 1024 * 1024; /* 预留 32MB */
	if (need < 0)
		need = 0;
	return freeb - need >= reserve;
}

/* ------------------------------------------------------------------ */
/* url / filename helpers                                             */
/* ------------------------------------------------------------------ */

/* 去掉查询串（签名参数），用于识别"同一媒体" */
static void url_base(const char *url, char *out, size_t outsz)
{
	snprintf(out, outsz, "%s", url ? url : "");
	char *q = strchr(out, '?');
	if (q)
		*q = 0;
}

static void url_join(const char *base, const char *rel, char *out, size_t outsz)
{
	if (!rel || !*rel) {
		snprintf(out, outsz, "%s", base);
		return;
	}
	if (!strncasecmp(rel, "http://", 7) || !strncasecmp(rel, "https://", 8)) {
		snprintf(out, outsz, "%s", rel);
		return;
	}
	if (rel[0] == '/' && rel[1] == '/') {
		const char *p = strstr(base, "://");
		if (p) {
			size_t n = (size_t)(p - base) + 1;
			if (n >= outsz) n = outsz - 1;
			memcpy(out, base, n);
			out[n] = 0;
			snprintf(out + n, outsz - n, "%s", rel);
			return;
		}
	}
	if (rel[0] == '/') {
		const char *p = strstr(base, "://");
		if (!p) { snprintf(out, outsz, "%s", rel); return; }
		p += 3;
		const char *slash = strchr(p, '/');
		if (!slash) { snprintf(out, outsz, "%s%s", base, rel); return; }
		size_t n = (size_t)(slash - base);
		if (n >= outsz) n = outsz - 1;
		memcpy(out, base, n);
		out[n] = 0;
		snprintf(out + n, outsz - n, "%s", rel);
		return;
	}
	const char *slash = strrchr(base, '/');
	if (!slash) { snprintf(out, outsz, "%s", rel); return; }
	size_t n = (size_t)(slash - base) + 1;
	if (n >= outsz) n = outsz - 1;
	memcpy(out, base, n);
	out[n] = 0;
	snprintf(out + n, outsz - n, "%s", rel);
}

static void url_ext(const char *url, char *out, size_t outsz)
{
	const char *q = strchr(url, '?');
	size_t len = q ? (size_t)(q - url) : strlen(url);
	/* 只扫描最后一个 '/' 之后的路径段，避免把主机名/IP 的点当成扩展名 */
	size_t start = 0;
	for (size_t i = 0; i < len; i++)
		if (url[i] == '/') start = i + 1;
	/* 跳过 scheme 里的 "//" 之后的主机段：'/' 计数已覆盖，start 落在最后一个斜杠后 */
	const char *dot = NULL;
	for (size_t i = start; i < len; i++)
		if (url[i] == '.') dot = url + i;
	if (!dot || (size_t)(dot - url) + 1 >= len) { out[0] = 0; return; }
	size_t n = len - (size_t)(dot - url) - 1;
	/* 扩展名里不应包含 ':' '/' 等 */
	for (size_t i = 0; i < n; i++)
		if (!isalnum((unsigned char)dot[1 + i])) { out[0] = 0; return; }
	if (n >= outsz) n = outsz - 1;
	for (size_t i = 0; i < n; i++)
		out[i] = (char)tolower((unsigned char)dot[1 + i]);
	out[n] = 0;
}

static void url_decode(const char *in, char *out, size_t outsz)
{
	size_t o = 0;
	for (size_t i = 0; in[i] && o + 1 < outsz; i++) {
		if (in[i] == '%' && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
			char t[3] = { in[i + 1], in[i + 2], 0 };
			out[o++] = (char)strtol(t, NULL, 16);
			i += 2;
		} else if (in[i] == '+') {
			out[o++] = ' ';
		} else {
			out[o++] = in[i];
		}
	}
	out[o] = 0;
}

static void url_basename(const char *url, char *out, size_t outsz)
{
	const char *q = strchr(url, '?');
	size_t len = q ? (size_t)(q - url) : strlen(url);
	const char *slash = NULL;
	for (size_t i = 0; i < len; i++)
		if (url[i] == '/') slash = url + i;
	const char *s = slash ? slash + 1 : url;
	size_t n = len - (size_t)(s - url);
	if (n >= outsz) n = outsz - 1;
	memcpy(out, s, n);
	out[n] = 0;
}

static void sanitize_name(const char *in, char *out, size_t outsz)
{
	size_t o = 0;
	if (!in) in = "";
	for (const unsigned char *p = (const unsigned char *)in; *p && o + 1 < outsz; p++) {
		unsigned char c = *p;
		if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
		    c == '"' || c == '<' || c == '>' || c == '|' || c < 32)
			continue;
		out[o++] = (char)c;
	}
	out[o] = 0;
	char *s = trim(out);
	if (s != out)
		memmove(out, s, strlen(s) + 1);
	if (!*out)
		snprintf(out, outsz, "video");
	if (out[0] == '.') {
		memmove(out + 1, out, strlen(out) + 1);
		out[0] = '_';
	}
}

static void platform_of(const char *url, const char *ua, char *out, size_t outsz)
{
	/* 1) 投屏 App 的 UA：最可靠（App 自己的 UA 常含品牌名） */
	static const char *uatab[][2] = {
		{"bili", "哔哩哔哩"}, {"aweme", "抖音"}, {"douyin", "抖音"},
		{"tiktok", "TikTok"}, {"kuaishou", "快手"}, {"kwai", "快手"},
		{"iqiyi", "爱奇艺"}, {"qiyi", "爱奇艺"}, {"youku", "优酷"},
		{"mgtv", "芒果TV"}, {"mango", "芒果TV"},
		{"qqlive", "腾讯"}, {"tencentvideo", "腾讯"}, {"qqvideo", "腾讯"},
		{"weibo", "微博"}, {"xiaohongshu", "小红书"}, {"xhs", "小红书"},
		{"youtube", "YouTube"}, {"twitter", "推特/X"}, {"x-corp", "推特/X"},
	};
	if (ua && *ua) {
		char low[256];
		snprintf(low, sizeof low, "%s", ua);
		for (char *c = low; *c; c++)
			*c = (char)tolower((unsigned char)*c);
		for (size_t i = 0; i < sizeof uatab / sizeof uatab[0]; i++) {
			if (strstr(low, uatab[i][0])) {
				snprintf(out, outsz, "%s", uatab[i][1]);
				return;
			}
		}
	}
	/* 2) URL 域名/特征 */
	static const char *tab[][2] = {
		/* 注意顺序：更具体的域名放前面 */
		{"qqmusic", "QQ音乐"}, {"y.qq.com", "QQ音乐"},
		{"music.163.com", "网易云音乐"}, {"163.com", "网易云音乐"},
		{"bilivideo", "哔哩哔哩"}, {"bilibili", "哔哩哔哩"}, {"upgcxcode", "哔哩哔哩"},
		{"douyinvod", "抖音"}, {"douyin", "抖音"}, {"amemv", "抖音"},
		{"snssdk", "抖音"}, {"bytedance", "抖音"}, {"bytecdn", "抖音"},
		{"tiktokcdn", "TikTok"}, {"tiktokv", "TikTok"}, {"tiktok", "TikTok"},
		{"kuaishou", "快手"}, {"gifshow", "快手"}, {"kwimgs", "快手"},
		{"ixigua", "西瓜视频"}, {"bdxiguavod", "西瓜视频"},
		{"huya", "虎牙"}, {"douyu", "斗鱼"},
		{"weibo", "微博"}, {"sinaimg", "微博"}, {"sina.com.cn", "微博"},
		{"xhscdn", "小红书"}, {"xiaohongshu", "小红书"},
		{"googlevideo", "YouTube"}, {"youtube", "YouTube"},
		{"twimg", "推特/X"}, {"twitter", "推特/X"},
		{"iqiyi", "爱奇艺"}, {"youku", "优酷"},
		{"hifuntv", "芒果TV"}, {"mgtv", "芒果TV"}, {"mango", "芒果TV"},
		{"sohu", "搜狐"}, {"itc.cn", "搜狐"},
		{"haokan", "好看视频"}, {"xiaoniangao", "小年糕"},
		{"qq.com", "腾讯"}, {"gtimg.com", "腾讯"}, {"myqcloud", "腾讯"},
		{"baidu", "百度"},
		{"music", "音乐"}, {"mp3", "音乐"}, {"m4a", "音乐"},
	};
	for (size_t i = 0; i < sizeof tab / sizeof tab[0]; i++) {
		if (contains(url, tab[i][0])) {
			snprintf(out, outsz, "%s", tab[i][1]);
			return;
		}
	}
	snprintf(out, outsz, "视频");
}

static int is_live_url(const char *u)
{
	return contains(u, "/live-") || contains(u, "/live_") ||
	       contains(u, "len=0") || contains(u, "ctype=live");
}

static const char *mime_of_ext(const char *ext)
{
	if (!strcasecmp(ext, "ts")) return "video/mp2t";
	if (!strcasecmp(ext, "mp4") || !strcasecmp(ext, "m4s") || !strcasecmp(ext, "m4v")) return "video/mp4";
	if (!strcasecmp(ext, "flv")) return "video/x-flv";
	if (!strcasecmp(ext, "mkv")) return "video/x-matroska";
	if (!strcasecmp(ext, "webm")) return "video/webm";
	if (!strcasecmp(ext, "mov")) return "video/quicktime";
	if (!strcasecmp(ext, "avi")) return "video/x-msvideo";
	if (!strcasecmp(ext, "3gp")) return "video/3gpp";
	if (!strcasecmp(ext, "mp3")) return "audio/mpeg";
	if (!strcasecmp(ext, "m4a")) return "audio/mp4";
	if (!strcasecmp(ext, "aac")) return "audio/aac";
	if (!strcasecmp(ext, "flac")) return "audio/flac";
	if (!strcasecmp(ext, "ogg") || !strcasecmp(ext, "opus")) return "audio/ogg";
	if (!strcasecmp(ext, "wav")) return "audio/wav";
	if (!strcasecmp(ext, "m3u8")) return "application/vnd.apple.mpegurl";
	if (!strcasecmp(ext, "mpd")) return "application/dash+xml";
	return "application/octet-stream";
}

/* ------------------------------------------------------------------ */
/* HTTP client                                                        */
/* ------------------------------------------------------------------ */

static size_t wr_mem(char *ptr, size_t size, size_t nmemb, void *ud)
{
	sbuf *b = ud;
	size_t n = size * nmemb;
	if (sb_add(b, ptr, n))
		return 0;
	return n;
}

/* 只保留前 N 字节，超出即中止（用于嗅探） */
static size_t wr_cap(char *ptr, size_t size, size_t nmemb, void *ud)
{
	sbuf *b = ud;
	size_t n = size * nmemb;
	if (b->len >= 4096)
		return 0; /* 中止传输 */
	size_t room = 4096 - b->len;
	if (n > room)
		n = room;
	if (sb_add(b, ptr, n))
		return 0;
	return n;
}

static CURL *mkcurl(const char *url, long timeout)
{
	CURL *c = curl_easy_init();
	if (!c)
		return NULL;
	curl_easy_setopt(c, CURLOPT_URL, url);
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_USERAGENT, g_tl_ua ? g_tl_ua : g_cfg.ua);
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
	if (g_tl_ref)
		curl_easy_setopt(c, CURLOPT_REFERER, g_tl_ref);
	else if (g_cfg.referer[0])
		curl_easy_setopt(c, CURLOPT_REFERER, g_cfg.referer);
	return c;
}

static int http_get(const char *url, sbuf *out, long timeout, int *code)
{
	CURL *c = mkcurl(url, timeout);
	if (!c)
		return -1;
	char errbuf[CURL_ERROR_SIZE] = "";
	curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_mem);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
	CURLcode rc = curl_easy_perform(c);
	long hc = 0;
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &hc);
	if (code) *code = (int)hc;
	curl_easy_cleanup(c);
	if (rc != CURLE_OK) {
		logmsg("fetch failed: %s (http %ld, ua=%.48s, %s)",
		       curl_easy_strerror(rc), hc,
		       g_tl_ua ? g_tl_ua : g_cfg.ua, errbuf[0] ? errbuf : "-");
		return -1;
	}
	if (hc < 200 || hc >= 300) {
		logmsg("fetch http %ld: %.120s", hc, url);
		return -1;
	}
	return 0;
}

static int http_get_retry(const char *url, sbuf *out, long timeout, int tries)
{
	for (int i = 0; i < tries; i++) {
		sb_free(out);
		sb_init(out);
		int code = 0;
		if (http_get(url, out, timeout, &code) == 0)
			return 0;
		logmsg("GET %s failed (code %d, try %d/%d)", url, code, i + 1, tries);
		if (i + 1 < tries)
			usleep((useconds_t)(300000 * (i + 1)));
	}
	return -1;
}

/* 嗅探上游类型：返回 1=HLS, 2=DASH, 0=直链；out 保存已读取的开头字节 */
static int sniff_stream(const char *url, sbuf *out)
{
	CURL *c = mkcurl(url, 20);
	if (!c)
		return 0;
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_cap);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
	/* 只取开头，避免把整个大文件拉下来 */
	curl_easy_setopt(c, CURLOPT_RANGE, "0-4095");
	char ctype[128] = "";
	CURLcode rc = curl_easy_perform(c);
	if (rc == CURLE_OK || rc == CURLE_WRITE_ERROR) {
		char *ct = NULL;
		curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &ct);
		if (ct) snprintf(ctype, sizeof ctype, "%s", ct);
	}
	curl_easy_cleanup(c);
	if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR)
		return 0;
	if (contains(ctype, "mpegurl") || contains(ctype, "vnd.apple"))
		return 1;
	if (contains(ctype, "dash+xml"))
		return 2;
	if (out->len > 0) {
		const char *b = out->p;
		while (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n') b++;
		if (!strncmp(b, "#EXTM3U", 7))
			return 1;
		if (strstr(b, "<MPD"))
			return 2;
	}
	return 0;
}

static int http_get_range(const char *url, long long off, long long len,
			  sbuf *out, int *code)
{
	char range[64];
	if (len > 0)
		snprintf(range, sizeof range, "%lld-%lld", off, off + len - 1);
	else
		snprintf(range, sizeof range, "%lld-", off);
	CURL *c = mkcurl(url, 60);
	if (!c)
		return -1;
	curl_easy_setopt(c, CURLOPT_RANGE, range);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_mem);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
	CURLcode rc = curl_easy_perform(c);
	long hc = 0;
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &hc);
	if (code) *code = (int)hc;
	curl_easy_cleanup(c);
	if (rc != CURLE_OK)
		return -1;
	if (hc == 206) {
		if (len > 0 && out->len != (size_t)len) {
			/* 有些服务器返回的范围比请求大，截断 */
			if (out->len > (size_t)len) out->len = (size_t)len;
			if (out->p) out->p[out->len] = 0;
		}
		return 0;
	}
	if (hc == 200) {
		/* 服务器忽略 Range：从完整响应里切片 */
		if (out->len < (size_t)(off + len))
			return -1;
		memmove(out->p, out->p + off, (size_t)len);
		out->len = (size_t)len;
		out->p[out->len] = 0;
		return 0;
	}
	return -1;
}

struct task {
	char id[40];
	char name[MAX_NAME];
	int name_explicit;	/* 标题来自 App/用户（不清单回退覆盖） */
	int no_retry;		/* 永久失败（源失效/磁盘满）：重启不再自动重试 */
	char platform[32];
	char url[MAX_URL];
	int status;
	int live;
	int cancel;
	int stop_req;	/* 直播：手动停止录制（保留文件，按完成处理） */
	long long flv_off;	/* FLV 时长扫描进度（字节） */
	long long flv_dur_ms;	/* 已解析的录制时长（毫秒） */
	long long flv_next_scan;
	long long flv_last_ts;	/* 当前流最后一个标签时间戳 */
	long long flv_base_ts;	/* 当前流基准时间戳，-1=未建立 */
	int flv_partial;	/* 尾部存在不完整标签 */
	long long flv_norm;	/* 时间戳归一化基准（-1=未设置） */
	long long flv_last;	/* 最后一个已写归一化时间戳 */
	long long flv_aframes;	/* AAC 音频帧数（每帧 1024 样本） */
	int flv_rate;		/* 音频采样率 */
	int flv_aac;		/* 已识别 AAC */
	int complete;
	double progress;
	long long size;
	double speed;
	long long total;
	double duration;
	char dir[MAX_PATH];
	char file[256];
	char path[MAX_PATH];
	time_t start;
	long long written;
	long long last_bytes;
	time_t last_t;
	pthread_t th;
	int started;
	int resume;
	int deleted;
	int hls;
	int dash;
	int use_mp4;
	int seg_count;
	int *seg_ready;
	int *seg_fetching;
	struct hls_pl *pl;
	/* DASH 音频轨（视频轨复用 pl / seg_*） */
	struct hls_pl *apl;
	int aseg_count;
	int *aseg_ready;
	int *aseg_fetching;
	char hls_dir[MAX_PATH];
	int seg_done;
	long long last_seq;
	int map_done;
	long long bytes_done;
	double dur_done;
	char media_url[MAX_URL];
	char ua[256];		/* 投屏客户端 UA（签名 URL 常绑定） */
	char referer[512];
	char error[160];
	time_t last_save;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	struct task *next;
};

struct dlctx {
	FILE *f;
	long long written;
	int sanitize;		/* 1=直播 FLV 清洗写入：只落完整标签 */
	volatile int *cancel;	/* 指向任务 cancel 标志：暂停/取消时立即中止 */
	struct task *task;	/* 直播归一化用 */
	unsigned char *pend;
	size_t pend_len, pend_cap;
	void (*progress)(void *, long long);
	void *ud;
	const char *path;	/* 用于磁盘余量检查 */
	int disk_full;		/* 因空间不足中止 */
	long long last_chk;	/* 上次检查余量时的 written */
};

static size_t wr_file(char *ptr, size_t size, size_t nmemb, void *ud)
{
	struct dlctx *c = ud;
	size_t n = size * nmemb;
	if (c->cancel && *c->cancel)
		return 0;	/* 任务已暂停/取消：立即中止传输 */
	/* 每写 4MB 检查一次磁盘余量，低于预留值即中止写盘 */
	if (c->path && (c->written - c->last_chk) >= (4LL << 20)) {
		c->last_chk = c->written;
		if (!disk_has_room(c->path, 0)) {
			c->disk_full = 1;
			logmsg("disk low on %s, aborting download", c->path);
			return 0; /* 中止传输 */
		}
	}
	if (!c->sanitize) {
		size_t w = fwrite(ptr, 1, n, c->f);
		c->written += (long long)w;
		if (c->progress)
			c->progress(c->ud, c->written);
		return w;
	}
	/* 直播：缓冲后只写出完整合法的 FLV 标签，保证文件结构始终正确 */
	if (c->pend_len + n > c->pend_cap) {
		size_t cap = c->pend_len + n + 65536;
		unsigned char *nb = realloc(c->pend, cap);
		if (!nb)
			return 0;
		c->pend = nb;
		c->pend_cap = cap;
	}
	memcpy(c->pend + c->pend_len, ptr, n);
	c->pend_len += n;
	size_t off = 0;
	if (c->written == 0) {
		/* 文件开头写标准 FLV 头（后续连接的头会被丢弃） */
		static const unsigned char hdr[13] = {'F', 'L', 'V', 1, 5, 0, 0, 0, 9, 0, 0, 0, 0};
		if (fwrite(hdr, 1, 13, c->f) == 13)
			c->written = 13;
	}
	while (c->pend_len - off >= 11) {
		unsigned char *p = c->pend + off;
		size_t avail = c->pend_len - off;
		if (p[0] == 'F' && p[1] == 'L' && p[2] == 'V') {
			if (avail < 13)
				break;
			off += 13;	/* 丢弃重复流头 */
			continue;
		}
		int type = p[0];
		if (type != 8 && type != 9 && type != 18) {
			/* 失步：向后找下一个合法标签头或 FLV 头 */
			size_t k = 1;
			while (k + 11 <= avail) {
				if (p[k] == 'F' && p[k + 1] == 'L' && p[k + 2] == 'V')
					break;
				if (p[k] == 8 || p[k] == 9 || p[k] == 18) {
					int sz = (p[k + 1] << 16) | (p[k + 2] << 8) | p[k + 3];
					if (sz <= (1 << 20))
						break;
				}
				k++;
			}
			off += k;
			continue;
		}
		int tsize = (p[1] << 16) | (p[2] << 8) | p[3];
		if (avail < (size_t)(11 + tsize + 4))
			break;	/* 标签未收全，等后续数据 */
		/* 时间戳归一化：B站直播是流内绝对毫秒，归零后播放器才能从头播 */
		if (c->task) {
			long long ts = ((long long)p[7] << 24) | (p[4] << 16) | (p[5] << 8) | p[6];
			if (ts > 0) {
				long long norm = c->task->flv_norm;
				long long last = c->task->flv_last;
				if (norm < 0) {
					norm = ts;
					c->task->flv_norm = norm;
				}
				long long nt = ts - norm;
				if (nt < 0) {
					/* 回退超过基准：以当前标签为新基准，保持单调 */
					norm = ts;
					c->task->flv_norm = norm;
					nt = last;
				} else if (nt < last) {
					nt = last;
				}
				c->task->flv_last = nt;
				p[4] = (nt >> 16) & 0xFF;
				p[5] = (nt >> 8) & 0xFF;
				p[6] = nt & 0xFF;
				p[7] = (nt >> 24) & 0xFF;
			}
		}
		long long pv = ((long long)p[11 + tsize] << 24) | (p[12 + tsize] << 16) |
			       (p[13 + tsize] << 8) | p[14 + tsize];
		if (pv != 11 + tsize) {
			/* 失步：向后找下一个合法标签头或 FLV 头 */
			size_t k = 1;
			while (k + 11 <= avail) {
				if (p[k] == 'F' && p[k + 1] == 'L' && p[k + 2] == 'V')
					break;
				if (p[k] == 8 || p[k] == 9 || p[k] == 18) {
					int sz = (p[k + 1] << 16) | (p[k + 2] << 8) | p[k + 3];
					if (sz <= (1 << 20))
						break;
				}
				k++;
			}
			off += k;
			continue;
		}
		size_t tw = (size_t)(11 + tsize + 4);
		if (fwrite(p, 1, tw, c->f) != tw)
			return 0;
		c->written += (long long)tw;
		off += tw;
	}
	if (off > 0) {
		memmove(c->pend, c->pend + off, c->pend_len - off);
		c->pend_len -= off;
	}
	if (c->progress)
		c->progress(c->ud, c->written);
	return size * nmemb;
}

static int http_download(const char *url, const char *path, int resume,
			 long timeout, void (*progress)(void *, long long), void *ud,
			 int *code, int append, volatile int *cancel, struct task *owner)
{
	if (!disk_has_room(path, 0)) {
		logmsg("disk low on %s, refusing download", path);
		return -2; /* 空间不足 */
	}
	FILE *f = fopen(path, (resume || append) ? "ab" : "wb");
	if (!f)
		return -1;
	CURL *c = mkcurl(url, timeout);
	if (!c) {
		fclose(f);
		return -1;
	}
	struct dlctx ctx = { .f = f, .written = 0, .progress = progress, .ud = ud,
			     .path = path, .cancel = cancel, .task = owner };
	if (append) {
		/* 直播清洗写入：进度从现有文件大小继续 */
		struct stat st;
		if (stat(path, &st) == 0)
			ctx.written = (long long)st.st_size;
		ctx.sanitize = 1;
	}
	char errbuf[CURL_ERROR_SIZE] = "";
	curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_file);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, &ctx);
	if (resume) {
		struct stat st;
		if (stat(path, &st) == 0)
			curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)st.st_size);
	}
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
	CURLcode rc = curl_easy_perform(c);
	long hc = 0;
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &hc);
	if (code) *code = (int)hc;
	curl_easy_cleanup(c);
	fclose(f);
	free(ctx.pend);	/* 连接结束时丢弃未成标签的残余 */
	if (rc != CURLE_OK && ctx.disk_full)
		return -2;
	if (rc != CURLE_OK) {
		logmsg("download failed: %s (http %ld, ua=%.48s, %s)",
		       curl_easy_strerror(rc), hc,
		       g_tl_ua ? g_tl_ua : g_cfg.ua, errbuf[0] ? errbuf : "-");
		return -1;
	}
	if (hc >= 400) {
		/* 4xx/5xx：错误页不能当作媒体内容 */
		logmsg("download http %ld: %.100s", hc, url);
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* AES-128-CBC (HLS, no padding)                                      */
/* ------------------------------------------------------------------ */

static int aes_decrypt(const unsigned char *in, size_t n,
		       const unsigned char *key, const unsigned char *iv,
		       unsigned char **out, size_t *outn)
{
	if (!in || n == 0 || (n % 16) != 0)
		return -1;
	unsigned char *o = malloc(n + 16);
	if (!o)
		return -1;
	EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
	if (!ctx) { free(o); return -1; }
	int l1 = 0, l2 = 0;
	EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), NULL, key, iv);
	EVP_CIPHER_CTX_set_padding(ctx, 0);
	if (!EVP_DecryptUpdate(ctx, o, &l1, in, (int)n)) {
		EVP_CIPHER_CTX_free(ctx); free(o); return -1;
	}
	EVP_DecryptFinal_ex(ctx, o + l1, &l2);
	EVP_CIPHER_CTX_free(ctx);
	*out = o;
	*outn = (size_t)(l1 + l2);
	return 0;
}

struct keyent {
	char url[MAX_URL];
	unsigned char key[16];
	struct keyent *next;
};
static struct keyent *g_keys;
static pthread_mutex_t g_keys_lock = PTHREAD_MUTEX_INITIALIZER;

static int key_fetch(const char *url, unsigned char out[16])
{
	pthread_mutex_lock(&g_keys_lock);
	for (struct keyent *k = g_keys; k; k = k->next) {
		if (!strcmp(k->url, url)) {
			memcpy(out, k->key, 16);
			pthread_mutex_unlock(&g_keys_lock);
			return 0;
		}
	}
	pthread_mutex_unlock(&g_keys_lock);

	sbuf b; sb_init(&b);
	int code = 0;
	if (http_get(url, &b, 20, &code) != 0 || b.len < 16) {
		sb_free(&b);
		return -1;
	}
	unsigned char key[16];
	memcpy(key, b.p, 16);
	sb_free(&b);

	struct keyent *k = calloc(1, sizeof *k);
	if (!k)
		return -1;
	snprintf(k->url, sizeof k->url, "%s", url);
	memcpy(k->key, key, 16);
	pthread_mutex_lock(&g_keys_lock);
	k->next = g_keys;
	g_keys = k;
	pthread_mutex_unlock(&g_keys_lock);
	memcpy(out, key, 16);
	return 0;
}

/* ------------------------------------------------------------------ */
/* HLS playlist                                                       */
/* ------------------------------------------------------------------ */

struct hls_seg {
	char url[MAX_URL];
	long long seq;
	double dur;
	int has_br;
	long long br_off, br_len;
	int has_key;
	char key_url[MAX_URL];
	unsigned char iv[16];
	int has_iv;
};

struct hls_pl {
	struct hls_seg *segs;
	size_t n, cap;
	char map_url[MAX_URL];
	int has_map;
	int unsupported;
	double target;
	int endlist;
	long long media_seq;
	/* DASH 生成 MPD 需要 */
	char codecs[64];
	char mime[64];
	long bandwidth;
	int width, height;
};

static void hls_free(struct hls_pl *pl)
{
	free(pl->segs);
	memset(pl, 0, sizeof *pl);
}

static void hls_add(struct hls_pl *pl, const struct hls_seg *s)
{
	if (pl->n == pl->cap) {
		size_t nc = pl->cap ? pl->cap * 2 : 64;
		struct hls_seg *ns = realloc(pl->segs, nc * sizeof *ns);
		if (!ns) return;
		pl->segs = ns;
		pl->cap = nc;
	}
	pl->segs[pl->n++] = *s;
}

static int parse_attr(const char *line, const char *key, char *out, size_t outsz)
{
	const char *p = line;
	size_t kl = strlen(key);
	while ((p = strstr(p, key))) {
		if ((p == line || p[-1] == ',' || p[-1] == ':') && p[kl] == '=') {
			p += kl + 1;
			const char *s = p;
			if (*s == '"') {
				s++;
				const char *e = strchr(s, '"');
				if (!e) return 0;
				size_t n = (size_t)(e - s);
				if (n >= outsz) n = outsz - 1;
				memcpy(out, s, n);
				out[n] = 0;
				return 1;
			}
			const char *e = s;
			while (*e && *e != ',' && *e != '\r' && *e != '\n') e++;
			size_t n = (size_t)(e - s);
			if (n >= outsz) n = outsz - 1;
			memcpy(out, s, n);
			out[n] = 0;
			return 1;
		}
		p += kl;
	}
	return 0;
}

/* 解析 media playlist；返回 0 成功 */
static int hls_parse_media(const char *base, const char *text, struct hls_pl *pl)
{
	memset(pl, 0, sizeof *pl);
	pl->target = 5.0;

	char *buf = xstrdup(text);
	char *save = NULL;
	double dur = 0;
	int pending_br = 0;
	long long pending_len = 0, pending_off = 0;
	int pending_has_off = 0;
	int cur_key = 0;
	char cur_key_url[MAX_URL] = "";
	unsigned char cur_iv[16];
	int cur_has_iv = 0;
	char cur_map[MAX_URL] = "";
	int cur_has_map = 0;
	char last_url[MAX_URL] = "";
	long long last_br_end = 0;
	int prev_br = 0;

	for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		while (*line == ' ' || *line == '\t') line++;
		size_t l = strlen(line);
		while (l && (line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t'))
			line[--l] = 0;
		if (!*line)
			continue;
		if (!strncmp(line, "#EXT-X-TARGETDURATION:", 22)) {
			pl->target = atof(line + 22);
			continue;
		}
		if (!strncmp(line, "#EXT-X-MEDIA-SEQUENCE:", 22)) {
			pl->media_seq = atoll(line + 22);
			continue;
		}
		if (!strncmp(line, "#EXT-X-ENDLIST", 14)) {
			pl->endlist = 1;
			continue;
		}
		if (!strncmp(line, "#EXT-X-BYTERANGE:", 17)) {
			pending_br = 1;
			pending_len = atoll(line + 17);
			const char *at = strchr(line + 17, '@');
			if (at) { pending_off = atoll(at + 1); pending_has_off = 1; }
			else pending_has_off = 0;
			continue;
		}
		if (!strncmp(line, "#EXT-X-KEY", 10)) {
			char method[32] = "", uri[MAX_URL] = "";
			parse_attr(line, "METHOD", method, sizeof method);
			if (!strcasecmp(method, "NONE")) {
				cur_key = 0;
				cur_key_url[0] = 0;
				cur_has_iv = 0;
				continue;
			}
			if (strcasecmp(method, "AES-128")) {
				/* SAMPLE-AES / DRM 等不支持 */
				pl->unsupported = 1;
				cur_key = 0;
				continue;
			}
			if (!parse_attr(line, "URI", uri, sizeof uri))
				continue;
			url_join(base, uri, cur_key_url, sizeof cur_key_url);
			cur_key = 1;
			char ivs[64] = "";
			if (parse_attr(line, "IV", ivs, sizeof ivs)) {
				const char *h = ivs;
				if (h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h += 2;
				memset(cur_iv, 0, 16);
				size_t hl = strlen(h);
				for (size_t i = 0; i < hl && i < 32; i += 2) {
					char t[3] = { h[i], h[i + 1], 0 };
					cur_iv[i / 2] = (unsigned char)strtol(t, NULL, 16);
				}
				cur_has_iv = 1;
			} else {
				cur_has_iv = 0;
			}
			continue;
		}
		if (!strncmp(line, "#EXT-X-MAP", 10)) {
			char uri[MAX_URL] = "";
			if (parse_attr(line, "URI", uri, sizeof uri)) {
				url_join(base, uri, cur_map, sizeof cur_map);
				cur_has_map = 1;
			}
			continue;
		}
		if (!strncmp(line, "#EXTINF:", 8)) {
			dur = atof(line + 8);
			if (dur < 0) dur = 0;
			continue;
		}
		if (line[0] == '#')
			continue;

		/* URI 行 */
		char joined[MAX_URL];
		url_join(base, line, joined, sizeof joined);
		struct hls_seg s;
		memset(&s, 0, sizeof s);
		snprintf(s.url, sizeof s.url, "%s", joined);
		s.seq = pl->media_seq + (long long)pl->n;
		s.dur = dur;
		if (pending_br) {
			s.has_br = 1;
			s.br_len = pending_len;
			if (pending_has_off)
				s.br_off = pending_off;
			else if (prev_br && !strcmp(last_url, joined))
				s.br_off = last_br_end;
			else
				s.br_off = 0;
			last_br_end = s.br_off + s.br_len;
			snprintf(last_url, sizeof last_url, "%s", joined);
			prev_br = 1;
			pending_br = 0;
		} else {
			prev_br = 0;
			last_url[0] = 0;
		}
		if (cur_key) {
			s.has_key = 1;
			snprintf(s.key_url, sizeof s.key_url, "%s", cur_key_url);
			if (cur_has_iv) {
				memcpy(s.iv, cur_iv, 16);
				s.has_iv = 1;
			}
		}
		if (cur_has_map) {
			pl->has_map = 1;
			snprintf(pl->map_url, sizeof pl->map_url, "%s", cur_map);
		}
		hls_add(pl, &s);
		dur = 0;
	}
	free(buf);
	return 0;
}

struct variant {
	char url[MAX_URL];
	long bw;
};

static int hls_choose_variant(const char *base, const char *text,
			      char *out, size_t outsz)
{
	struct variant *v = NULL;
	size_t n = 0, cap = 0;
	char *buf = xstrdup(text);
	char *save = NULL;
	long bw = 0;
	for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		while (*line == ' ' || *line == '\t') line++;
		size_t l = strlen(line);
		while (l && (line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t'))
			line[--l] = 0;
		if (!*line)
			continue;
		if (!strncmp(line, "#EXT-X-STREAM-INF", 17)) {
			char b[64] = "";
			if (parse_attr(line, "BANDWIDTH", b, sizeof b))
				bw = atol(b);
			continue;
		}
		if (line[0] == '#')
			continue;
		if (n == cap) {
			cap = cap ? cap * 2 : 8;
			v = realloc(v, cap * sizeof *v);
			if (!v) break;
		}
		url_join(base, line, v[n].url, sizeof v[n].url);
		v[n].bw = bw;
		n++;
		bw = 0;
	}
	free(buf);
	if (!n) {
		free(v);
		return -1;
	}
	size_t best = 0;
	long best_bw = -1;
	for (size_t i = 0; i < n; i++) {
		if (g_cfg.max_bw > 0 && v[i].bw > g_cfg.max_bw)
			continue;
		if (v[i].bw > best_bw) { best_bw = v[i].bw; best = i; }
	}
	if (best_bw < 0) {
		/* 全部超过上限：选最小的 */
		best_bw = 0x7fffffff;
		for (size_t i = 0; i < n; i++)
			if (v[i].bw < best_bw) { best_bw = v[i].bw; best = i; }
	}
	snprintf(out, outsz, "%s", v[best].url);
	free(v);
	return 0;
}

/* ------------------------------------------------------------------ */
/* DASH (MPD)                                                          */
/* ------------------------------------------------------------------ */

static int xml_attr(const char *s, const char *key, char *out, size_t outsz)
{
	size_t kl = strlen(key);
	const char *p = s;
	while ((p = strstr(p, key))) {
		if ((p == s || isspace((unsigned char)p[-1]) || p[-1] == '<') && p[kl] == '=') {
			p += kl + 1;
			char q = 0;
			if (*p == '"' || *p == '\'') { q = *p; p++; }
			const char *e = p;
			if (q) { while (*e && *e != q) e++; }
			else { while (*e && !isspace((unsigned char)*e) && *e != '>' && *e != '/') e++; }
			size_t n = (size_t)(e - p);
			if (n >= outsz) n = outsz - 1;
			memcpy(out, p, n);
			out[n] = 0;
			return 1;
		}
		p += kl;
	}
	return 0;
}

static const char *xml_open(const char *s, const char *end, const char *tag)
{
	char open[96];
	snprintf(open, sizeof open, "<%s", tag);
	size_t ol = strlen(open);
	const char *p = s;
	while ((p = strstr(p, open))) {
		if (end && p >= end) return NULL;
		char c = p[ol];
		if (c == '>' || c == '/' || isspace((unsigned char)c))
			return p;
		p += ol;
	}
	return NULL;
}

static const char *xml_close(const char *s, const char *end, const char *tag)
{
	char close[96];
	snprintf(close, sizeof close, "</%s>", tag);
	const char *p = strstr(s, close);
	return (p && (!end || p < end)) ? p : NULL;
}

static int xml_text(const char *start, const char *end, char *out, size_t outsz)
{
	const char *b = strchr(start, '>');
	if (!b || (end && b >= end)) return 0;
	b++;
	const char *e = end ? end : b + strlen(b);
	size_t n = (size_t)(e - b);
	if (n >= outsz) n = outsz - 1;
	memcpy(out, b, n);
	out[n] = 0;
	return 1;
}

static double iso_dur(const char *s)
{
	if (!s || !*s) return 0;
	const char *p = s;
	if (*p == 'P') p++;
	double total = 0, v = 0;
	int inT = 0;
	while (*p) {
		if (*p == 'T') { inT = 1; p++; continue; }
		if (isdigit((unsigned char)*p) || *p == '.') {
			char *np = NULL;
			v = strtod(p, &np);
			p = np;
			continue;
		}
		switch (*p) {
		case 'Y': total += v * 365 * 86400; break;
		case 'M': total += v * (inT ? 60 : 30 * 86400); break;
		case 'W': total += v * 7 * 86400; break;
		case 'D': total += v * 86400; break;
		case 'H': total += v * 3600; break;
		case 'S': total += v; break;
		}
		v = 0;
		p++;
	}
	return total;
}

static void mpd_num(const char *spec, long long v, char *out, size_t outsz)
{
	if (spec[0] == '%') {
		char f[32];
		snprintf(f, sizeof f, "%s", spec);
		char *d = strrchr(f, 'd');
		if (d) {
			*d = 0;
			strncat(f, "lld", sizeof f - strlen(f) - 1);
		}
		snprintf(out, outsz, f, v);
	} else {
		snprintf(out, outsz, "%lld", v);
	}
}

static void mpd_expand(const char *tpl, const char *rep, long bw,
		       long long number, long long time, char *out, size_t outsz)
{
	size_t o = 0;
	const char *p = tpl;
	while (*p && o + 1 < outsz) {
		if (*p != '$') { out[o++] = *p++; continue; }
		const char *e = strchr(p + 1, '$');
		if (!e) { out[o++] = *p++; continue; }
		size_t len = (size_t)(e - p - 1);
		char fmt[80];
		if (len >= sizeof fmt) len = sizeof fmt - 1;
		memcpy(fmt, p + 1, len);
		fmt[len] = 0;
		char val[160] = "";
		if (!strcmp(fmt, "RepresentationID"))
			snprintf(val, sizeof val, "%s", rep ? rep : "");
		else if (!strcmp(fmt, "Bandwidth"))
			snprintf(val, sizeof val, "%ld", bw);
		else if (!strncmp(fmt, "Number", 6))
			mpd_num(fmt + 6, number, val, sizeof val);
		else if (!strncmp(fmt, "Time", 4))
			mpd_num(fmt + 4, time, val, sizeof val);
		else
			snprintf(val, sizeof val, "%s", fmt);
		size_t vl = strlen(val);
		if (o + vl >= outsz) vl = outsz - 1 - o;
		memcpy(out + o, val, vl);
		o += vl;
		p = e + 1;
	}
	out[o] = 0;
}

static void mpd_add_seg(struct hls_pl *pl, const char *base, const char *tpl,
			const char *rep, long bw, long long num, long long time, double dur)
{
	char path[MAX_URL], url[MAX_URL];
	mpd_expand(tpl, rep, bw, num, time, path, sizeof path);
	url_join(base, path, url, sizeof url);
	struct hls_seg s;
	memset(&s, 0, sizeof s);
	snprintf(s.url, sizeof s.url, "%s", url);
	s.seq = num;
	s.dur = dur;
	hls_add(pl, &s);
}

/* 解析一个 AdaptationSet 内选中的 Representation，填充 pl */
static void mpd_parse_track(const char *abase, const char *abody, const char *aend,
			    double period_dur, struct hls_pl *pl)
{
	const char *best = NULL, *best_end = NULL;
	long best_bw = -1;
	const char *rp = abody;
	while ((rp = xml_open(rp, aend, "Representation"))) {
		const char *te = strchr(rp, '>');
		if (!te || te >= aend) break;
		char bws[32] = "";
		xml_attr(rp, "bandwidth", bws, sizeof bws);
		long bw = atol(bws);
		const char *re = xml_close(te, aend, "Representation");
		int accept = !(g_cfg.max_bw > 0 && bw > g_cfg.max_bw);
		if (accept && bw > best_bw) { best_bw = bw; best = rp; best_end = re ? re : te; }
		rp = re ? re + strlen("</Representation>") : te + 1;
	}
	if (!best) { best = abody; best_end = aend; }
	char rep[64] = "";
	xml_attr(best, "id", rep, sizeof rep);
	long bw = best_bw < 0 ? 0 : best_bw;
	pl->bandwidth = bw;
	{
		char cd[64] = "", w[16] = "", h[16] = "";
		if (xml_attr(best, "codecs", cd, sizeof cd))
			snprintf(pl->codecs, sizeof pl->codecs, "%s", cd);
		if (xml_attr(best, "width", w, sizeof w))
			pl->width = atoi(w);
		if (xml_attr(best, "height", h, sizeof h))
			pl->height = atoi(h);
	}

	char base[MAX_URL];
	snprintf(base, sizeof base, "%s", abase);
	{
		const char *b = xml_open(best, best_end, "BaseURL");
		if (b) {
			const char *be = xml_close(b, best_end, "BaseURL");
			char bt[MAX_URL];
			if (xml_text(b, be, bt, sizeof bt)) {
				char j[MAX_URL];
				url_join(abase, bt, j, sizeof j);
				snprintf(base, sizeof base, "%s", j);
			}
		}
	}

	/* SegmentTemplate：Representation 优先，其次 AdaptationSet */
	const char *tpl = xml_open(best, best_end, "SegmentTemplate");
	const char *tpl_end = NULL;
	if (tpl)
		tpl_end = xml_close(tpl, best_end, "SegmentTemplate");
	else {
		tpl = xml_open(abody, aend, "SegmentTemplate");
		if (tpl)
			tpl_end = xml_close(tpl, aend, "SegmentTemplate");
	}
	if (!tpl_end && tpl)
		tpl_end = strchr(tpl, '>');

	if (tpl) {
		char media[MAX_URL] = "", init[MAX_URL] = "", ts[32] = "", dur[32] = "", sn[32] = "";
		xml_attr(tpl, "media", media, sizeof media);
		xml_attr(tpl, "initialization", init, sizeof init);
		xml_attr(tpl, "timescale", ts, sizeof ts);
		xml_attr(tpl, "duration", dur, sizeof dur);
		xml_attr(tpl, "startNumber", sn, sizeof sn);
		long timescale = atol(ts) > 0 ? atol(ts) : 1;
		long long start = 1;
		if (sn[0])
			start = atoll(sn);
		if (start < 0)
			start = 0;
		if (init[0]) {
			char path[MAX_URL], url[MAX_URL];
			mpd_expand(init, rep, bw, start, 0, path, sizeof path);
			url_join(base, path, url, sizeof url);
			snprintf(pl->map_url, sizeof pl->map_url, "%s", url);
			pl->has_map = 1;
		}
		if (!media[0])
			return;
		const char *tl = xml_open(tpl, tpl_end, "SegmentTimeline");
		long long num = start, t = 0;
		if (tl) {
			const char *tle = xml_close(tl, tpl_end, "SegmentTimeline");
			const char *sp = tl;
			while ((sp = xml_open(sp, tle, "S"))) {
				char ta[32] = "", da[32] = "", ra[32] = "";
				xml_attr(sp, "t", ta, sizeof ta);
				xml_attr(sp, "d", da, sizeof da);
				xml_attr(sp, "r", ra, sizeof ra);
				long long d = atoll(da);
				if (ta[0]) t = atoll(ta);
				long long r = ra[0] ? atoll(ra) : 0;
				for (long long k = 0; k <= r; k++) {
					mpd_add_seg(pl, base, media, rep, bw, num, t,
						    (double)d / (double)timescale);
					num++;
					t += d;
				}
				const char *gt = strchr(sp, '>');
				if (!gt) break;
				sp = gt + 1;
			}
		} else if (atoll(dur) > 0 && period_dur > 0) {
			long long d = atoll(dur);
			long long count = (long long)((period_dur * (double)timescale) / (double)d + 0.5);
			if (count < 0) count = 0;
			for (long long i = 0; i < count; i++)
				mpd_add_seg(pl, base, media, rep, bw, start + i, 0,
					    (double)d / (double)timescale);
		}
		return;
	}

	/* SegmentList */
	const char *sl = xml_open(best, best_end, "SegmentList");
	const char *sl_end = NULL;
	if (sl)
		sl_end = xml_close(sl, best_end, "SegmentList");
	else {
		sl = xml_open(abody, aend, "SegmentList");
		if (sl)
			sl_end = xml_close(sl, aend, "SegmentList");
	}
	if (sl) {
		char ts[32] = "", dur[32] = "";
		xml_attr(sl, "timescale", ts, sizeof ts);
		xml_attr(sl, "duration", dur, sizeof dur);
		long timescale = atol(ts) > 0 ? atol(ts) : 1;
		double sd = atoll(dur) > 0 ? (double)atoll(dur) / (double)timescale : 0;
		const char *ini = xml_open(sl, sl_end, "Initialization");
		if (ini) {
			char src[MAX_URL] = "";
			xml_attr(ini, "sourceURL", src, sizeof src);
			if (src[0]) {
				char url[MAX_URL];
				url_join(base, src, url, sizeof url);
				snprintf(pl->map_url, sizeof pl->map_url, "%s", url);
				pl->has_map = 1;
			}
		}
		const char *sp = sl;
		long long n = 0;
		while ((sp = xml_open(sp, sl_end, "SegmentURL"))) {
			char m[MAX_URL] = "";
			xml_attr(sp, "media", m, sizeof m);
			if (m[0]) {
				char url[MAX_URL];
				url_join(base, m, url, sizeof url);
				struct hls_seg s;
				memset(&s, 0, sizeof s);
				snprintf(s.url, sizeof s.url, "%s", url);
				s.seq = n;
				s.dur = sd;
				hls_add(pl, &s);
				n++;
			}
			const char *gt = strchr(sp, '>');
			if (!gt) break;
			sp = gt + 1;
		}
	}
}

/* 解析 MPD；成功返回 0，并填充 video/audio（可能只有一个） */
static int mpd_parse(const char *base, const char *text, struct hls_pl *video, struct hls_pl *audio)
{
	memset(video, 0, sizeof *video);
	memset(audio, 0, sizeof *audio);
	video->target = 4.0;
	audio->target = 4.0;

	double mpd_dur = 0;
	char tmp[64];
	if (xml_attr(text, "mediaPresentationDuration", tmp, sizeof tmp))
		mpd_dur = iso_dur(tmp);
	int dynamic = 0;
	if (xml_attr(text, "type", tmp, sizeof tmp) && !strcmp(tmp, "dynamic"))
		dynamic = 1;

	const char *tend = text + strlen(text);
	char gbase[MAX_URL];
	snprintf(gbase, sizeof gbase, "%s", base);
	{
		const char *b = xml_open(text, tend, "BaseURL");
		if (b) {
			const char *be = xml_close(b, NULL, "BaseURL");
			char bt[MAX_URL];
			if (xml_text(b, be, bt, sizeof bt)) {
				char j[MAX_URL];
				url_join(gbase, bt, j, sizeof j);
				snprintf(gbase, sizeof gbase, "%s", j);
			}
		}
	}

	const char *p = text;
	while ((p = xml_open(p, tend, "Period"))) {
		const char *pte = strchr(p, '>');
		if (!pte) break;
		const char *pclose = xml_close(pte, tend, "Period");
		const char *pbody = pte + 1;
		const char *pend = pclose ? pclose : tend;
		double pdur = mpd_dur;
		char d[64];
		if (xml_attr(p, "duration", d, sizeof d))
			pdur = iso_dur(d);
		if (pdur <= 0)
			pdur = mpd_dur;

		char pbase[MAX_URL];
		snprintf(pbase, sizeof pbase, "%s", gbase);
		{
			const char *b = xml_open(pbody, pend, "BaseURL");
			if (b) {
				const char *be = xml_close(b, pend, "BaseURL");
				char bt[MAX_URL];
				if (xml_text(b, be, bt, sizeof bt)) {
					char j[MAX_URL];
					url_join(gbase, bt, j, sizeof j);
					snprintf(pbase, sizeof pbase, "%s", j);
				}
			}
		}

		const char *ap = pbody;
		while ((ap = xml_open(ap, pend, "AdaptationSet"))) {
			const char *ate = strchr(ap, '>');
			if (!ate) break;
			const char *aclose = xml_close(ate, pend, "AdaptationSet");
			const char *abody = ate + 1;
			const char *aend = aclose ? aclose : pend;
			char mime[64] = "", ct[64] = "";
			xml_attr(ap, "mimeType", mime, sizeof mime);
			xml_attr(ap, "contentType", ct, sizeof ct);
			int is_v = strstr(mime, "video") || !strcmp(ct, "video");
			int is_a = strstr(mime, "audio") || !strcmp(ct, "audio");
			if ((is_v && video->n == 0) || (is_a && audio->n == 0)) {
				char abase[MAX_URL];
				snprintf(abase, sizeof abase, "%s", pbase);
				const char *b = xml_open(abody, aend, "BaseURL");
				if (b) {
					const char *be = xml_close(b, aend, "BaseURL");
					char bt[MAX_URL];
					if (xml_text(b, be, bt, sizeof bt)) {
						char j[MAX_URL];
						url_join(pbase, bt, j, sizeof j);
						snprintf(abase, sizeof abase, "%s", j);
					}
				}
				mpd_parse_track(abase, abody, aend, pdur, is_v ? video : audio);
			}
			ap = aclose ? aclose + strlen("</AdaptationSet>") : aend;
			if (ap <= pbody) break;
		}
		p = pclose ? pclose + strlen("</Period>") : pend;
		if (p <= text) break;
	}

	if (dynamic) {
		video->endlist = 0;
		audio->endlist = 0;
	} else {
		video->endlist = 1;
		audio->endlist = 1;
	}
	return video->n > 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* task engine                                                        */
/* ------------------------------------------------------------------ */

enum {
	TASK_DOWNLOADING = 0,
	TASK_COMPLETED = 1,
	TASK_FAILED = 2,
	TASK_CANCELLED = 3,
	TASK_PAUSED = 4,	/* 暂停：停止下载/录制，保留文件，可继续 */
};


static struct task *g_tasks;
static pthread_mutex_t g_tasks_lock = PTHREAD_MUTEX_INITIALIZER;
static void task_save(struct task *t);
static void flv_scan_duration(struct task *t, const char *path);
static int flv_needs_repair(const char *path);
static void flv_repair(struct task *t, const char *path);
static void task_load_all(void);
static int g_task_count;

static const char *status_str(int s)
{
	switch (s) {
	case TASK_DOWNLOADING: return "downloading";
	case TASK_COMPLETED: return "completed";
	case TASK_FAILED: return "failed";
	case TASK_CANCELLED: return "cancelled";
	case TASK_PAUSED: return "paused";
	default: return "unknown";
	}
}

static struct task *task_find_completed_base(const char *base)
{
	if (!base || !base[0])
		return NULL;
	struct task *t, *found = NULL;
	pthread_mutex_lock(&g_tasks_lock);
	for (t = g_tasks; t && !found; t = t->next) {
		if (t->deleted)
			continue;
		char b[MAX_URL];
		url_base(t->url, b, sizeof b);
		if (strcmp(b, base))
			continue;
		pthread_mutex_lock(&t->lock);
		int st = t->status;
		pthread_mutex_unlock(&t->lock);
		if (st == TASK_COMPLETED)
			found = t;
	}
	pthread_mutex_unlock(&g_tasks_lock);
	return found;
}

static struct task *task_find(const char *id)
{
	struct task *t;
	pthread_mutex_lock(&g_tasks_lock);
	for (t = g_tasks; t; t = t->next)
		if (!strcmp(t->id, id))
			break;
	pthread_mutex_unlock(&g_tasks_lock);
	return t;
}

static void task_set_written(struct task *t, long long n)
{
	pthread_mutex_lock(&t->lock);
	if (n > t->written)
		t->written = n;
	t->bytes_done = t->written;
	t->size = t->written;
	time_t now = time(NULL);
	if (now > t->last_t) {
		long long db = t->written - t->last_bytes;
		if (db < 0) db = 0;
		t->speed = (double)db / (double)(now - t->last_t);
		t->last_t = now;
		t->last_bytes = t->written;
	}
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
}

static void task_update_progress(struct task *t, double pct, double dur)
{
	pthread_mutex_lock(&t->lock);
	if (pct >= 0) t->progress = pct;
	if (dur >= 0) t->duration = dur;
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
}

static void avt_on_task_complete(const char *task_id);

static void task_set_status(struct task *t, int st)
{
	pthread_mutex_lock(&t->lock);
	t->status = st;
	if (st == TASK_COMPLETED)
		t->progress = 100;
	if (st == TASK_COMPLETED || st == TASK_FAILED || st == TASK_CANCELLED)
		t->complete = 1;
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
	task_save(t);
	if (st == TASK_COMPLETED)
		avt_on_task_complete(t->id);
}

static int task_is_cancelled(struct task *t)
{
	int c;
	pthread_mutex_lock(&t->lock);
	c = t->cancel;
	pthread_mutex_unlock(&t->lock);
	return c;
}

static void gen_id(char *out, size_t outsz)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	unsigned int r = (unsigned int)rand();
	snprintf(out, outsz, "%08lx%04x", (unsigned long)tv.tv_sec, r & 0xffff);
}

static struct task *task_create(const char *url, const char *title)
{
	pthread_mutex_lock(&g_tasks_lock);
	int active = 0;
	for (struct task *it = g_tasks; it; it = it->next)
		if (it->status == TASK_DOWNLOADING)
			active++;
	if (active >= g_cfg.max_tasks) {
		pthread_mutex_unlock(&g_tasks_lock);
		logmsg("task limit reached (%d)", g_cfg.max_tasks);
		return NULL;
	}
	pthread_mutex_unlock(&g_tasks_lock);

	struct task *t = calloc(1, sizeof *t);
	if (!t)
		return NULL;
	gen_id(t->id, sizeof t->id);
	snprintf(t->url, sizeof t->url, "%s", url);
	if (g_tl_ua) snprintf(t->ua, sizeof t->ua, "%s", g_tl_ua);
	if (g_tl_ref) snprintf(t->referer, sizeof t->referer, "%s", g_tl_ref);
	sanitize_name(title && *title ? title : "", t->name, sizeof t->name);
	t->name_explicit = (title && *title) ? 1 : 0;
	t->flv_base_ts = -1;
	t->flv_norm = -1;
	t->flv_rate = 48000;
	if (!title || !*title) {
		char base[128];
		url_basename(url, base, sizeof base);
		char *dot = strrchr(base, '.');
		if (dot) *dot = 0;
		sanitize_name(base, t->name, sizeof t->name);
	}
	platform_of(url, t->ua[0] ? t->ua : NULL, t->platform, sizeof t->platform);
	t->status = TASK_DOWNLOADING;
	t->hls = contains(url, ".m3u8");
	t->dash = contains(url, ".mpd");
	t->live = is_live_url(url);
	t->start = time(NULL);
	t->last_t = t->start;
	pthread_mutex_init(&t->lock, NULL);
	pthread_cond_init(&t->cond, NULL);

	pthread_mutex_lock(&g_tasks_lock);
	t->next = g_tasks;
	g_tasks = t;
	g_task_count++;
	pthread_mutex_unlock(&g_tasks_lock);
	task_save(t);
	return t;
}

/* 根据 HLS 类型设置输出扩展名；必须在写文件前调用 */
static int task_prepare_path(struct task *t, const char *ext)
{
	if (t->resume && t->path[0]) {
		if (access(t->path, F_OK) == 0)
			return 0;
		t->resume = 0;
		t->path[0] = 0;
	}
	char dir[MAX_PATH];
	snprintf(dir, sizeof dir, "%s/%s", g_cfg.dir, t->platform);
	ensure_dir(dir);
	snprintf(t->dir, sizeof t->dir, "%s", dir);

	char name[MAX_NAME];
	snprintf(name, sizeof name, "%s", t->name);
	char path[MAX_PATH];
	snprintf(path, sizeof path, "%s/%s%s", dir, name, ext);
	struct stat st;
	if (stat(path, &st) == 0) {
		snprintf(name, sizeof name, "%s-%s", t->name, t->id);
		snprintf(path, sizeof path, "%s/%s%s", dir, name, ext);
	}
	snprintf(t->file, sizeof t->file, "%s%s", name, ext);
	snprintf(t->path, sizeof t->path, "%s", path);
	return 0;
}

static void *task_worker(void *arg);

static void task_start(struct task *t)
{
	pthread_mutex_lock(&t->lock);
	if (t->started) {
		pthread_mutex_unlock(&t->lock);
		return;
	}
	t->started = 1;
	pthread_mutex_unlock(&t->lock);
	if (pthread_create(&t->th, NULL, task_worker, t) == 0) {
		pthread_detach(t->th);
	} else {
		pthread_mutex_lock(&t->lock);
		t->started = 0;
		pthread_mutex_unlock(&t->lock);
		task_set_status(t, TASK_FAILED);
	}
}

static void task_meta_path(struct task *t, char *out, size_t outsz)
{
	snprintf(out, outsz, "%s/.cast/tasks/%s.json", g_cfg.dir, t->id);
}

static void task_seg_path(struct task *t, int idx, char *out, size_t outsz)
{
	const char *ext = t->use_mp4 ? "m4s" : "ts";
	snprintf(out, outsz, "%s/seg_%05d.%s", t->hls_dir, idx, ext);
}

static void task_aseg_path(struct task *t, int idx, char *out, size_t outsz)
{
	snprintf(out, outsz, "%s/aseg_%05d.m4s", t->hls_dir, idx);
}

static void task_save(struct task *t)
{
	if (t->deleted)
		return;
	char path[MAX_PATH], tmp[MAX_PATH + 8];
	char dir[MAX_PATH];
	snprintf(dir, sizeof dir, "%s/.cast/tasks", g_cfg.dir);
	ensure_dir(dir);
	task_meta_path(t, path, sizeof path);

	json_t *o = json_object();
	pthread_mutex_lock(&t->lock);
	json_object_set_new(o, "id", json_string(t->id));
	json_object_set_new(o, "name", json_string(t->name));
	json_object_set_new(o, "name_explicit", json_boolean(t->name_explicit));
	json_object_set_new(o, "platform", json_string(t->platform));
	json_object_set_new(o, "url", json_string(t->url));
	json_object_set_new(o, "status", json_integer(t->status));
	json_object_set_new(o, "live", json_boolean(t->live));
	json_object_set_new(o, "hls", json_boolean(t->hls));
	json_object_set_new(o, "complete", json_boolean(t->complete));
	json_object_set_new(o, "progress", json_real(t->progress));
	json_object_set_new(o, "size", json_integer(t->size));
	json_object_set_new(o, "speed", json_real(t->speed));
	json_object_set_new(o, "total", json_integer(t->total));
	json_object_set_new(o, "duration", json_real(t->duration));
	json_object_set_new(o, "dir", json_string(t->dir));
	json_object_set_new(o, "file", json_string(t->file));
	json_object_set_new(o, "path", json_string(t->path));
	json_object_set_new(o, "start", json_integer(t->start));
	json_object_set_new(o, "written", json_integer(t->written));
	json_object_set_new(o, "bytes_done", json_integer(t->bytes_done));
	json_object_set_new(o, "seg_done", json_integer(t->seg_done));
	json_object_set_new(o, "last_seq", json_integer(t->last_seq));
	json_object_set_new(o, "map_done", json_integer(t->map_done));
	json_object_set_new(o, "media_url", json_string(t->media_url));
	json_object_set_new(o, "ua", json_string(t->ua));
	json_object_set_new(o, "no_retry", json_boolean(t->no_retry));
	json_object_set_new(o, "flv_norm", json_integer(t->flv_norm));
	json_object_set_new(o, "flv_last", json_integer(t->flv_last));
	json_object_set_new(o, "referer", json_string(t->referer));
	json_object_set_new(o, "hls", json_boolean(t->hls));
	json_object_set_new(o, "hls_dir", json_string(t->hls_dir));
	json_object_set_new(o, "seg_count", json_integer(t->seg_count));
	json_object_set_new(o, "use_mp4", json_boolean(t->use_mp4));
	json_object_set_new(o, "dash", json_boolean(t->dash));
	json_object_set_new(o, "aseg_count", json_integer(t->aseg_count));
	json_object_set_new(o, "ua", json_string(t->ua));
	json_object_set_new(o, "error", json_string(t->error));
	pthread_mutex_unlock(&t->lock);

	char *s = json_dumps(o, JSON_COMPACT | JSON_PRESERVE_ORDER);
	json_decref(o);
	if (!s)
		return;
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	if (f) {
		fwrite(s, 1, strlen(s), f);
		fclose(f);
		rename(tmp, path);
	}
	free(s);
}

struct defer_arg {
	struct task *t;
	int resume;
};

/* 大文件修复/扫描放到后台线程，避免阻塞启动（设备 SD 卡上 365MB 需数十秒） */
static void *defer_repair(void *arg)
{
	struct defer_arg *a = arg;
	struct task *t = a->t;
	int do_resume = a->resume;
	free(a);
	if (t->path[0] && access(t->path, F_OK) == 0) {
		if (flv_needs_repair(t->path))
			flv_repair(t, t->path);
		pthread_mutex_lock(&t->lock);
		t->flv_off = 0;
		t->flv_dur_ms = 0;
		t->flv_last_ts = 0;
		t->flv_base_ts = -1;
		t->flv_aframes = 0;
		t->flv_aac = 0;
		t->flv_rate = 48000;
		pthread_mutex_unlock(&t->lock);
		flv_scan_duration(t, t->path);
		struct stat st;
		if (stat(t->path, &st) == 0) {
			pthread_mutex_lock(&t->lock);
			t->written = (long long)st.st_size;
			t->size = (long long)st.st_size;
			pthread_mutex_unlock(&t->lock);
		}
		task_save(t);
	}
	if (do_resume)
		task_start(t);
	return NULL;
}

static void task_load_all(void)
{
	char dir[MAX_PATH];
	snprintf(dir, sizeof dir, "%s/.cast/tasks", g_cfg.dir);
	DIR *d = opendir(dir);
	if (!d)
		return;
	struct task *resume[64];
	int rn = 0;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (de->d_name[0] == '.' || !strstr(de->d_name, ".json"))
			continue;
		char p[MAX_PATH];
		snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
		json_error_t e;
		json_t *o = json_load_file(p, 0, &e);
		if (!o)
			continue;
		struct task *t = calloc(1, sizeof *t);
		if (!t) { json_decref(o); continue; }
		const char *sv;
		if ((sv = json_string_value(json_object_get(o, "id"))))
			snprintf(t->id, sizeof t->id, "%s", sv);
		if (!t->id[0]) { json_decref(o); free(t); continue; }
		if ((sv = json_string_value(json_object_get(o, "name"))))
			snprintf(t->name, sizeof t->name, "%s", sv);
		t->name_explicit = json_is_true(json_object_get(o, "name_explicit"));
		if ((sv = json_string_value(json_object_get(o, "platform"))))
			snprintf(t->platform, sizeof t->platform, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "url"))))
			snprintf(t->url, sizeof t->url, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "dir"))))
			snprintf(t->dir, sizeof t->dir, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "file"))))
			snprintf(t->file, sizeof t->file, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "path"))))
			snprintf(t->path, sizeof t->path, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "media_url"))))
			snprintf(t->media_url, sizeof t->media_url, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "ua"))))
			snprintf(t->ua, sizeof t->ua, "%s", sv);
		t->no_retry = json_is_true(json_object_get(o, "no_retry"));
		t->flv_norm = (long long)json_integer_value(json_object_get(o, "flv_norm"));
		if (!json_object_get(o, "flv_norm"))
			t->flv_norm = -1;
		t->flv_last = (long long)json_integer_value(json_object_get(o, "flv_last"));
		if ((sv = json_string_value(json_object_get(o, "referer"))))
			snprintf(t->referer, sizeof t->referer, "%s", sv);
		if ((sv = json_string_value(json_object_get(o, "hls_dir"))))
			snprintf(t->hls_dir, sizeof t->hls_dir, "%s", sv);
		t->hls = json_is_true(json_object_get(o, "hls"));
		t->seg_count = (int)json_integer_value(json_object_get(o, "seg_count"));
		t->use_mp4 = json_is_true(json_object_get(o, "use_mp4"));
		t->dash = json_is_true(json_object_get(o, "dash"));
		t->aseg_count = (int)json_integer_value(json_object_get(o, "aseg_count"));
		if ((sv = json_string_value(json_object_get(o, "error"))))
			snprintf(t->error, sizeof t->error, "%s", sv);
		t->status = (int)json_integer_value(json_object_get(o, "status"));
		t->live = json_is_true(json_object_get(o, "live"));
		t->complete = json_is_true(json_object_get(o, "complete"));
		t->progress = json_number_value(json_object_get(o, "progress"));
		t->size = (long long)json_integer_value(json_object_get(o, "size"));
		t->total = (long long)json_integer_value(json_object_get(o, "total"));
		t->duration = json_number_value(json_object_get(o, "duration"));
		t->start = (time_t)json_integer_value(json_object_get(o, "start"));
		t->written = (long long)json_integer_value(json_object_get(o, "written"));
		t->bytes_done = (long long)json_integer_value(json_object_get(o, "bytes_done"));
		t->seg_done = (int)json_integer_value(json_object_get(o, "seg_done"));
		t->last_seq = (long long)json_integer_value(json_object_get(o, "last_seq"));
		t->map_done = (int)json_integer_value(json_object_get(o, "map_done"));
		t->last_t = time(NULL);
		t->last_save = t->last_t;
		pthread_mutex_init(&t->lock, NULL);
		pthread_cond_init(&t->cond, NULL);
		pthread_mutex_lock(&g_tasks_lock);
		t->next = g_tasks;
		g_tasks = t;
		g_task_count++;
		pthread_mutex_unlock(&g_tasks_lock);
		json_decref(o);

		int exists = t->hls ? (t->hls_dir[0] && access(t->hls_dir, F_OK) == 0)
				    : (t->path[0] && access(t->path, F_OK) == 0);
		int will_resume = 0;
		if (!t->no_retry &&
		    (t->status == TASK_DOWNLOADING || t->status == TASK_FAILED) && exists) {
			t->resume = 1;
			t->status = TASK_DOWNLOADING;
			t->cancel = 0;
			t->complete = 0;
			will_resume = 1;
		} else if (t->status == TASK_DOWNLOADING) {
			t->status = TASK_FAILED;
		}
		if (t->live && t->path[0] && access(t->path, F_OK) == 0) {
			char tmp[MAX_PATH + 16];
			snprintf(tmp, sizeof tmp, "%s.repair", t->path);
			unlink(tmp);	/* 清理上次中断的残留 */
			struct defer_arg *a = calloc(1, sizeof *a);
			pthread_t th;
			if (a) {
				a->t = t;
				a->resume = will_resume;
			}
			if (a && pthread_create(&th, NULL, defer_repair, a) == 0) {
				pthread_detach(th);
			} else {
				/* 线程创建失败：退回同步修复，保证正确性 */
				free(a);
				if (flv_needs_repair(t->path))
					flv_repair(t, t->path);
				flv_scan_duration(t, t->path);
				if (will_resume && rn < (int)(sizeof resume / sizeof resume[0]))
					resume[rn++] = t;
				will_resume = 0;
			}
		} else if (will_resume) {
			if (rn < (int)(sizeof resume / sizeof resume[0]))
				resume[rn++] = t;
		}
	}
	closedir(d);
	for (int i = 0; i < rn; i++)
		task_start(resume[i]);
}

static void task_resume(struct task *t)
{
	/* 旧 worker 可能还在收尾：最多等 3 秒 */
	for (int i = 0; i < 30; i++) {
		pthread_mutex_lock(&t->lock);
		int running = t->started;
		pthread_mutex_unlock(&t->lock);
		if (!running)
			break;
		usleep(100000);
	}
	pthread_mutex_lock(&t->lock);
	if (t->started || t->status == TASK_DOWNLOADING) {
		pthread_mutex_unlock(&t->lock);
		return;
	}
	t->cancel = 0;
	t->stop_req = 0;
	t->resume = 1;
	t->complete = 0;
	t->status = TASK_DOWNLOADING;
	t->error[0] = 0;
	pthread_mutex_unlock(&t->lock);
	task_save(t);
	task_start(t);
}

/* 暂停：停止下载/录制，保留文件，之后可"继续" */
static void task_pause(struct task *t)
{
	pthread_mutex_lock(&t->lock);
	t->cancel = 1;
	t->status = TASK_PAUSED;
	t->complete = 1;
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
	task_save(t);
}

/* 取消/暂停收尾：暂停保持 PAUSED，避免被覆盖成"已取消" */
static void task_finish_cancelled(struct task *t)
{
	pthread_mutex_lock(&t->lock);
	int paused = (t->status == TASK_PAUSED);
	pthread_mutex_unlock(&t->lock);
	if (!paused)
		task_set_status(t, TASK_CANCELLED);
}

static void task_cancel(struct task *t)
{
	pthread_mutex_lock(&t->lock);
	t->cancel = 1;
	t->status = TASK_CANCELLED;
	t->complete = 1;
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
	task_save(t);
}

/* 停止直播录制：保留已录文件，任务按"已完成"收尾 */
static void task_stop(struct task *t)
{
	pthread_mutex_lock(&t->lock);
	t->stop_req = 1;
	t->cancel = 1;
	t->complete = 1;
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
	task_save(t);
}

static void task_delete(struct task *t)
{
	pthread_mutex_lock(&t->lock);
	t->deleted = 1;
	pthread_mutex_unlock(&t->lock);
	task_cancel(t);
	if (t->hls && t->hls_dir[0])
		rmtree(t->hls_dir);
	else if (t->path[0])
		unlink(t->path);
	char meta[MAX_PATH];
	task_meta_path(t, meta, sizeof meta);
	unlink(meta);

	pthread_mutex_lock(&g_tasks_lock);
	struct task **pp = &g_tasks;
	while (*pp && *pp != t)
		pp = &(*pp)->next;
	if (*pp) {
		*pp = t->next;
		if (g_task_count > 0)
			g_task_count--;
	}
	pthread_mutex_unlock(&g_tasks_lock);
	/* 不 free：worker 可能仍持有指针，deleted 标记会阻止它再写 meta */
}

/* HLS 单个分片下载：返回 0 成功 */
static int hls_fetch_one(const struct hls_seg *s, sbuf *out)
{
	int code = 0;
	int ok;
	if (s->has_br)
		ok = http_get_range(s->url, s->br_off, s->br_len, out, &code) == 0;
	else
		ok = http_get(s->url, out, 60, &code) == 0;
	if (!ok) {
		logmsg("segment failed (%s, code %d)", s->url, code);
		return -1;
	}
	if (s->has_key) {
		unsigned char key[16];
		if (key_fetch(s->key_url, key) != 0) {
			logmsg("key fetch failed: %s", s->key_url);
			return -1;
		}
		unsigned char iv[16];
		if (s->has_iv) {
			memcpy(iv, s->iv, 16);
		} else {
			memset(iv, 0, 16);
			uint64_t seq = (uint64_t)s->seq;
			for (int i = 0; i < 8; i++)
				iv[15 - i] = (unsigned char)(seq >> (8 * i));
		}
		unsigned char *dec = NULL;
		size_t dn = 0;
		if (aes_decrypt((unsigned char *)out->p, out->len, key, iv, &dec, &dn) != 0) {
			logmsg("AES decrypt failed for %s", s->url);
			return -1;
		}
		sb_free(out);
		sb_init(out);
		sb_add(out, (char *)dec, dn);
		free(dec);
	}
	return 0;
}

static int task_write_playlist(struct task *t)
{
	char dir[MAX_PATH], path[MAX_PATH], tmp[MAX_PATH + 8];
	sbuf b;
	sb_init(&b);
	pthread_mutex_lock(&t->lock);
	snprintf(dir, sizeof dir, "%s", t->hls_dir);
	int n = t->seg_count;
	int mp4 = t->use_mp4;
	int live = t->live;
	struct hls_pl *pl = t->pl;
	double maxd = 0;
	if (pl) {
		for (int i = 0; i < n && i < (int)pl->n; i++)
			if (pl->segs[i].dur > maxd)
				maxd = pl->segs[i].dur;
	}
	int target = (int)(maxd + 0.999);
	if (target < 1)
		target = 2;
	char line[160];
	sb_puts(&b, "#EXTM3U\n#EXT-X-VERSION:3\n");
	snprintf(line, sizeof line, "#EXT-X-TARGETDURATION:%d\n", target);
	sb_puts(&b, line);
	sb_puts(&b, "#EXT-X-MEDIA-SEQUENCE:0\n");
	sb_puts(&b, live ? "#EXT-X-PLAYLIST-TYPE:EVENT\n" : "#EXT-X-PLAYLIST-TYPE:VOD\n");
	if (mp4)
		sb_puts(&b, "#EXT-X-MAP:URI=\"init.mp4\"\n");
	for (int i = 0; i < n; i++) {
		double d = (pl && i < (int)pl->n) ? pl->segs[i].dur : 2.0;
		/* URI 用 /cast/<id>/seg/<n> 路由（相对清单解析），不用磁盘文件名 */
		snprintf(line, sizeof line, "#EXTINF:%.3f,\nseg/%d\n", d, i);
		sb_puts(&b, line);
	}
	if (!live)
		sb_puts(&b, "#EXT-X-ENDLIST\n");
	pthread_mutex_unlock(&t->lock);

	snprintf(path, sizeof path, "%s/index.m3u8", dir);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) {
		sb_free(&b);
		return -1;
	}
	fwrite(b.p, 1, b.len, f);
	fclose(f);
	rename(tmp, path);
	sb_free(&b);
	return 0;
}

/* 写本地 DASH MPD：视频/音频分轨，指向 /cast/<id>/dash/<rep>/<n>.m4s */
static int task_write_mpd(struct task *t)
{
	char dir[MAX_PATH], path[MAX_PATH], tmp[MAX_PATH + 8];
	sbuf b;
	sb_init(&b);
	pthread_mutex_lock(&t->lock);
	snprintf(dir, sizeof dir, "%s", t->hls_dir);
	int vn = t->seg_count;
	int an = t->aseg_count;
	int live = t->live;
	struct hls_pl *v = t->pl;
	struct hls_pl *a = t->apl;
	double vmax = 0, amax = 0;
	if (v)
		for (int i = 0; i < vn && i < (int)v->n; i++)
			if (v->segs[i].dur > vmax) vmax = v->segs[i].dur;
	if (a)
		for (int i = 0; i < an && i < (int)a->n; i++)
			if (a->segs[i].dur > amax) amax = a->segs[i].dur;
	double maxd = vmax > amax ? vmax : amax;
	if (maxd <= 0) maxd = 4.0;
	double total = 0;
	if (v)
		for (int i = 0; i < vn && i < (int)v->n; i++)
			total += v->segs[i].dur;
	char line[512];
	sb_puts(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n");
	sb_puts(&b, "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\"");
	snprintf(line, sizeof line, " type=\"%s\"", live ? "dynamic" : "static");
	sb_puts(&b, line);
	if (!live) {
		int ti = (int)(total + 0.999);
		snprintf(line, sizeof line,
			 " mediaPresentationDuration=\"PT%dH%dM%dS\"", ti / 3600, (ti % 3600) / 60, ti % 60);
		sb_puts(&b, line);
	}
	snprintf(line, sizeof line, " minimumUpdatePeriod=\"PT%dS\"", (int)(maxd + 0.999));
	sb_puts(&b, line);
	sb_puts(&b, "><Period id=\"0\">");
	if (v && vn > 0) {
		sb_puts(&b, "<AdaptationSet mimeType=\"");
		sb_puts(&b, v->mime[0] ? v->mime : "video/mp4");
		sb_puts(&b, "\" segmentAlignment=\"true\" startWithSAP=\"1\"><Representation id=\"v\"");
		snprintf(line, sizeof line, " bandwidth=\"%ld\"", v->bandwidth > 0 ? v->bandwidth : 1000000);
		sb_puts(&b, line);
		if (v->width > 0 && v->height > 0) {
			snprintf(line, sizeof line, " width=\"%d\" height=\"%d\"", v->width, v->height);
			sb_puts(&b, line);
		}
		if (v->codecs[0]) {
			sb_puts(&b, " codecs=\"");
			sb_puts(&b, v->codecs);
			sb_puts(&b, "\"");
		}
		sb_puts(&b, "><SegmentTemplate");
		snprintf(line, sizeof line,
			 " timescale=\"1000\" duration=\"%d\" startNumber=\"0\"", (int)(maxd * 1000 + 0.5));
		sb_puts(&b, line);
		sb_puts(&b, " initialization=\"/cast/");
		sb_puts(&b, t->id);
		sb_puts(&b, "/dash/v/init.mp4\" media=\"/cast/");
		sb_puts(&b, t->id);
		sb_puts(&b, "/dash/v/$Number$.m4s\"/></Representation></AdaptationSet>");
	}
	if (a && an > 0) {
		sb_puts(&b, "<AdaptationSet mimeType=\"");
		sb_puts(&b, a->mime[0] ? a->mime : "audio/mp4");
		sb_puts(&b, "\" segmentAlignment=\"true\"><Representation id=\"a\"");
		snprintf(line, sizeof line, " bandwidth=\"%ld\"", a->bandwidth > 0 ? a->bandwidth : 128000);
		sb_puts(&b, line);
		if (a->codecs[0]) {
			sb_puts(&b, " codecs=\"");
			sb_puts(&b, a->codecs);
			sb_puts(&b, "\"");
		}
		sb_puts(&b, "><SegmentTemplate");
		snprintf(line, sizeof line,
			 " timescale=\"1000\" duration=\"%d\" startNumber=\"0\"", (int)(maxd * 1000 + 0.5));
		sb_puts(&b, line);
		sb_puts(&b, " initialization=\"/cast/");
		sb_puts(&b, t->id);
		sb_puts(&b, "/dash/a/init.mp4\" media=\"/cast/");
		sb_puts(&b, t->id);
		sb_puts(&b, "/dash/a/$Number$.m4s\"/></Representation></AdaptationSet>");
	}
	sb_puts(&b, "</Period></MPD>\n");
	pthread_mutex_unlock(&t->lock);

	snprintf(path, sizeof path, "%s/index.mpd", dir);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) {
		sb_free(&b);
		return -1;
	}
	fwrite(b.p, 1, b.len, f);
	fclose(f);
	rename(tmp, path);
	sb_free(&b);
	return 0;
}

static int task_write_mpd(struct task *t);
static int task_fetch_track(struct task *t, int is_audio, int idx);

static int task_fetch_seg(struct task *t, int idx)
{
	return task_fetch_track(t, 0, idx);
}

/* 通用分片下载：is_audio=1 时下载音频轨 */
static int task_fetch_track(struct task *t, int is_audio, int idx)
{
	char dir[MAX_PATH];
	struct hls_seg s;
	int mp4;
	pthread_mutex_lock(&t->lock);
	int *ready = is_audio ? t->aseg_ready : t->seg_ready;
	int *fetching = is_audio ? t->aseg_fetching : t->seg_fetching;
	int count = is_audio ? t->aseg_count : t->seg_count;
	struct hls_pl *pl = is_audio ? t->apl : t->pl;
	if ((!t->hls && !t->dash) || !pl || !ready || !fetching ||
	    idx < 0 || idx >= count) {
		pthread_mutex_unlock(&t->lock);
		/* 重启后已完成任务：内存清单不重建，直接以磁盘文件为准 */
		if ((t->hls || t->dash) && idx >= 0) {
			char p[MAX_PATH];
			if (is_audio)
				task_aseg_path(t, idx, p, sizeof p);
			else
				task_seg_path(t, idx, p, sizeof p);
			if (access(p, F_OK) == 0)
				return 0;
		}
		return -1;
	}
	while (fetching[idx]) {
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 100000000L;
		if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
		pthread_cond_timedwait(&t->cond, &t->lock, &ts);
		if (ready[idx]) {
			pthread_mutex_unlock(&t->lock);
			return 0;
		}
	}
	if (ready[idx]) {
		pthread_mutex_unlock(&t->lock);
		return 0;
	}
	fetching[idx] = 1;
	s = pl->segs[idx];
	snprintf(dir, sizeof dir, "%s", t->hls_dir);
	mp4 = t->use_mp4 || t->dash;
	g_tl_ua = t->ua[0] ? t->ua : NULL;
	g_tl_ref = t->referer[0] ? t->referer : NULL;
	pthread_mutex_unlock(&t->lock);

	sbuf data;
	sb_init(&data);
	int ok = hls_fetch_one(&s, &data) == 0;
	int disk_full = 0;
	size_t len = data.len;
	if (ok && !disk_has_room(dir, (long long)len)) {
		ok = 0;
		disk_full = 1;
		logmsg("disk low, refusing segment %d write (%s)", idx, dir);
	}
	if (ok) {
		char p[MAX_PATH], tmp[MAX_PATH + 8];
		if (is_audio)
			snprintf(p, sizeof p, "%s/aseg_%05d.m4s", dir, idx);
		else
			snprintf(p, sizeof p, "%s/seg_%05d.%s", dir, idx, mp4 ? "m4s" : "ts");
		snprintf(tmp, sizeof tmp, "%s.part", p);
		FILE *f = fopen(tmp, "wb");
		if (f && fwrite(data.p, 1, len, f) == len) {
			fclose(f);
			rename(tmp, p);
		} else {
			ok = 0;
			if (f)
				fclose(f);
			unlink(tmp);
		}
	}
	sb_free(&data);

	pthread_mutex_lock(&t->lock);
	fetching[idx] = 0;
	if (disk_full)
		snprintf(t->error, sizeof t->error, "磁盘空间不足");
	if (ok) {
		ready[idx] = 1;
		t->written += (long long)len;
		t->bytes_done = t->written;
		t->size = t->written;
		if (!t->live && t->seg_count > 0) {
			int d = 0;
			while (d < t->seg_count && t->seg_ready[d])
				d++;
			t->seg_done = d;
			int ad = 0;
			if (t->aseg_count > 0) {
				while (ad < t->aseg_count && t->aseg_ready[ad])
					ad++;
			}
			int total = t->seg_count + t->aseg_count;
			int done = d + ad;
			if (total > 0)
				t->progress = (double)done * 100.0 / (double)total;
		}
	}
	pthread_cond_broadcast(&t->cond);
	pthread_mutex_unlock(&t->lock);
	if (ok)
		task_save(t);
	return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* 清单标题回退：App 未带 dc:title 时从 HLS/DASH 清单取标题            */
/* ------------------------------------------------------------------ */

/* 行内提取 KEY="..." 形式的属性值 */
static int attr_quoted(const char *line, const char *key, char *out, size_t outsz)
{
	size_t kl = strlen(key);
	const char *p = line;
	while ((p = strstr(p, key)) != NULL) {
		const char *eq = p + kl;
		if (eq[0] != '=' || eq[1] != '"') {
			p += kl;
			continue;
		}
		const char *s = eq + 2;
		const char *e = strchr(s, '"');
		if (!e)
			return 0;
		size_t n = (size_t)(e - s);
		if (n >= outsz)
			n = outsz - 1;
		memcpy(out, s, n);
		out[n] = 0;
		return 1;
	}
	return 0;
}

/* HLS: #EXT-X-SESSION-DATA:DATA-ID="title"|"com.apple.title",VALUE="..." */
static int hls_manifest_title(const char *text, char *out, size_t outsz)
{
	out[0] = 0;
	if (!text)
		return 0;
	const char *p = text;
	char line[512];
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t n = nl ? (size_t)(nl - p) : strlen(p);
		if (n >= sizeof line)
			n = sizeof line - 1;
		memcpy(line, p, n);
		line[n] = 0;
		while (n && (line[n - 1] == '\r' || line[n - 1] == ' '))
			line[--n] = 0;
		if (!strncasecmp(line, "#EXT-X-SESSION-DATA:", 20)) {
			char id[128], val[MAX_NAME];
			if (attr_quoted(line, "DATA-ID", id, sizeof id) &&
			    attr_quoted(line, "VALUE", val, sizeof val) &&
			    (!strcasecmp(id, "title") || !strcasecmp(id, "com.apple.title") ||
			     !strcasecmp(id, "com.apple.hls.title"))) {
				snprintf(out, outsz, "%s", val);
				return 1;
			}
		}
		if (!nl)
			break;
		p = nl + 1;
	}
	return 0;
}

/* DASH: <ProgramInformation><Title>...</Title></ProgramInformation> */
static int dash_manifest_title(const char *text, char *out, size_t outsz)
{
	out[0] = 0;
	if (!text)
		return 0;
	const char *pi = strstr(text, "<ProgramInformation");
	if (!pi)
		return 0;
	const char *pe = strstr(pi, "</ProgramInformation>");
	const char *ts = strstr(pi, "<Title>");
	if (!ts || (pe && ts > pe))
		return 0;
	ts += 7;
	const char *te = strstr(ts, "</Title>");
	if (!te || (pe && te > pe))
		return 0;
	size_t n = (size_t)(te - ts);
	char raw[MAX_NAME];
	if (n >= sizeof raw)
		n = sizeof raw - 1;
	memcpy(raw, ts, n);
	raw[n] = 0;
	xml_unescape(raw, out, outsz);
	return out[0] ? 1 : 0;
}

/* 命中则更新任务名（App 明确给了标题时不覆盖），并持久化 */
static void task_title_from_manifest(struct task *t, const char *text, int dash)
{
	if (!t || !text || !text[0] || t->name_explicit)
		return;
	char raw[MAX_NAME];
	int ok = dash ? dash_manifest_title(text, raw, sizeof raw)
		       : hls_manifest_title(text, raw, sizeof raw);
	if (!ok || !raw[0])
		return;
	char name[MAX_NAME];
	sanitize_name(raw, name, sizeof name);
	if (!name[0] || !strcmp(name, t->name))
		return;
	pthread_mutex_lock(&t->lock);
	snprintf(t->name, sizeof t->name, "%s", name);
	pthread_mutex_unlock(&t->lock);
	logmsg("task %s: title from manifest: %s", t->id, name);
	task_save(t);
}

static void *hls_worker(struct task *t)
{
	sbuf pl_text;
	sb_init(&pl_text);
	char media_url[MAX_URL];
	snprintf(media_url, sizeof media_url, "%s", t->url);

	if (t->resume && t->media_url[0]) {
		if (http_get_retry(t->media_url, &pl_text, 30, 1) == 0) {
			snprintf(media_url, sizeof media_url, "%s", t->media_url);
		} else {
			sb_free(&pl_text);
			sb_init(&pl_text);
		}
	}
	if (pl_text.len == 0) {
		if (http_get_retry(media_url, &pl_text, 30, 3) != 0) {
			logmsg("playlist failed: %s", media_url);
			sb_free(&pl_text);
			task_set_status(t, TASK_FAILED);
			return NULL;
		}
	}
	task_title_from_manifest(t, pl_text.p, 0);
	if (contains(pl_text.p, "#EXT-X-STREAM-INF")) {
		if (hls_choose_variant(t->url, pl_text.p, media_url, sizeof media_url) != 0) {
			sb_free(&pl_text);
			task_set_status(t, TASK_FAILED);
			return NULL;
		}
		sb_free(&pl_text);
		sb_init(&pl_text);
		if (http_get_retry(media_url, &pl_text, 30, 3) != 0) {
			sb_free(&pl_text);
			task_set_status(t, TASK_FAILED);
			return NULL;
		}
	}

	struct hls_pl pl;
	if (hls_parse_media(media_url, pl_text.p, &pl) != 0 || pl.n == 0) {
		logmsg("empty/invalid playlist: %s", media_url);
		hls_free(&pl);
		sb_free(&pl_text);
		task_set_status(t, TASK_FAILED);
		return NULL;
	}
	sb_free(&pl_text);
	if (pl.unsupported) {
		logmsg("unsupported encryption (SAMPLE-AES/DRM): %s", media_url);
		hls_free(&pl);
		task_set_status(t, TASK_FAILED);
		return NULL;
	}

	int use_mp4 = pl.has_map;
	double total_dur = 0;
	for (size_t i = 0; i < pl.n; i++)
		total_dur += pl.segs[i].dur;

	char base[MAX_PATH], name[MAX_NAME], dir[MAX_PATH];
	if (t->resume && t->hls_dir[0]) {
		snprintf(dir, sizeof dir, "%s", t->hls_dir);
	} else {
		snprintf(base, sizeof base, "%s/%s", g_cfg.dir, t->platform);
		ensure_dir(base);
		snprintf(name, sizeof name, "%s", t->name);
		snprintf(dir, sizeof dir, "%s/%s", base, name);
		if (access(dir, F_OK) == 0) {
			snprintf(name, sizeof name, "%s-%s", t->name, t->id);
			snprintf(dir, sizeof dir, "%s/%s", base, name);
		}
	}
	ensure_dir(dir);

	pthread_mutex_lock(&t->lock);
	t->hls = 1;
	t->use_mp4 = use_mp4;
	snprintf(t->hls_dir, sizeof t->hls_dir, "%s", dir);
	snprintf(t->dir, sizeof t->dir, "%s", dir);
	snprintf(t->file, sizeof t->file, "index.m3u8");
	snprintf(t->path, sizeof t->path, "%s/index.m3u8", dir);
	t->live = t->live || !pl.endlist;
	t->total = (long long)pl.n;
	t->duration = total_dur;
	if (t->pl) {
		hls_free(t->pl);
		free(t->pl);
	}
	t->pl = malloc(sizeof *t->pl);
	if (!t->pl) {
		pthread_mutex_unlock(&t->lock);
		hls_free(&pl);
		task_set_status(t, TASK_FAILED);
		return NULL;
	}
	*t->pl = pl; /* 接管 segs */
	t->seg_count = (int)pl.n;
	free(t->seg_ready);
	free(t->seg_fetching);
	t->seg_ready = calloc((size_t)t->seg_count, sizeof(int));
	t->seg_fetching = calloc((size_t)t->seg_count, sizeof(int));
	t->written = 0;
	for (int i = 0; i < t->seg_count; i++) {
		char sp[MAX_PATH];
		task_seg_path(t, i, sp, sizeof sp);
		struct stat st;
		if (stat(sp, &st) == 0 && st.st_size > 0) {
			t->seg_ready[i] = 1;
			t->written += (long long)st.st_size;
		}
	}
	int d = 0;
	while (d < t->seg_count && t->seg_ready[d])
		d++;
	t->seg_done = d;
	t->bytes_done = t->written;
	t->size = t->written;
	if (!t->live && t->seg_count > 0)
		t->progress = (double)d * 100.0 / (double)t->seg_count;
	pthread_mutex_unlock(&t->lock);
	task_save(t);

	/* fMP4 init segment */
	if (use_mp4) {
		char init[MAX_PATH], tmp[MAX_PATH + 8];
		snprintf(init, sizeof init, "%s/init.mp4", dir);
		struct stat st;
		if (stat(init, &st) != 0 || st.st_size == 0) {
			sbuf map;
			sb_init(&map);
			if (http_get_retry(pl.map_url, &map, 30, 3) != 0) {
				logmsg("map fetch failed: %s", pl.map_url);
				sb_free(&map);
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			snprintf(tmp, sizeof tmp, "%s.part", init);
			FILE *f = fopen(tmp, "wb");
			if (!f || fwrite(map.p, 1, map.len, f) != map.len) {
				if (f)
					fclose(f);
				unlink(tmp);
				sb_free(&map);
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			fclose(f);
			rename(tmp, init);
			pthread_mutex_lock(&t->lock);
			t->written += (long long)map.len;
			t->bytes_done = t->written;
			t->size = t->written;
			pthread_mutex_unlock(&t->lock);
			sb_free(&map);
			task_save(t);
		} else {
			pthread_mutex_lock(&t->lock);
			t->written += (long long)st.st_size;
			t->bytes_done = t->written;
			t->size = t->written;
			pthread_mutex_unlock(&t->lock);
		}
	}

	task_write_playlist(t);

	int i = 0;
	time_t last_data = time(NULL);
	while (!task_is_cancelled(t)) {
		for (; i < t->seg_count; i++) {
			if (task_is_cancelled(t))
				break;
			pthread_mutex_lock(&t->lock);
			int ready = t->seg_ready[i];
			pthread_mutex_unlock(&t->lock);
			if (!ready) {
				if (task_fetch_seg(t, i) != 0) {
					sleep(2);
					if (task_fetch_seg(t, i) != 0) {
						snprintf(t->error, sizeof t->error, "分片 %d 下载失败", i);
						task_set_status(t, TASK_FAILED);
						return NULL;
					}
				}
			}
			task_save(t);
			last_data = time(NULL);
		}
		if (t->pl->endlist) {
			task_set_status(t, TASK_COMPLETED);
			break;
		}
		if (task_is_cancelled(t))
			break;
		sleep((unsigned)(t->pl->target > 1 ? t->pl->target : 1));
		if (time(NULL) - last_data > 300) {
			logmsg("live stalled: %s", t->url);
			snprintf(t->error, sizeof t->error, "直播中断（长时间无数据）");
			task_set_status(t, TASK_FAILED);
			break;
		}
		sbuf fresh;
		sb_init(&fresh);
		if (http_get_retry(media_url, &fresh, 20, 2) != 0) {
			sb_free(&fresh);
			continue;
		}
		struct hls_pl np;
		if (hls_parse_media(media_url, fresh.p, &np) != 0 || np.n == 0) {
			hls_free(&np);
			sb_free(&fresh);
			continue;
		}
		sb_free(&fresh);

		pthread_mutex_lock(&t->lock);
		long long last = t->pl->n ? t->pl->segs[t->pl->n - 1].seq : -1;
		int oldn = t->seg_count;
		int added = 0;
		for (size_t k = 0; k < np.n; k++) {
			if (np.segs[k].seq > last) {
				hls_add(t->pl, &np.segs[k]);
				added++;
			}
		}
		int newn = (int)t->pl->n;
		if (newn > oldn) {
			int *nr = realloc(t->seg_ready, (size_t)newn * sizeof(int));
			int *nf = realloc(t->seg_fetching, (size_t)newn * sizeof(int));
			if (nr && nf) {
				t->seg_ready = nr;
				t->seg_fetching = nf;
				for (int j = oldn; j < newn; j++) {
					t->seg_ready[j] = 0;
					t->seg_fetching[j] = 0;
				}
				t->seg_count = newn;
			}
		}
		if (np.endlist) {
			t->pl->endlist = 1;
			t->live = 0;
		}
		pthread_mutex_unlock(&t->lock);
		hls_free(&np);

		if (newn > oldn) {
			task_write_playlist(t);
			i = oldn;
			continue;
		}
		if (t->pl->endlist) {
			task_write_playlist(t);
			task_set_status(t, TASK_COMPLETED);
			break;
		}
	}

	if (task_is_cancelled(t))
		task_finish_cancelled(t); /* 保留分片用于续传 */
	return NULL;
}

static void *dash_worker(struct task *t)
{
	sbuf mpd_text;
	sb_init(&mpd_text);
	char mpd_url[MAX_URL];
	snprintf(mpd_url, sizeof mpd_url, "%s", t->url);

	if (t->resume && t->media_url[0]) {
		if (http_get_retry(t->media_url, &mpd_text, 30, 1) == 0)
			snprintf(mpd_url, sizeof mpd_url, "%s", t->media_url);
		else {
			sb_free(&mpd_text);
			sb_init(&mpd_text);
		}
	}
	if (mpd_text.len == 0) {
		if (http_get_retry(mpd_url, &mpd_text, 30, 3) != 0) {
			logmsg("mpd failed: %s", mpd_url);
			sb_free(&mpd_text);
			task_set_status(t, TASK_FAILED);
			return NULL;
		}
	}
	snprintf(t->media_url, sizeof t->media_url, "%s", mpd_url);
	task_title_from_manifest(t, mpd_text.p, 1);

	struct hls_pl vpl, apl;
	if (mpd_parse(mpd_url, mpd_text.p, &vpl, &apl) != 0) {
		logmsg("invalid mpd (no video): %s", mpd_url);
		hls_free(&vpl);
		hls_free(&apl);
		sb_free(&mpd_text);
		task_set_status(t, TASK_FAILED);
		return NULL;
	}
	sb_free(&mpd_text);
	vpl.endlist = !t->live;
	apl.endlist = !t->live;

	char base[MAX_PATH], name[MAX_NAME], dir[MAX_PATH];
	if (t->resume && t->hls_dir[0]) {
		snprintf(dir, sizeof dir, "%s", t->hls_dir);
	} else {
		snprintf(base, sizeof base, "%s/%s", g_cfg.dir, t->platform);
		ensure_dir(base);
		snprintf(name, sizeof name, "%s", t->name);
		snprintf(dir, sizeof dir, "%s/%s", base, name);
		if (access(dir, F_OK) == 0) {
			snprintf(name, sizeof name, "%s-%s", t->name, t->id);
			snprintf(dir, sizeof dir, "%s/%s", base, name);
		}
	}
	ensure_dir(dir);

	pthread_mutex_lock(&t->lock);
	t->hls = 1;
	t->dash = 1;
	t->use_mp4 = 1;
	snprintf(t->hls_dir, sizeof t->hls_dir, "%s", dir);
	snprintf(t->dir, sizeof t->dir, "%s", dir);
	snprintf(t->file, sizeof t->file, "index.mpd");
	snprintf(t->path, sizeof t->path, "%s/index.mpd", dir);
	t->live = t->live || !vpl.endlist;
	double total_dur = 0;
	for (size_t i = 0; i < vpl.n; i++)
		total_dur += vpl.segs[i].dur;
	t->duration = total_dur;
	t->total = (long long)(vpl.n + apl.n);
	if (t->pl) { hls_free(t->pl); free(t->pl); }
	if (t->apl) { hls_free(t->apl); free(t->apl); }
	t->pl = malloc(sizeof *t->pl);
	t->apl = malloc(sizeof *t->apl);
	if (!t->pl || !t->apl) {
		pthread_mutex_unlock(&t->lock);
		hls_free(&vpl);
		hls_free(&apl);
		task_set_status(t, TASK_FAILED);
		return NULL;
	}
	*t->pl = vpl;
	*t->apl = apl;
	t->seg_count = (int)vpl.n;
	t->aseg_count = (int)apl.n;
	free(t->seg_ready);
	free(t->seg_fetching);
	free(t->aseg_ready);
	free(t->aseg_fetching);
	t->seg_ready = calloc((size_t)t->seg_count, sizeof(int));
	t->seg_fetching = calloc((size_t)t->seg_count, sizeof(int));
	t->aseg_ready = t->aseg_count ? calloc((size_t)t->aseg_count, sizeof(int)) : NULL;
	t->aseg_fetching = t->aseg_count ? calloc((size_t)t->aseg_count, sizeof(int)) : NULL;
	t->written = 0;
	for (int i = 0; i < t->seg_count; i++) {
		char sp[MAX_PATH];
		snprintf(sp, sizeof sp, "%s/seg_%05d.m4s", dir, i);
		struct stat st;
		if (stat(sp, &st) == 0 && st.st_size > 0) {
			t->seg_ready[i] = 1;
			t->written += (long long)st.st_size;
		}
	}
	for (int i = 0; i < t->aseg_count; i++) {
		char sp[MAX_PATH];
		snprintf(sp, sizeof sp, "%s/aseg_%05d.m4s", dir, i);
		struct stat st;
		if (stat(sp, &st) == 0 && st.st_size > 0) {
			t->aseg_ready[i] = 1;
			t->written += (long long)st.st_size;
		}
	}
	int d = 0;
	while (d < t->seg_count && t->seg_ready[d])
		d++;
	t->seg_done = d;
	t->bytes_done = t->written;
	t->size = t->written;
	pthread_mutex_unlock(&t->lock);
	task_save(t);

	/* init 段（视频/音频） */
	if (vpl.has_map) {
		char init[MAX_PATH], tmp[MAX_PATH + 8];
		snprintf(init, sizeof init, "%s/init.mp4", dir);
		struct stat st;
		if (stat(init, &st) != 0 || st.st_size == 0) {
			sbuf map;
			sb_init(&map);
			if (http_get_retry(vpl.map_url, &map, 30, 3) != 0) {
				logmsg("v init fetch failed: %s", vpl.map_url);
				sb_free(&map);
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			snprintf(tmp, sizeof tmp, "%s.part", init);
			FILE *f = fopen(tmp, "wb");
			if (!f || fwrite(map.p, 1, map.len, f) != map.len) {
				if (f) fclose(f);
				unlink(tmp);
				sb_free(&map);
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			fclose(f);
			rename(tmp, init);
			pthread_mutex_lock(&t->lock);
			t->written += (long long)map.len;
			t->bytes_done = t->written;
			t->size = t->written;
			pthread_mutex_unlock(&t->lock);
			sb_free(&map);
			task_save(t);
		} else {
			pthread_mutex_lock(&t->lock);
			t->written += (long long)st.st_size;
			t->bytes_done = t->written;
			t->size = t->written;
			pthread_mutex_unlock(&t->lock);
		}
	}
	if (apl.has_map) {
		char init[MAX_PATH], tmp[MAX_PATH + 8];
		snprintf(init, sizeof init, "%s/ainit.mp4", dir);
		struct stat st;
		if (stat(init, &st) != 0 || st.st_size == 0) {
			sbuf map;
			sb_init(&map);
			if (http_get_retry(apl.map_url, &map, 30, 3) == 0) {
				snprintf(tmp, sizeof tmp, "%s.part", init);
				FILE *f = fopen(tmp, "wb");
				if (f && fwrite(map.p, 1, map.len, f) == map.len) {
					fclose(f);
					rename(tmp, init);
					pthread_mutex_lock(&t->lock);
					t->written += (long long)map.len;
					t->bytes_done = t->written;
					t->size = t->written;
					pthread_mutex_unlock(&t->lock);
				} else if (f) {
					fclose(f);
					unlink(tmp);
				}
			}
			sb_free(&map);
			task_save(t);
		}
	}

	task_write_mpd(t);

	int i = 0;
	time_t last_data = time(NULL);
	while (!task_is_cancelled(t)) {
		for (; i < t->seg_count; i++) {
			if (task_is_cancelled(t))
				break;
			pthread_mutex_lock(&t->lock);
			int ready = t->seg_ready[i];
			pthread_mutex_unlock(&t->lock);
			if (!ready) {
				if (task_fetch_track(t, 0, i) != 0) {
					sleep(2);
					if (task_fetch_track(t, 0, i) != 0) {
						snprintf(t->error, sizeof t->error, "视频分片 %d 下载失败", i);
						task_set_status(t, TASK_FAILED);
						return NULL;
					}
				}
			}
			/* 顺带补齐对应音频分片，保证音画同步窗口 */
			if (i < t->aseg_count) {
				pthread_mutex_lock(&t->lock);
				int aready = t->aseg_ready ? t->aseg_ready[i] : 1;
				pthread_mutex_unlock(&t->lock);
				if (!aready)
					task_fetch_track(t, 1, i);
			}
			task_save(t);
			last_data = time(NULL);
		}
		/* 补齐剩余音频分片 */
		for (int j = 0; j < t->aseg_count; j++) {
			if (task_is_cancelled(t))
				break;
			pthread_mutex_lock(&t->lock);
			int aready = t->aseg_ready ? t->aseg_ready[j] : 1;
			pthread_mutex_unlock(&t->lock);
			if (!aready)
				task_fetch_track(t, 1, j);
		}
		if (t->pl->endlist) {
			task_write_mpd(t);
			task_set_status(t, TASK_COMPLETED);
			break;
		}
		if (task_is_cancelled(t))
			break;
		sleep((unsigned)(t->pl->target > 1 ? t->pl->target : 1));
		if (time(NULL) - last_data > 300) {
			logmsg("dash live stalled: %s", t->url);
			snprintf(t->error, sizeof t->error, "直播中断（长时间无数据）");
			task_set_status(t, TASK_FAILED);
			break;
		}
		sbuf fresh;
		sb_init(&fresh);
		if (http_get_retry(mpd_url, &fresh, 20, 2) != 0) {
			sb_free(&fresh);
			continue;
		}
		struct hls_pl nv, na;
		if (mpd_parse(mpd_url, fresh.p, &nv, &na) != 0) {
			hls_free(&nv);
			hls_free(&na);
			sb_free(&fresh);
			continue;
		}
		sb_free(&fresh);
		pthread_mutex_lock(&t->lock);
		long long last = t->pl->n ? t->pl->segs[t->pl->n - 1].seq : -1;
		int oldn = t->seg_count;
		for (size_t k = 0; k < nv.n; k++)
			if (nv.segs[k].seq > last)
				hls_add(t->pl, &nv.segs[k]);
		int newn = (int)t->pl->n;
		if (newn > oldn) {
			int *nr = realloc(t->seg_ready, (size_t)newn * sizeof(int));
			int *nf = realloc(t->seg_fetching, (size_t)newn * sizeof(int));
			if (nr && nf) {
				t->seg_ready = nr;
				t->seg_fetching = nf;
				for (int j = oldn; j < newn; j++) {
					t->seg_ready[j] = 0;
					t->seg_fetching[j] = 0;
				}
				t->seg_count = newn;
			}
		}
		long long alast = t->apl->n ? t->apl->segs[t->apl->n - 1].seq : -1;
		int aoldn = t->aseg_count;
		for (size_t k = 0; k < na.n; k++)
			if (na.segs[k].seq > alast)
				hls_add(t->apl, &na.segs[k]);
		int anewn = (int)t->apl->n;
		if (anewn > aoldn) {
			int *nr = realloc(t->aseg_ready, (size_t)anewn * sizeof(int));
			int *nf = realloc(t->aseg_fetching, (size_t)anewn * sizeof(int));
			if (nr && nf) {
				t->aseg_ready = nr;
				t->aseg_fetching = nf;
				for (int j = aoldn; j < anewn; j++) {
					t->aseg_ready[j] = 0;
					t->aseg_fetching[j] = 0;
				}
				t->aseg_count = anewn;
			}
		}
		if (nv.endlist) {
			t->pl->endlist = 1;
			t->live = 0;
		}
		pthread_mutex_unlock(&t->lock);
		hls_free(&nv);
		hls_free(&na);
		if (newn > oldn || anewn > aoldn) {
			task_write_mpd(t);
			i = oldn;
			continue;
		}
		if (t->pl->endlist) {
			task_write_mpd(t);
			task_set_status(t, TASK_COMPLETED);
			break;
		}
	}

	if (task_is_cancelled(t))
		task_finish_cancelled(t);
	return NULL;
}

/* 向后查找下一个合法 FLV 头（"FLV"+ver1+flags+size9），失步时用 */
static long long flv_find_header(int f, long long from, long long total)
{
	unsigned char buf[65536];
	while (from + 9 <= total) {
		size_t want = sizeof buf;
		if ((long long)want > total - from)
			want = (size_t)(total - from);
		ssize_t r = pread(f, buf, want, (off_t)from);
		if (r < 9)
			return -1;
		for (ssize_t i = 0; i + 9 <= r; i++) {
			if (buf[i] == 'F' && buf[i + 1] == 'L' && buf[i + 2] == 'V' &&
			    buf[i + 3] == 1 && buf[i + 6] == 0 && buf[i + 7] == 0 &&
			    buf[i + 8] == 9)
				return from + i;
		}
		from += (long long)r - 8;
	}
	return -1;
}

/* 标签尾部的 PreviousTagSize 是否与标签大小一致（数据不足时视为通过） */
static int flv_prev_ok(int f, long long off, int size, long long total)
{
	long long pos = off + 11 + size;
	if (pos + 4 > total)
		return 1;
	unsigned char b[4];
	if (pread(f, b, 4, (off_t)pos) != 4)
		return 1;
	long long v = ((long long)b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
	return v == 11 + size;
}

/* 快速判断是否需要修复（重复 FLV 头 / 失步 / 不完整尾部） */
static int flv_needs_repair(const char *path)
{
	int f = open(path, O_RDONLY);
	if (f < 0)
		return 0;
	struct stat st;
	if (fstat(f, &st) != 0) {
		close(f);
		return 0;
	}
	long long total = (long long)st.st_size;
	long long off = 13;
	unsigned char h[11];
	int need = 0, seen_ts = 0;
	while (off + 11 <= total) {
		if (pread(f, h, 11, (off_t)off) != 11) {
			need = 1;
			break;
		}
		if (h[0] == 'F' && h[1] == 'L' && h[2] == 'V') {
			need = 1;	/* 追加的重复流头 */
			break;
		}
		int type = h[0];
		if (type != 8 && type != 9 && type != 18) {
			need = 1;
			break;
		}
		int size = (h[1] << 16) | (h[2] << 8) | h[3];
		long long next = off + 11 + size + 4;
		if (next > total) {
			need = 1;
			break;
		}
		if (!flv_prev_ok(f, off, size, total)) {
			need = 1;
			break;
		}
		if (!seen_ts) {
			long long tsx = ((long long)h[7] << 24) | (h[4] << 16) | (h[5] << 8) | h[6];
			if (tsx > 0) {
				seen_ts = 1;
				if (tsx > 2000)
					need = 1;	/* 时间戳未归零 */
			}
		}
		off = next;
	}
	close(f);
	return need;
}

/* 修复直播 FLV：去掉坏区段与重复流头，重写为连续流（先写临时文件再替换） */
static void flv_repair(struct task *t, const char *path)
{
	int in = open(path, O_RDONLY);
	if (in < 0)
		return;
	char tmp[MAX_PATH + 16];
	snprintf(tmp, sizeof tmp, "%s.repair", path);
	int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out < 0) {
		close(in);
		return;
	}
	struct stat st;
	if (fstat(in, &st) != 0) {
		close(in);
		close(out);
		unlink(tmp);
		return;
	}
	long long total = (long long)st.st_size;
	unsigned char *buf = malloc(256 * 1024);
	if (!buf) {
		close(in);
		close(out);
		unlink(tmp);
		return;
	}
	static const unsigned char flvhdr[13] = {'F', 'L', 'V', 1, 5, 0, 0, 0, 9, 0, 0, 0, 0};
	int ok = (write(out, flvhdr, 13) == 13);
	long long off = 0;
	long long norm = -1;
	long long last = 0;
	unsigned char h[11];
	while (ok && off + 11 <= total) {
		if (pread(in, h, 11, (off_t)off) != 11) {
			ok = 1;	/* 尾部不足一个标签头：丢弃 */
			break;
		}
		if (h[0] == 'F' && h[1] == 'L' && h[2] == 'V') {
			off += 13;
			continue;
		}
		int type = h[0];
		if (type != 8 && type != 9 && type != 18) {
			long long hdr = flv_find_header(in, off + 1, total);
			if (hdr < 0)
				break;
			off = hdr + 13;
			continue;
		}
		int size = (h[1] << 16) | (h[2] << 8) | h[3];
		long long next = off + 11 + size + 4;
		if (next > total)
			break;	/* 不完整尾部：丢弃 */
		if (!flv_prev_ok(in, off, size, total)) {
			/* 失步：跳到下一个 FLV 头 */
			long long hdr = flv_find_header(in, off + 1, total);
			if (hdr < 0)
				break;
			off = hdr + 13;
			continue;
		}
		/* 时间戳归零（B站直播为流内绝对毫秒） */
		long long ts = ((long long)h[7] << 24) | (h[4] << 16) | (h[5] << 8) | h[6];
		if (ts > 0) {
			if (norm < 0) {
				/* 首个时间戳已很小：文件本就归一化，不再处理 */
				norm = (ts > 2000) ? ts : 0;
			}
			long long nt = ts - norm;
			if (nt < 0) {
				norm = ts;
				nt = last;
			} else if (nt < last) {
				nt = last;
			}
			last = nt;
			h[4] = (nt >> 16) & 0xFF;
			h[5] = (nt >> 8) & 0xFF;
			h[6] = nt & 0xFF;
			h[7] = (nt >> 24) & 0xFF;
		}
		if (write(out, h, 11) != 11) {
			ok = 0;
			break;
		}
		long long pos = off + 11, left = next - (off + 11);
		while (left > 0) {
			size_t want = (size_t)(left > 262144 ? 262144 : left);
			ssize_t r = pread(in, buf, want, (off_t)pos);
			if (r <= 0 || write(out, buf, (size_t)r) != r) {
				ok = 0;
				break;
			}
			pos += r;
			left -= r;
		}
		if (!ok)
			break;
		off = next;
	}
	free(buf);
	close(in);
	if (close(out) != 0)
		ok = 0;
	if (ok && t) {
		t->flv_norm = norm;
		t->flv_last = last;
		task_save(t);
	}
	if (ok) {
		struct stat st2;
		if (stat(tmp, &st2) == 0)
			logmsg("flv repair: %s -> %lld bytes (was %lld)", path,
			       (long long)st2.st_size, total);
		rename(tmp, path);
	} else {
		logmsg("flv repair failed: %s", path);
		unlink(tmp);
	}
}

/* 增量扫描 FLV 标签时间戳，得到已录制时长（毫秒） */
static void flv_scan_duration(struct task *t, const char *path)
{
	int f = open(path, O_RDONLY);
	if (f < 0)
		return;
	pthread_mutex_lock(&t->lock);
	long long off = t->flv_off;
	long long done = t->flv_dur_ms;	/* 已结算流的累计时长 */
	long long base = t->flv_base_ts;	/* 当前流基准（-1=无） */
	long long last = t->flv_last_ts;
	long long aframes = t->flv_aframes;
	int rate = t->flv_rate;
	int aac = t->flv_aac;
	pthread_mutex_unlock(&t->lock);
	struct stat st;
	if (fstat(f, &st) != 0) {
		close(f);
		return;
	}
	long long total = (long long)st.st_size;
	int partial = 0;
	if (off == 0)
		off = 13; /* FLV header(9) + PreviousTagSize(4) */
	unsigned char h[11];
	while (off + 11 <= total) {
		if (pread(f, h, 11, (off_t)off) != 11)
			break;
		/* 重连追加的新 FLV 流：结算旧流，基准重置 */
		if (h[0] == 'F' && h[1] == 'L' && h[2] == 'V') {
			if (base >= 0 && last >= base)
				done += last - base;
			base = -1;
			last = 0;
			off += 13;
			continue;
		}
		int type = h[0];
		if (type != 8 && type != 9 && type != 18) {
			/* 失步：向后找下一个 FLV 头；找不到则放弃剩余 */
			long long hdr = flv_find_header(f, off + 1, total);
			if (base >= 0 && last >= base)
				done += last - base;
			base = -1;
			last = 0;
			if (hdr < 0) {
				off = total;
				break;
			}
			off = hdr + 13;
			continue;
		}
		int size = (h[1] << 16) | (h[2] << 8) | h[3];
		long long ts = ((long long)h[7] << 24) | (h[4] << 16) | (h[5] << 8) | h[6];
		long long next = off + 11 + size + 4;
		if (next > total) {
			partial = 1;
			break;
		}
		if (!flv_prev_ok(f, off, size, total)) {
			long long hdr = flv_find_header(f, off + 1, total);
			if (base >= 0 && last >= base)
				done += last - base;
			base = -1;
			last = 0;
			if (hdr < 0) {
				off = total;
				break;
			}
			off = hdr + 13;
			continue;
		}
		if (type == 8) {
			/* 音频：AAC 帧计数（时长 = 帧数*1024/采样率，不受时间戳跳变影响） */
			unsigned char a[16];
			if (pread(f, a, sizeof a, (off_t)(off + 11)) == (ssize_t)sizeof a) {
				if ((a[0] >> 4) == 10) {
					if (a[1] == 0) {
						static const int rates[13] = {96000, 88200, 64000, 48000, 44100,
									     32000, 24000, 22050, 16000, 12000,
									     11025, 8000, 7350};
						int aot = a[2] >> 3;
						int idx = ((a[2] & 7) << 1) | (a[3] >> 7);
						if (idx < 13)
							rate = rates[idx];
						if (aot == 5 || aot == 29)
							rate *= 2;	/* HE-AAC (SBR) */
						aac = 1;
					} else if (a[1] == 1 && aac) {
						aframes++;
					}
				}
			}
		}
		if (ts > 0) {
			/* ts==0 是序列头等元数据标签，不参与计时 */
			if (base < 0)
				base = ts;
			else if (ts < base) {
				/* 时间戳回退：按新流结算 */
				if (last >= base)
					done += last - base;
				base = ts;
			}
			last = ts;
		}
		off = next;
	}
	close(f);
	pthread_mutex_lock(&t->lock);
	t->flv_off = off;
	t->flv_dur_ms = done;
	t->flv_base_ts = base;
	t->flv_last_ts = last;
	t->flv_partial = partial;
	t->flv_aframes = aframes;
	t->flv_rate = rate;
	t->flv_aac = aac;
	if (aac && rate > 0 && aframes > 0)
		/* 音频帧计数：准确的内容时长，不受时间戳跳变/重连影响 */
		t->duration = (double)aframes * 1024.0 / (double)rate;
	else
		t->duration = (double)(done + (base >= 0 && last >= base ? last - base : 0)) / 1000.0;
	pthread_mutex_unlock(&t->lock);
}

static void dl_progress(void *ud, long long n)
{
	struct task *t = ud;
	task_set_written(t, n);
	if (t->live && n - t->flv_next_scan > (2LL << 20)) {
		t->flv_next_scan = n;
		flv_scan_duration(t, t->path);
	}
	time_t now = time(NULL);
	if (now != t->last_save) {
		t->last_save = now;
		task_save(t);
	}
}

static size_t wr_discard(char *p, size_t s, size_t n, void *u)
{
	(void)p;
	(void)u;
	return s * n;
}

static int http_supports_range(const char *url)
{
	CURL *c = mkcurl(url, 15);
	if (!c)
		return 0;
	curl_easy_setopt(c, CURLOPT_RANGE, "0-0");
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_discard);
	CURLcode rc = curl_easy_perform(c);
	long hc = 0;
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &hc);
	curl_easy_cleanup(c);
	return rc == CURLE_OK && hc == 206;
}

static void *direct_worker(struct task *t)
{
	char ext[16];
	url_ext(t->url, ext, sizeof ext);
	if (!ext[0])
		snprintf(ext, sizeof ext, "mp4");
	if (is_live_url(t->url) && !strcmp(ext, "mp4"))
		snprintf(ext, sizeof ext, "flv");
	char fext[32];
	snprintf(fext, sizeof fext, ".%s", ext);
	if (task_prepare_path(t, fext) != 0) {
		task_set_status(t, TASK_FAILED);
		return NULL;
	}

	int live_url = is_live_url(t->url);
	/* 直播始终追加，不做 VOD 的"不支持 Range 就清空重下"处理 */
	int resuming = !live_url && t->resume && t->path[0];
	if (resuming) {
		struct stat st;
		if (stat(t->path, &st) != 0 || st.st_size <= 0) {
			resuming = 0;
			t->resume = 0;
		} else if (!http_supports_range(t->url)) {
			/* 服务器不支持 Range：从头下，避免把完整文件追加到旧文件后面 */
			if (truncate(t->path, 0) != 0) { /* best effort */ }
			resuming = 0;
			t->resume = 0;
			t->bytes_done = 0;
			task_set_written(t, 0);
		}
	}

	if (is_live_url(t->url)) {
		/* 直播：连接结束/断开即重连，持续追加写入，任务保持"录制中" */
		if (t->path[0] && access(t->path, F_OK) == 0 && flv_needs_repair(t->path))
			flv_repair(t, t->path);
		int fails = 0;
		while (!task_is_cancelled(t)) {
			int code = 0;
			int rc = http_download(t->url, t->path, 0, 0, dl_progress, t, &code, 1,
					       &t->cancel, t);
			if (task_is_cancelled(t))
				break;
			if (rc == -2) {
				snprintf(t->error, sizeof t->error, "磁盘空间不足");
				t->no_retry = 1;
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			if (rc != 0 && (code == 403 || code == 404 || code == 410)) {
				/* 签名 URL 过期/失效：重试无意义 */
				snprintf(t->error, sizeof t->error, "直播源已失效 (HTTP %d)", code);
				t->no_retry = 1;
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			flv_scan_duration(t, t->path);
			/* 截断连接中断处的不完整标签，保证下次追加从标签边界开始 */
			if (t->flv_partial) {
				struct stat st2;
				/* 仅当尾部残留小于 1MB（单个不完整标签）才截断，避免误删 */
				if (stat(t->path, &st2) == 0 &&
				    (long long)st2.st_size > t->flv_off &&
				    (long long)st2.st_size - t->flv_off < (1LL << 20) &&
				    truncate(t->path, (off_t)t->flv_off) == 0) {
					logmsg("flv truncate: %s %lld -> %lld", t->path,
					       (long long)st2.st_size, t->flv_off);
					pthread_mutex_lock(&t->lock);
					t->written = t->flv_off;
					t->size = t->flv_off;
					pthread_mutex_unlock(&t->lock);
				}
			}
			if (rc == 0) {
				fails = 0;	/* 服务端正常关闭：直播常见，立即重连 */
			} else if (++fails > 8) {
				snprintf(t->error, sizeof t->error, "直播连接中断");
				task_set_status(t, TASK_FAILED);
				return NULL;
			}
			sleep(fails > 3 ? 3 : 1);
		}
		pthread_mutex_lock(&t->lock);
		int stop_req = t->stop_req;
		pthread_mutex_unlock(&t->lock);
		if (stop_req)
			task_set_status(t, TASK_COMPLETED);
		else
			task_finish_cancelled(t);
		return NULL;
	}

	int code = 0;
	int rc = http_download(t->url, t->path, resuming, 0, dl_progress, t, &code, 0,
			       &t->cancel, NULL);
	int range_ok = (rc != 0 && rc != -2) ? http_supports_range(t->url) : 0;
	for (int attempt = 1; rc != 0 && rc != -2 && attempt <= 2 &&
	     !task_is_cancelled(t); attempt++) {
		struct stat st;
		long long have = (stat(t->path, &st) == 0) ? (long long)st.st_size : 0;
		logmsg("retry %d/2 (code %d, keep %lld bytes)", attempt, code, have);
		sleep(2);
		if (have > 0 && !range_ok) {
			if (truncate(t->path, 0) != 0) { /* best effort */ }
			have = 0;
			task_set_written(t, 0);
		}
		rc = http_download(t->url, t->path, range_ok && have > 0, 0, dl_progress, t, &code, 0,
				   &t->cancel, NULL);
	}
	if (task_is_cancelled(t)) {
		task_finish_cancelled(t); /* 保留文件用于续传 */
		return NULL;
	}
	if (rc == -2) {
		logmsg("direct download aborted: disk full (%s)", t->url);
		snprintf(t->error, sizeof t->error, "磁盘空间不足");
		t->no_retry = 1;
		task_set_status(t, TASK_FAILED);
		return NULL;
	}
	if (rc != 0) {
		if (code == 401 || code == 403 || code == 404 || code == 410)
			t->no_retry = 1;
		logmsg("direct download failed: %s (code %d)", t->url, code);
		snprintf(t->error, sizeof t->error, "下载失败（HTTP %d）", code);
		task_set_status(t, TASK_FAILED);
		return NULL;
	}
	struct stat st;
	if (stat(t->path, &st) == 0) {
		t->bytes_done = (long long)st.st_size;
		task_set_written(t, t->bytes_done);
	}
	task_update_progress(t, 100, -1);
	task_set_status(t, TASK_COMPLETED);
	return NULL;
}

static void *task_worker(void *arg)
{
	struct task *t = arg;
	g_tl_ua = t->ua[0] ? t->ua : NULL;
	g_tl_ref = t->referer[0] ? t->referer : NULL;
	char ext[16] = "";
	url_ext(t->url, ext, sizeof ext);
	int known = !strcmp(ext, "m3u8") || !strcmp(ext, "mpd") ||
		    !strcmp(ext, "mp4") || !strcmp(ext, "flv") ||
		    !strcmp(ext, "ts") || !strcmp(ext, "mkv") ||
		    !strcmp(ext, "webm") || !strcmp(ext, "mov") ||
		    !strcmp(ext, "m4v") || !strcmp(ext, "mp3") ||
		    !strcmp(ext, "m4a") || !strcmp(ext, "aac");
	if (contains(t->url, ".m3u8")) {
		hls_worker(t);
	} else if (t->dash || contains(t->url, ".mpd")) {
		dash_worker(t);
	} else if (!known) {
		/* 无扩展名或未知扩展：嗅探上游类型 */
		sbuf probe;
		sb_init(&probe);
		int kind = sniff_stream(t->url, &probe);
		sb_free(&probe);
		if (kind == 1) {
			t->hls = 1;
			hls_worker(t);
		} else if (kind == 2) {
			t->dash = 1;
			dash_worker(t);
		} else {
			direct_worker(t);
		}
	} else {
		direct_worker(t);
	}
	pthread_mutex_lock(&t->lock);
	t->started = 0;
	pthread_mutex_unlock(&t->lock);
	return NULL;
}

/* ------------------------------------------------------------------ */
/* JSON                                                               */
/* ------------------------------------------------------------------ */

static json_t *task_json(struct task *t)
{
	json_t *o = json_object();
	pthread_mutex_lock(&t->lock);
	json_object_set_new(o, "id", json_string(t->id));
	json_object_set_new(o, "name", json_string(t->name));
	json_object_set_new(o, "platform", json_string(t->platform));
	json_object_set_new(o, "url", json_string(t->url));
	json_object_set_new(o, "status", json_string(status_str(t->status)));
	json_object_set_new(o, "ua", json_string(t->ua));
	json_object_set_new(o, "progress", json_real(t->progress));
	json_object_set_new(o, "size", json_integer(t->size));
	json_object_set_new(o, "speed", json_real(t->speed));
	json_object_set_new(o, "total", json_integer(t->total));
	json_object_set_new(o, "duration", json_real(t->duration));
	json_object_set_new(o, "dir", json_string(t->dir));
	json_object_set_new(o, "file", json_string(t->file));
	json_object_set_new(o, "path", json_string(t->path));
	json_object_set_new(o, "start", json_integer(t->start));
	json_object_set_new(o, "live", json_boolean(t->live));
	json_object_set_new(o, "hls", json_boolean(t->hls));
	json_object_set_new(o, "dash", json_boolean(t->dash));
	json_object_set_new(o, "complete", json_boolean(t->complete));
	json_object_set_new(o, "written", json_integer(t->written));
	json_object_set_new(o, "bytes_done", json_integer(t->bytes_done));
	json_object_set_new(o, "error", json_string(t->error));
	char ext[16] = "";
	url_ext(t->file, ext, sizeof ext);
	json_object_set_new(o, "ext", json_string(ext));
	pthread_mutex_unlock(&t->lock);
	return o;
}

static char *tasks_json(void)
{
	json_t *arr = json_array();
	pthread_mutex_lock(&g_tasks_lock);
	for (struct task *t = g_tasks; t; t = t->next)
		json_array_append_new(arr, task_json(t));
	pthread_mutex_unlock(&g_tasks_lock);
	char *s = json_dumps(arr, JSON_COMPACT);
	json_decref(arr);
	return s;
}

/* ------------------------------------------------------------------ */
/* virtual AVTransport state                                          */
/* ------------------------------------------------------------------ */

static struct {
	pthread_mutex_t lock;
	char uri[MAX_URL];
	char meta[8192];
	char title[MAX_NAME];
	char task_id[40];
	int state; /* 0 NO_MEDIA, 1 STOPPED, 2 PLAYING, 3 PAUSED, 4 TRANSITIONING */
	time_t start;
	double base_pos;
	double duration;
	char play_mode[32];
	/* 预置下一集（SetNextAVTransportURI） */
	char next_uri[MAX_URL];
	char next_meta[8192];
	char next_title[MAX_NAME];
	char next_ua[256];
	char next_ref[512];
} g_avt = { .lock = PTHREAD_MUTEX_INITIALIZER, .state = 1 };

static int g_volume = 100;
static int g_mute = 0;

static const char *avt_state_str(int s)
{
	switch (s) {
	case 2: return "PLAYING";
	case 3: return "PAUSED_PLAYBACK";
	case 4: return "TRANSITIONING";
	case 1: return "STOPPED";
	default: return "NO_MEDIA_PRESENT";
	}
}

static double avt_duration_locked(void)
{
	double d = g_avt.duration;
	if (g_avt.task_id[0]) {
		struct task *t = task_find(g_avt.task_id);
		if (t) {
			pthread_mutex_lock(&t->lock);
			d = t->duration;
			pthread_mutex_unlock(&t->lock);
		}
	}
	return d;
}

static double avt_position_locked(void)
{
	if (g_avt.state == 2) {
		double d = avt_duration_locked();
		double p = g_avt.base_pos + difftime(time(NULL), g_avt.start);
		if (d > 0 && p > d)
			p = d;
		return p;
	}
	return g_avt.base_pos;
}

/* ------------------------------------------------------------------ */
/* SSDP                                                               */
/* ------------------------------------------------------------------ */

static int g_ssdp_fd = -1;
static const char *ssdp_targets[] = {
	"upnp:rootdevice",
	"urn:schemas-upnp-org:device:MediaRenderer:1",
	"urn:schemas-upnp-org:service:AVTransport:1",
	"urn:schemas-upnp-org:service:ConnectionManager:1",
	"urn:schemas-upnp-org:service:RenderingControl:1",
};

static void ssdp_location(char *out, size_t outsz)
{
	snprintf(out, outsz, "http://%s:%d/description.xml", g_lan_ip, g_cfg.port);
}

static void ssdp_usn(const char *st, char *out, size_t outsz)
{
	if (!strcmp(st, "upnp:rootdevice"))
		snprintf(out, outsz, "%s::upnp:rootdevice", g_udn);
	else
		snprintf(out, outsz, "%s::%s", g_udn, st);
}

static void ssdp_send_response(struct sockaddr_in *to, const char *st)
{
	char loc[256], usn[512], buf[2048];
	ssdp_location(loc, sizeof loc);
	ssdp_usn(st, usn, sizeof usn);
	int n = snprintf(buf, sizeof buf,
		"HTTP/1.1 200 OK\r\n"
		"CACHE-CONTROL: max-age=1800\r\n"
		"EXT:\r\n"
		"LOCATION: %s\r\n"
		"SERVER: Linux/6.12 UPnP/1.0 castd/%s\r\n"
		"ST: %s\r\n"
		"USN: %s\r\n"
		"\r\n", loc, CASTD_VERSION, st, usn);
	sendto(g_ssdp_fd, buf, (size_t)n, 0, (struct sockaddr *)to, sizeof *to);
}

static void ssdp_notify(const char *nts)
{
	char loc[256];
	ssdp_location(loc, sizeof loc);
	for (size_t i = 0; i < sizeof ssdp_targets / sizeof ssdp_targets[0]; i++) {
		char usn[512];
		ssdp_usn(ssdp_targets[i], usn, sizeof usn);
		char buf[2048];
		int n = snprintf(buf, sizeof buf,
			"NOTIFY * HTTP/1.1\r\n"
			"HOST: 239.255.255.250:1900\r\n"
			"NT: %s\r\n"
			"NTS: %s\r\n"
			"USN: %s\r\n"
			"LOCATION: %s\r\n"
			"CACHE-CONTROL: max-age=1800\r\n"
			"SERVER: Linux/6.12 UPnP/1.0 castd/%s\r\n"
			"\r\n", ssdp_targets[i], nts, usn, loc, CASTD_VERSION);
		struct sockaddr_in to;
		memset(&to, 0, sizeof to);
		to.sin_family = AF_INET;
		to.sin_port = htons(1900);
		inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
		sendto(g_ssdp_fd, buf, (size_t)n, 0, (struct sockaddr *)&to, sizeof to);
	}
}

static void *ssdp_thread(void *arg)
{
	(void)arg;
	g_ssdp_fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (g_ssdp_fd < 0) {
		logmsg("ssdp socket failed: %s", strerror(errno));
		return NULL;
	}
	int one = 1;
	setsockopt(g_ssdp_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef SO_REUSEPORT
	setsockopt(g_ssdp_fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof addr);
	addr.sin_family = AF_INET;
	addr.sin_port = htons(1900);
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(g_ssdp_fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
		logmsg("ssdp bind 1900 failed: %s", strerror(errno));
		close(g_ssdp_fd);
		g_ssdp_fd = -1;
		return NULL;
	}
	struct ip_mreqn mreq;
	memset(&mreq, 0, sizeof mreq);
	inet_pton(AF_INET, "239.255.255.250", &mreq.imr_multiaddr);
	inet_pton(AF_INET, g_lan_ip, &mreq.imr_address);
	mreq.imr_ifindex = (int)g_lan_ifindex;
	if (setsockopt(g_ssdp_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) < 0)
		logmsg("ssdp join failed: %s", strerror(errno));
#ifdef IP_MULTICAST_ALL
	int zero = 0;
	setsockopt(g_ssdp_fd, IPPROTO_IP, IP_MULTICAST_ALL, &zero, sizeof zero);
#endif
	struct in_addr ifaddr;
	inet_pton(AF_INET, g_lan_ip, &ifaddr);
	setsockopt(g_ssdp_fd, IPPROTO_IP, IP_MULTICAST_IF, &ifaddr, sizeof ifaddr);

	ssdp_notify("ssdp:alive");
	time_t last_notify = time(NULL);

	while (g_running) {
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(g_ssdp_fd, &rf);
		struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
		int r = select(g_ssdp_fd + 1, &rf, NULL, NULL, &tv);
		if (r > 0 && FD_ISSET(g_ssdp_fd, &rf)) {
			char buf[4096];
			struct sockaddr_in from;
			socklen_t fl = sizeof from;
			int n = (int)recvfrom(g_ssdp_fd, buf, sizeof buf - 1, 0,
					      (struct sockaddr *)&from, &fl);
			if (n > 0) {
				buf[n] = 0;
				if (!strncmp(buf, "M-SEARCH", 8)) {
					char st[256] = "";
					char *p = strcasestr(buf, "\r\nST:");
					if (p) {
						p += 5;
						while (*p == ' ') p++;
						char *e = strstr(p, "\r\n");
						size_t l = e ? (size_t)(e - p) : strlen(p);
						if (l >= sizeof st) l = sizeof st - 1;
						memcpy(st, p, l);
						st[l] = 0;
					}
					logmsg("m-search st=%s from %s", st, inet_ntoa(from.sin_addr));
					if (!strcmp(st, "ssdp:all")) {
						for (size_t i = 0; i < sizeof ssdp_targets / sizeof ssdp_targets[0]; i++)
							ssdp_send_response(&from, ssdp_targets[i]);
						ssdp_send_response(&from, g_udn);
					} else if (!strcmp(st, "upnp:rootdevice")) {
						ssdp_send_response(&from, st);
					} else {
						for (size_t i = 0; i < sizeof ssdp_targets / sizeof ssdp_targets[0]; i++)
							if (!strcmp(st, ssdp_targets[i]))
								ssdp_send_response(&from, st);
					}
				}
			}
		}
		if (time(NULL) - last_notify > 900) {
			ssdp_notify("ssdp:alive");
			last_notify = time(NULL);
		}
	}
	ssdp_notify("ssdp:byebye");
	close(g_ssdp_fd);
	g_ssdp_fd = -1;
	return NULL;
}

/* ------------------------------------------------------------------ */
/* GENA (minimal)                                                     */
/* ------------------------------------------------------------------ */

struct sub {
	char sid[64];
	char callback[512];
	int service;
	time_t expires;
	struct sub *next;
};
static struct sub *g_subs;
static pthread_mutex_t g_subs_lock = PTHREAD_MUTEX_INITIALIZER;

static void gena_notify_avt(const char *lastchange)
{
	pthread_mutex_lock(&g_subs_lock);
	for (struct sub *s = g_subs; s; s = s->next) {
		if (s->service != 0 || s->expires < time(NULL))
			continue;
		char body[4096];
		snprintf(body, sizeof body,
			"<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">"
			"<e:property><LastChange>%s</LastChange></e:property>"
			"</e:propertyset>", lastchange);
		CURL *c = curl_easy_init();
		if (!c) continue;
		struct curl_slist *h = NULL;
		char hh[256];
		snprintf(hh, sizeof hh, "SID: %s", s->sid);
		h = curl_slist_append(h, hh);
		h = curl_slist_append(h, "NT: upnp:event");
		h = curl_slist_append(h, "NTS: upnp:propchange");
		h = curl_slist_append(h, "Content-Type: text/xml; charset=\"utf-8\"");
		curl_easy_setopt(c, CURLOPT_URL, s->callback);
		curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "NOTIFY");
		curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
		curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
		curl_easy_setopt(c, CURLOPT_TIMEOUT, 5L);
		curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
		curl_easy_perform(c);
		curl_slist_free_all(h);
		curl_easy_cleanup(c);
	}
	pthread_mutex_unlock(&g_subs_lock);
}

/* ------------------------------------------------------------------ */
/* SOAP / DLNA XML                                                    */
/* ------------------------------------------------------------------ */

static const char *desc_xml =
"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
"<root xmlns=\"urn:schemas-upnp-org:device-1-0\" xmlns:dlna=\"urn:schemas-dlna-org:device-1-0\">"
"<specVersion><major>1</major><minor>0</minor></specVersion>"
"<device>"
"<deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>"
"<friendlyName>%s</friendlyName>"
"<manufacturer>castd</manufacturer><manufacturerURL>http://127.0.0.1/</manufacturerURL>"
"<modelDescription>DLNA cast receiver with HLS relay</modelDescription>"
"<modelName>castd</modelName><modelNumber>0.1</modelNumber>"
"<serialNumber>%s</serialNumber><UDN>%s</UDN>"
"<dlna:X_DLNADOC>DMR-1.50</dlna:X_DLNADOC>"
"<serviceList>"
"<service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType>"
"<serviceId>urn:upnp-org:serviceId:AVTransport</serviceId>"
"<SCPDURL>/scpd/avt.xml</SCPDURL><controlURL>/ctl/avt</controlURL><eventSubURL>/evt/avt</eventSubURL></service>"
"<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType>"
"<serviceId>urn:upnp-org:serviceId:ConnectionManager</serviceId>"
"<SCPDURL>/scpd/cm.xml</SCPDURL><controlURL>/ctl/cm</controlURL><eventSubURL>/evt/cm</eventSubURL></service>"
"<service><serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType>"
"<serviceId>urn:upnp-org:serviceId:RenderingControl</serviceId>"
"<SCPDURL>/scpd/rc.xml</SCPDURL><controlURL>/ctl/rc</controlURL><eventSubURL>/evt/rc</eventSubURL></service>"
"</serviceList></device></root>";

static const char *avt_scpd =
"<?xml version=\"1.0\"?><scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
"<specVersion><major>1</major><minor>0</minor></specVersion>"
"<actionList>"
"<action><name>SetAVTransportURI</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>CurrentURI</name><direction>in</direction><relatedStateVariable>AVTransportURI</relatedStateVariable></argument>"
"<argument><name>CurrentURIMetaData</name><direction>in</direction><relatedStateVariable>AVTransportURIMetaData</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>SetNextAVTransportURI</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>NextURI</name><direction>in</direction><relatedStateVariable>NextAVTransportURI</relatedStateVariable></argument>"
"<argument><name>NextURIMetaData</name><direction>in</direction><relatedStateVariable>NextAVTransportURIMetaData</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>GetMediaInfo</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>NrTracks</name><direction>out</direction><relatedStateVariable>NumberOfTracks</relatedStateVariable></argument>"
"<argument><name>MediaDuration</name><direction>out</direction><relatedStateVariable>CurrentMediaDuration</relatedStateVariable></argument>"
"<argument><name>CurrentURI</name><direction>out</direction><relatedStateVariable>AVTransportURI</relatedStateVariable></argument>"
"<argument><name>CurrentURIMetaData</name><direction>out</direction><relatedStateVariable>AVTransportURIMetaData</relatedStateVariable></argument>"
"<argument><name>NextURI</name><direction>out</direction><relatedStateVariable>NextAVTransportURI</relatedStateVariable></argument>"
"<argument><name>NextURIMetaData</name><direction>out</direction><relatedStateVariable>NextAVTransportURIMetaData</relatedStateVariable></argument>"
"<argument><name>PlayMedium</name><direction>out</direction><relatedStateVariable>PlaybackStorageMedium</relatedStateVariable></argument>"
"<argument><name>RecordMedium</name><direction>out</direction><relatedStateVariable>RecordStorageMedium</relatedStateVariable></argument>"
"<argument><name>WriteStatus</name><direction>out</direction><relatedStateVariable>RecordMediumWriteStatus</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>GetTransportInfo</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>CurrentTransportState</name><direction>out</direction><relatedStateVariable>TransportState</relatedStateVariable></argument>"
"<argument><name>CurrentTransportStatus</name><direction>out</direction><relatedStateVariable>TransportStatus</relatedStateVariable></argument>"
"<argument><name>CurrentSpeed</name><direction>out</direction><relatedStateVariable>TransportPlaySpeed</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>GetPositionInfo</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Track</name><direction>out</direction><relatedStateVariable>CurrentTrack</relatedStateVariable></argument>"
"<argument><name>TrackDuration</name><direction>out</direction><relatedStateVariable>CurrentTrackDuration</relatedStateVariable></argument>"
"<argument><name>TrackMetaData</name><direction>out</direction><relatedStateVariable>CurrentTrackMetaData</relatedStateVariable></argument>"
"<argument><name>TrackURI</name><direction>out</direction><relatedStateVariable>CurrentTrackURI</relatedStateVariable></argument>"
"<argument><name>RelTime</name><direction>out</direction><relatedStateVariable>RelativeTimePosition</relatedStateVariable></argument>"
"<argument><name>AbsTime</name><direction>out</direction><relatedStateVariable>AbsoluteTimePosition</relatedStateVariable></argument>"
"<argument><name>RelCount</name><direction>out</direction><relatedStateVariable>RelativeCounterPosition</relatedStateVariable></argument>"
"<argument><name>AbsCount</name><direction>out</direction><relatedStateVariable>AbsoluteCounterPosition</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>GetDeviceCapabilities</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>PlayMedia</name><direction>out</direction><relatedStateVariable>PossiblePlaybackStorageMedia</relatedStateVariable></argument>"
"<argument><name>RecMedia</name><direction>out</direction><relatedStateVariable>PossibleRecordStorageMedia</relatedStateVariable></argument>"
"<argument><name>RecQualityModes</name><direction>out</direction><relatedStateVariable>PossibleRecordQualityModes</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>GetTransportSettings</name><argumentList>"
"<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>PlayMode</name><direction>out</direction><relatedStateVariable>CurrentPlayMode</relatedStateVariable></argument>"
"<argument><name>RecQualityMode</name><direction>out</direction><relatedStateVariable>CurrentRecordQualityMode</relatedStateVariable></argument>"
"</argumentList></action>"
"<action><name>Stop</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument></argumentList></action>"
"<action><name>Play</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Speed</name><direction>in</direction><relatedStateVariable>TransportPlaySpeed</relatedStateVariable></argument></argumentList></action>"
"<action><name>Pause</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument></argumentList></action>"
"<action><name>Seek</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Unit</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_SeekMode</relatedStateVariable></argument>"
"<argument><name>Target</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_SeekTarget</relatedStateVariable></argument></argumentList></action>"
"<action><name>Next</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument></argumentList></action>"
"<action><name>Previous</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument></argumentList></action>"
"<action><name>SetPlayMode</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>NewPlayMode</name><direction>in</direction><relatedStateVariable>CurrentPlayMode</relatedStateVariable></argument></argumentList></action>"
"<action><name>GetCurrentTransportActions</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Actions</name><direction>out</direction><relatedStateVariable>CurrentTransportActions</relatedStateVariable></argument></argumentList></action>"
"</actionList>"
"<serviceStateTable>"
"<stateVariable sendEvents=\"yes\"><name>TransportState</name><dataType>string</dataType><allowedValueList><allowedValue>STOPPED</allowedValue><allowedValue>PLAYING</allowedValue><allowedValue>PAUSED_PLAYBACK</allowedValue><allowedValue>TRANSITIONING</allowedValue><allowedValue>NO_MEDIA_PRESENT</allowedValue></allowedValueList></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>TransportStatus</name><dataType>string</dataType><allowedValueList><allowedValue>OK</allowedValue></allowedValueList></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>TransportPlaySpeed</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_InstanceID</name><dataType>ui4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>AVTransportURI</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>AVTransportURIMetaData</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>NextAVTransportURI</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>NextAVTransportURIMetaData</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>NumberOfTracks</name><dataType>ui4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentMediaDuration</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>PlaybackStorageMedium</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>RecordStorageMedium</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>RecordMediumWriteStatus</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentTrack</name><dataType>ui4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentTrackDuration</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentTrackMetaData</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentTrackURI</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>RelativeTimePosition</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>AbsoluteTimePosition</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>RelativeCounterPosition</name><dataType>i4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>AbsoluteCounterPosition</name><dataType>i4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>PossiblePlaybackStorageMedia</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>PossibleRecordStorageMedia</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>PossibleRecordQualityModes</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentPlayMode</name><dataType>string</dataType><allowedValueList><allowedValue>NORMAL</allowedValue><allowedValue>REPEAT_ONE</allowedValue><allowedValue>REPEAT_ALL</allowedValue><allowedValue>SHUFFLE</allowedValue></allowedValueList></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentRecordQualityMode</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_SeekMode</name><dataType>string</dataType><allowedValueList><allowedValue>REL_TIME</allowedValue><allowedValue>TRACK_NR</allowedValue></allowedValueList></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_SeekTarget</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentTransportActions</name><dataType>string</dataType></stateVariable>"
"</serviceStateTable></scpd>";

static const char *cm_scpd =
"<?xml version=\"1.0\"?><scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
"<specVersion><major>1</major><minor>0</minor></specVersion>"
"<actionList>"
"<action><name>GetProtocolInfo</name><argumentList>"
"<argument><name>Source</name><direction>out</direction><relatedStateVariable>SourceProtocolInfo</relatedStateVariable></argument>"
"<argument><name>Sink</name><direction>out</direction><relatedStateVariable>SinkProtocolInfo</relatedStateVariable></argument></argumentList></action>"
"<action><name>GetCurrentConnectionIDs</name><argumentList><argument><name>ConnectionIDs</name><direction>out</direction><relatedStateVariable>CurrentConnectionIDs</relatedStateVariable></argument></argumentList></action>"
"<action><name>GetCurrentConnectionInfo</name><argumentList>"
"<argument><name>ConnectionID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_ConnectionID</relatedStateVariable></argument>"
"<argument><name>RcsID</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_RcsID</relatedStateVariable></argument>"
"<argument><name>AVTransportID</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_AVTransportID</relatedStateVariable></argument>"
"<argument><name>ProtocolInfo</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_ProtocolInfo</relatedStateVariable></argument>"
"<argument><name>PeerConnectionManager</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_ConnectionManager</relatedStateVariable></argument>"
"<argument><name>PeerConnectionID</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_ConnectionID</relatedStateVariable></argument>"
"<argument><name>Direction</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_Direction</relatedStateVariable></argument>"
"<argument><name>Status</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_ConnectionStatus</relatedStateVariable></argument>"
"</argumentList></action>"
"</actionList>"
"<serviceStateTable>"
"<stateVariable sendEvents=\"yes\"><name>SourceProtocolInfo</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"yes\"><name>SinkProtocolInfo</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>CurrentConnectionIDs</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_ConnectionID</name><dataType>i4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_RcsID</name><dataType>i4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_AVTransportID</name><dataType>i4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_ProtocolInfo</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_ConnectionManager</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_Direction</name><dataType>string</dataType><allowedValueList><allowedValue>Input</allowedValue><allowedValue>Output</allowedValue></allowedValueList></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_ConnectionStatus</name><dataType>string</dataType><allowedValueList><allowedValue>OK</allowedValue><allowedValue>ContentFormatMismatch</allowedValue><allowedValue>InsufficientBandwidth</allowedValue><allowedValue>UnreliableChannel</allowedValue><allowedValue>Unknown</allowedValue></allowedValueList></stateVariable>"
"</serviceStateTable></scpd>";

static const char *rc_scpd =
"<?xml version=\"1.0\"?><scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
"<specVersion><major>1</major><minor>0</minor></specVersion>"
"<actionList>"
"<action><name>GetVolume</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Channel</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Channel</relatedStateVariable></argument>"
"<argument><name>CurrentVolume</name><direction>out</direction><relatedStateVariable>Volume</relatedStateVariable></argument></argumentList></action>"
"<action><name>SetVolume</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Channel</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Channel</relatedStateVariable></argument>"
"<argument><name>DesiredVolume</name><direction>in</direction><relatedStateVariable>Volume</relatedStateVariable></argument></argumentList></action>"
"<action><name>GetMute</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Channel</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Channel</relatedStateVariable></argument>"
"<argument><name>CurrentMute</name><direction>out</direction><relatedStateVariable>Mute</relatedStateVariable></argument></argumentList></action>"
"<action><name>SetMute</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>Channel</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Channel</relatedStateVariable></argument>"
"<argument><name>DesiredMute</name><direction>in</direction><relatedStateVariable>Mute</relatedStateVariable></argument></argumentList></action>"
"<action><name>ListPresets</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>CurrentPresetNameList</name><direction>out</direction><relatedStateVariable>PresetNameList</relatedStateVariable></argument></argumentList></action>"
"<action><name>SelectPreset</name><argumentList><argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
"<argument><name>PresetName</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_PresetName</relatedStateVariable></argument></argumentList></action>"
"</actionList>"
"<serviceStateTable>"
"<stateVariable sendEvents=\"yes\"><name>LastChange</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>Volume</name><dataType>ui2</dataType><allowedValueRange><minimum>0</minimum><maximum>100</maximum><step>1</step></allowedValueRange></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>Mute</name><dataType>boolean</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_InstanceID</name><dataType>ui4</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_Channel</name><dataType>string</dataType><allowedValueList><allowedValue>Master</allowedValue></allowedValueList></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_PresetName</name><dataType>string</dataType></stateVariable>"
"<stateVariable sendEvents=\"no\"><name>PresetNameList</name><dataType>string</dataType></stateVariable>"
"</serviceStateTable></scpd>";

/* ------------------------------------------------------------------ */
/* HTTP server                                                        */
/* ------------------------------------------------------------------ */

struct hreq {
	char method[16];
	char path[2048];
	char query[1024];
	char *body;
	size_t body_len;
	char soap_action[512];
	char range[128];
	char ua[256];
	char referer[512];
	char callback[512];
	char nt[64];
	char sid[64];
	char timeout[64];
};

static void hreq_free(struct hreq *r)
{
	free(r->body);
	memset(r, 0, sizeof *r);
}

static const char *hdr_get(const char *headers, const char *name, char *out, size_t outsz)
{
	size_t nl = strlen(name);
	const char *p = headers;
	while (*p) {
		const char *e = strstr(p, "\r\n");
		if (!e) break;
		size_t l = (size_t)(e - p);
		if (l > nl && !strncasecmp(p, name, nl) && p[nl] == ':') {
			const char *v = p + nl + 1;
			while (*v == ' ') v++;
			size_t vl = l - (size_t)(v - p);
			if (vl >= outsz) vl = outsz - 1;
			memcpy(out, v, vl);
			out[vl] = 0;
			char *t = trim(out);
			if (t != out) memmove(out, t, strlen(t) + 1);
			return out;
		}
		p = e + 2;
	}
	return NULL;
}

static int read_request(int fd, struct hreq *r)
{
	char buf[MAX_HTTP_HDR + 1];
	size_t len = 0;
	while (len < MAX_HTTP_HDR) {
		ssize_t n = recv(fd, buf + len, MAX_HTTP_HDR - len, 0);
		if (n <= 0) return -1;
		len += (size_t)n;
		buf[len] = 0;
		if (strstr(buf, "\r\n\r\n"))
			break;
	}
	char *hdr_end = strstr(buf, "\r\n\r\n");
	if (!hdr_end) return -1;
	/* 保留最后一个头的 CRLF：把空行前的第二个 CR 置 0 */
	hdr_end[2] = 0;
	char *body_start = hdr_end + 4;

	char *line_end = strstr(buf, "\r\n");
	if (!line_end) return -1;
	*line_end = 0;
	char method[16] = "", target[2048] = "", ver[16] = "";
	sscanf(buf, "%15s %2047s %15s", method, target, ver);
	snprintf(r->method, sizeof r->method, "%s", method);
	char *q = strchr(target, '?');
	if (q) {
		*q = 0;
		snprintf(r->query, sizeof r->query, "%s", q + 1);
	}
	snprintf(r->path, sizeof r->path, "%s", target);

	char *headers = line_end + 2;
	char cl[64] = "";
	hdr_get(headers, "Content-Length", cl, sizeof cl);
	long long content_len = atoll(cl);
	if (content_len < 0 || content_len > MAX_HTTP_BODY) return -1;
	r->body_len = (size_t)content_len;
	if (r->body_len) {
		r->body = malloc(r->body_len + 1);
		if (!r->body) return -1;
		size_t have = len - (size_t)(body_start - buf);
		if (have > r->body_len) have = r->body_len;
		memcpy(r->body, body_start, have);
		while (have < r->body_len) {
			ssize_t n = recv(fd, r->body + have, r->body_len - have, 0);
			if (n <= 0) return -1;
			have += (size_t)n;
		}
		r->body[r->body_len] = 0;
	}
	hdr_get(headers, "SOAPACTION", r->soap_action, sizeof r->soap_action);
	hdr_get(headers, "Range", r->range, sizeof r->range);
	hdr_get(headers, "User-Agent", r->ua, sizeof r->ua);
	hdr_get(headers, "Referer", r->referer, sizeof r->referer);
	hdr_get(headers, "CALLBACK", r->callback, sizeof r->callback);
	hdr_get(headers, "NT", r->nt, sizeof r->nt);
	hdr_get(headers, "SID", r->sid, sizeof r->sid);
	hdr_get(headers, "TIMEOUT", r->timeout, sizeof r->timeout);
	return 0;
}

static void http_status_text(int code, char *out, size_t outsz)
{
	const char *s = "OK";
	switch (code) {
	case 200: s = "OK"; break;
	case 206: s = "Partial Content"; break;
	case 400: s = "Bad Request"; break;
	case 403: s = "Forbidden"; break;
	case 404: s = "Not Found"; break;
	case 405: s = "Method Not Allowed"; break;
	case 416: s = "Range Not Satisfiable"; break;
	case 500: s = "Internal Server Error"; break;
	case 503: s = "Service Unavailable"; break;
	}
	snprintf(out, outsz, "%s", s);
}

static void send_all(int fd, const void *p, size_t n)
{
	const char *c = p;
	while (n) {
		ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
		if (w <= 0) return;
		c += w;
		n -= (size_t)w;
	}
}

static void send_resp(int fd, int code, const char *ctype,
		      const char *extra, const void *body, size_t blen)
{
	char st[64];
	http_status_text(code, st, sizeof st);
	char hdr[1024];
	int n = snprintf(hdr, sizeof hdr,
		"HTTP/1.1 %d %s\r\n"
		"Server: castd/%s\r\n"
		"Content-Type: %s\r\n"
		"Content-Length: %zu\r\n"
		"Access-Control-Allow-Origin: *\r\n"
		"Access-Control-Allow-Headers: *\r\n"
		"Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
		"%s"
		"Connection: close\r\n\r\n",
		code, st, CASTD_VERSION, ctype ? ctype : "text/plain", blen,
		extra ? extra : "");
	send_all(fd, hdr, (size_t)n);
	if (blen)
		send_all(fd, body, blen);
}

static void send_json(int fd, int code, const char *json)
{
	send_resp(fd, code, "application/json; charset=utf-8", NULL, json, strlen(json));
}

/* Range: bytes=start-end */
static int parse_range(const char *h, long long total, long long *s, long long *e)
{
	if (!h || strncasecmp(h, "bytes=", 6))
		return 0;
	const char *p = h + 6;
	if (*p == '-') {
		long long n = atoll(p + 1);
		if (n <= 0) return 0;
		*s = total - n;
		if (*s < 0) *s = 0;
		*e = total - 1;
		return 1;
	}
	*s = atoll(p);
	const char *d = strchr(p, '-');
	if (d && d[1]) *e = atoll(d + 1);
	else *e = total - 1;
	if (*s < 0) *s = 0;
	if (*e >= total) *e = total - 1;
	if (*s > *e) return 0;
	return 1;
}

static void serve_file_range(int fd, struct task *t, const char *ctype, const char *range_hdr)
{
	struct stat st;
	long long total = 0;
	if (stat(t->path, &st) == 0)
		total = (long long)st.st_size;

	long long s = 0, e = total > 0 ? total - 1 : 0;
	int has_range = parse_range(range_hdr, total, &s, &e);

	/* 文件还在增长且请求超出当前大小：等一会儿 */
	int complete;
	pthread_mutex_lock(&t->lock);
	complete = t->complete;
	pthread_mutex_unlock(&t->lock);
	for (int i = 0; i < 100 && !complete && s >= total; i++) {
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 200000000L;
		if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
		pthread_mutex_lock(&t->lock);
		pthread_cond_timedwait(&t->cond, &t->lock, &ts);
		complete = t->complete;
		pthread_mutex_unlock(&t->lock);
		if (stat(t->path, &st) == 0)
			total = (long long)st.st_size;
		if (total > 0) e = total - 1;
	}
	if (s >= total) {
		if (complete && range_hdr && *range_hdr && total > 0) {
			/* 已完成文件、请求越界：标准 416 */
			char extra[128];
			snprintf(extra, sizeof extra, "Content-Range: bytes */%lld\r\n", total);
			send_resp(fd, 416, "text/plain", extra, "range not satisfiable", 22);
			return;
		}
		send_resp(fd, 503, "text/plain", "Retry-After: 1\r\n", "not ready", 9);
		return;
	}

	int f = open(t->path, O_RDONLY);
	if (f < 0) {
		send_resp(fd, 404, "text/plain", NULL, "not found", 9);
		return;
	}
	long long len = e - s + 1;
	char extra[256] = "";
	char stext[64];
	http_status_text(has_range ? 206 : 200, stext, sizeof stext);
	if (has_range)
		snprintf(extra, sizeof extra, "Content-Range: bytes %lld-%lld/%lld\r\nAccept-Ranges: bytes\r\n", s, e, total);
	else
		snprintf(extra, sizeof extra, "Accept-Ranges: bytes\r\n");
	char hdr[512];
	int n = snprintf(hdr, sizeof hdr,
		"HTTP/1.1 %d %s\r\n"
		"Server: castd/%s\r\n"
		"Content-Type: %s\r\n"
		"Content-Length: %lld\r\n"
		"%s"
		"Access-Control-Allow-Origin: *\r\n"
		"Connection: close\r\n\r\n",
		has_range ? 206 : 200, stext, CASTD_VERSION, ctype, len, extra);
	send_all(fd, hdr, (size_t)n);
	off_t off = (off_t)s;
	while (len > 0) {
		ssize_t w = sendfile(fd, f, &off, (size_t)len);
		if (w <= 0) break;
		len -= w;
	}
	close(f);
}

static void serve_stream(int fd, struct task *t, const char *ctype)
{
	char path[MAX_PATH] = "";
	for (int i = 0; i < 50 && !path[0]; i++) {
		pthread_mutex_lock(&t->lock);
		snprintf(path, sizeof path, "%s", t->path);
		int done = t->complete;
		pthread_mutex_unlock(&t->lock);
		if (path[0])
			break;
		if (done)
			break;
		usleep(200000);
	}
	if (!path[0]) {
		send_resp(fd, 503, "text/plain", "Retry-After: 1\r\n", "not ready", 9);
		return;
	}

	char hdr[512];
	int n = snprintf(hdr, sizeof hdr,
		"HTTP/1.1 200 OK\r\n"
		"Server: castd/%s\r\n"
		"Content-Type: %s\r\n"
		"Cache-Control: no-cache\r\n"
		"Access-Control-Allow-Origin: *\r\n"
		"Connection: close\r\n\r\n",
		CASTD_VERSION, ctype);
	send_all(fd, hdr, (size_t)n);

	int f = open(path, O_RDONLY);
	if (f < 0)
		return;
	long long off = 0;
	char buf[64 * 1024];
	for (;;) {
		ssize_t r = pread(f, buf, sizeof buf, (off_t)off);
		if (r > 0) {
			ssize_t w = send(fd, buf, (size_t)r, MSG_NOSIGNAL);
			if (w <= 0) break;
			off += w;
			continue;
		}
		int complete;
		pthread_mutex_lock(&t->lock);
		complete = t->complete;
		pthread_cond_broadcast(&t->cond);
		if (complete) {
			pthread_mutex_unlock(&t->lock);
			break;
		}
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 300000000L;
		if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
		pthread_cond_timedwait(&t->cond, &t->lock, &ts);
		pthread_mutex_unlock(&t->lock);
	}
	close(f);
}

static void serve_static(int fd, const char *path, const char *ctype)
{
	int f = open(path, O_RDONLY);
	if (f < 0) {
		send_resp(fd, 404, "text/plain", NULL, "not found", 9);
		return;
	}
	struct stat st;
	fstat(f, &st);
	long long total = (long long)st.st_size;
	long long s = 0, e = total > 0 ? total - 1 : 0;
	int has_range = parse_range("", total, &s, &e);
	(void)has_range;
	char hdr[512];
	int n = snprintf(hdr, sizeof hdr,
		"HTTP/1.1 200 OK\r\n"
		"Server: castd/%s\r\n"
		"Content-Type: %s\r\n"
		"Content-Length: %lld\r\n"
		"Access-Control-Allow-Origin: *\r\n"
		"Connection: close\r\n\r\n",
		CASTD_VERSION, ctype, total);
	send_all(fd, hdr, (size_t)n);
	off_t off = 0;
	long long left = total;
	while (left > 0) {
		ssize_t w = sendfile(fd, f, &off, (size_t)left);
		if (w <= 0) break;
		left -= w;
	}
	close(f);
}

/* SOAP dispatch --------------------------------------------------- */

static void soap_fault(int fd, int code, const char *desc)
{
	char body[1024];
	int n = snprintf(body, sizeof body,
		"<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
		"s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
		"<s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring>"
		"<detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\">"
		"<errorCode>%d</errorCode><errorDescription>%s</errorDescription>"
		"</UPnPError></detail></s:Fault></s:Body></s:Envelope>", code, desc);
	send_resp(fd, 500, "text/xml; charset=\"utf-8\"", NULL, body, (size_t)n);
}

static __thread const char *t_svc = "avt";

static const char *svc_type(const char *svc)
{
	if (!strcmp(svc, "cm"))
		return "urn:schemas-upnp-org:service:ConnectionManager:1";
	if (!strcmp(svc, "rc"))
		return "urn:schemas-upnp-org:service:RenderingControl:1";
	return "urn:schemas-upnp-org:service:AVTransport:1";
}

static void soap_ok(int fd, const char *action, const char *inner)
{
	const char *type = svc_type(t_svc);
	char body[16384];
	int n = snprintf(body, sizeof body,
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
		"s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
		"<s:Body><u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>",
		action, type, inner, action);
	send_resp(fd, 200, "text/xml; charset=\"utf-8\"", NULL, body, (size_t)n);
}

static void time_str(double sec, char *out, size_t outsz)
{
	if (sec < 0) sec = 0;
	int t = (int)sec;
	snprintf(out, outsz, "%02d:%02d:%02d", t / 3600, (t % 3600) / 60, t % 60);
}

/* 向 AVTransport 订阅者推送当前状态（LastChange 内嵌 XML 需转义） */
static void avt_emit_state(void)
{
	pthread_mutex_lock(&g_avt.lock);
	const char *st = avt_state_str(g_avt.state);
	char uri[MAX_URL], title[MAX_NAME], dur[32];
	snprintf(uri, sizeof uri, "%s", g_avt.uri);
	snprintf(title, sizeof title, "%s", g_avt.title);
	time_str(avt_duration_locked(), dur, sizeof dur);
	pthread_mutex_unlock(&g_avt.lock);

	sbuf lc; sb_init(&lc);
	sb_puts(&lc, "&lt;Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\"&gt;");
	sb_puts(&lc, "&lt;InstanceID val=\"0\"&gt;");
	sb_puts(&lc, "&lt;TransportState val=\"");
	sb_puts(&lc, st);
	sb_puts(&lc, "\"/&gt;");
	sb_puts(&lc, "&lt;AVTransportURI val=\"");
	xml_escape_into(&lc, uri);
	sb_puts(&lc, "\"/&gt;");
	if (title[0]) {
		sb_puts(&lc, "&lt;CurrentTrackMetaData val=\"");
		xml_escape_into(&lc, title);
		sb_puts(&lc, "\"/&gt;");
	}
	sb_puts(&lc, "&lt;CurrentMediaDuration val=\"");
	sb_puts(&lc, dur);
	sb_puts(&lc, "\"/&gt;");
	sb_puts(&lc, "&lt;/InstanceID&gt;&lt;/Event&gt;");
	gena_notify_avt(lc.p ? lc.p : "");
	sb_free(&lc);
}

static void avt_title_from_meta(const char *meta, char *title, size_t tsz)
{
	title[0] = 0;
	if (!meta || !*meta)
		return;
	char un[8192];
	xml_unescape(meta, un, sizeof un);
	char t[MAX_NAME];
	if (xml_find(un, "dc:title", t, sizeof t)) {
		char t2[MAX_NAME];
		xml_unescape(t, t2, sizeof t2);
		sanitize_name(t2, title, tsz);
	}
}

static void avt_set_uri(const char *uri, const char *meta)
{
	char title[MAX_NAME];
	char prev[40] = "";
	avt_title_from_meta(meta, title, sizeof title);
	pthread_mutex_lock(&g_avt.lock);
	snprintf(prev, sizeof prev, "%s", g_avt.task_id);
	snprintf(g_avt.uri, sizeof g_avt.uri, "%s", uri);
	snprintf(g_avt.meta, sizeof g_avt.meta, "%s", meta ? meta : "");
	snprintf(g_avt.title, sizeof g_avt.title, "%s", title);
	g_avt.base_pos = 0;
	g_avt.duration = 0;
	g_avt.start = time(NULL);
	g_avt.state = 2;
	/* 新的当前项：清掉可能残留的旧预置项 */
	g_avt.next_uri[0] = 0;
	g_avt.next_meta[0] = 0;
	g_avt.next_title[0] = 0;
	g_avt.next_ua[0] = 0;
	g_avt.next_ref[0] = 0;
	pthread_mutex_unlock(&g_avt.lock);

	/* 同一媒体重复投屏：取消旧的同名下载；不同媒体并行录制（受 max_concurrent 限制） */
	char nb[MAX_URL];
	url_base(uri, nb, sizeof nb);
	pthread_mutex_lock(&g_tasks_lock);
	for (struct task *t2 = g_tasks; t2; t2 = t2->next) {
		if (t2->deleted)
			continue;
		char b2[MAX_URL];
		url_base(t2->url, b2, sizeof b2);
		if (strcmp(b2, nb))
			continue;
		pthread_mutex_lock(&t2->lock);
		int st2 = t2->status;
		pthread_mutex_unlock(&t2->lock);
		if (st2 == TASK_DOWNLOADING) {
			logmsg("re-cast same media, cancel %s", t2->id);
			task_cancel(t2);
		}
	}
	pthread_mutex_unlock(&g_tasks_lock);

	/* 同一媒体（忽略签名参数）已完成：直接复用，避免重复下载 */
	char base[MAX_URL];
	url_base(uri, base, sizeof base);
	struct task *same = task_find_completed_base(base);
	if (same) {
		pthread_mutex_lock(&g_avt.lock);
		snprintf(g_avt.task_id, sizeof g_avt.task_id, "%s", same->id);
		pthread_mutex_unlock(&g_avt.lock);
		logmsg("cast: reuse completed task %s (%s)", same->id, base);
		return;
	}

	struct task *t = task_create(uri, title);
	if (t) {
		pthread_mutex_lock(&g_avt.lock);
		snprintf(g_avt.task_id, sizeof g_avt.task_id, "%s", t->id);
		pthread_mutex_unlock(&g_avt.lock);
		task_start(t);
		logmsg("cast: %s -> %s", title[0] ? title : "(no title)", uri);
	} else {
		logmsg("cast: task create failed");
	}
}

/* 立即切换到预置的下一集（Next 动作） */
static int avt_play_next(void)
{
	char next_uri[MAX_URL], next_meta[8192];
	pthread_mutex_lock(&g_avt.lock);
	if (!g_avt.next_uri[0]) {
		pthread_mutex_unlock(&g_avt.lock);
		return 0;
	}
	snprintf(next_uri, sizeof next_uri, "%s", g_avt.next_uri);
	snprintf(next_meta, sizeof next_meta, "%s", g_avt.next_meta);
	char nua[256], nref[512];
	snprintf(nua, sizeof nua, "%s", g_avt.next_ua);
	snprintf(nref, sizeof nref, "%s", g_avt.next_ref);
	g_avt.next_uri[0] = 0;
	g_avt.next_meta[0] = 0;
	g_avt.next_title[0] = 0;
	g_avt.next_ua[0] = 0;
	g_avt.next_ref[0] = 0;
	pthread_mutex_unlock(&g_avt.lock);
	logmsg("next: %s", next_uri);
	g_tl_ua = nua[0] ? nua : NULL;
	g_tl_ref = nref[0] ? nref : NULL;
	avt_set_uri(next_uri, next_meta);
	g_tl_ua = NULL;
	g_tl_ref = NULL;
	avt_emit_state();
	return 1;
}

/* 当前任务完成时，若有预置的下一集则自动切换（DLNA 连播） */
static void avt_on_task_complete(const char *task_id)
{
	char next_uri[MAX_URL], next_meta[8192];
	char nua[256], nref[512];
	int has_next = 0;
	pthread_mutex_lock(&g_avt.lock);
	if (g_avt.next_uri[0] && !strcmp(g_avt.task_id, task_id)) {
		snprintf(next_uri, sizeof next_uri, "%s", g_avt.next_uri);
		snprintf(next_meta, sizeof next_meta, "%s", g_avt.next_meta);
		snprintf(nua, sizeof nua, "%s", g_avt.next_ua);
		snprintf(nref, sizeof nref, "%s", g_avt.next_ref);
		/* 消费掉，避免重复触发 */
		g_avt.next_uri[0] = 0;
		g_avt.next_meta[0] = 0;
		g_avt.next_title[0] = 0;
		g_avt.next_ua[0] = 0;
		g_avt.next_ref[0] = 0;
		has_next = 1;
	}
	pthread_mutex_unlock(&g_avt.lock);
	if (!has_next)
		return;
	logmsg("autoplay next: %s", next_uri);
	g_tl_ua = nua[0] ? nua : NULL;
	g_tl_ref = nref[0] ? nref : NULL;
	avt_set_uri(next_uri, next_meta);
	g_tl_ua = NULL;
	g_tl_ref = NULL;
	avt_emit_state();
}

static void handle_avt_soap(int fd, const char *action, const char *body,
			    const char *ua, const char *ref)
{
	if (!strcmp(action, "SetAVTransportURI")) {
		char uri[MAX_URL] = "", meta[8192] = "";
		xml_find(body, "CurrentURI", uri, sizeof uri);
		xml_find(body, "CurrentURIMetaData", meta, sizeof meta);
		char u[MAX_URL];
		xml_unescape(uri, u, sizeof u);
		g_tl_ua = (ua && ua[0]) ? ua : NULL;
		g_tl_ref = (ref && ref[0]) ? ref : NULL;
		avt_set_uri(u, meta);
		g_tl_ua = NULL;
		g_tl_ref = NULL;
		soap_ok(fd, "SetAVTransportURI", "");
		avt_emit_state();
		return;
	}
	if (!strcmp(action, "SetNextAVTransportURI")) {
		char uri[MAX_URL] = "", meta[8192] = "";
		xml_find(body, "NextURI", uri, sizeof uri);
		xml_find(body, "NextURIMetaData", meta, sizeof meta);
		char u[MAX_URL];
		xml_unescape(uri, u, sizeof u);
		char title[MAX_NAME];
		avt_title_from_meta(meta, title, sizeof title);
		pthread_mutex_lock(&g_avt.lock);
		snprintf(g_avt.next_uri, sizeof g_avt.next_uri, "%s", u);
		snprintf(g_avt.next_meta, sizeof g_avt.next_meta, "%s", meta);
		snprintf(g_avt.next_title, sizeof g_avt.next_title, "%s", title);
		snprintf(g_avt.next_ua, sizeof g_avt.next_ua, "%s", ua ? ua : "");
		snprintf(g_avt.next_ref, sizeof g_avt.next_ref, "%s", ref ? ref : "");
		pthread_mutex_unlock(&g_avt.lock);
		logmsg("set next: %s", u[0] ? u : "(none)");
		soap_ok(fd, "SetNextAVTransportURI", "");
		return;
	}
	if (!strcmp(action, "Play")) {
		pthread_mutex_lock(&g_avt.lock);
		g_avt.start = time(NULL);
		g_avt.state = 2;
		pthread_mutex_unlock(&g_avt.lock);
		avt_emit_state();
		soap_ok(fd, "Play", "");
		return;
	}
	if (!strcmp(action, "Pause")) {
		pthread_mutex_lock(&g_avt.lock);
		g_avt.base_pos = avt_position_locked();
		g_avt.state = 3;
		pthread_mutex_unlock(&g_avt.lock);
		avt_emit_state();
		soap_ok(fd, "Pause", "");
		return;
	}
	if (!strcmp(action, "Stop")) {
		pthread_mutex_lock(&g_avt.lock);
		g_avt.base_pos = 0;
		g_avt.state = 1;
		pthread_mutex_unlock(&g_avt.lock);
		avt_emit_state();
		soap_ok(fd, "Stop", "");
		return;
	}
	if (!strcmp(action, "Seek")) {
		char target[64] = "";
		xml_find(body, "Target", target, sizeof target);
		double sec = 0;
		if (strchr(target, ':')) {
			int h = 0, m = 0, s = 0;
			sscanf(target, "%d:%d:%d", &h, &m, &s);
			sec = h * 3600 + m * 60 + s;
		} else {
			sec = atof(target);
		}
		pthread_mutex_lock(&g_avt.lock);
		g_avt.base_pos = sec;
		g_avt.start = time(NULL);
		pthread_mutex_unlock(&g_avt.lock);
		soap_ok(fd, "Seek", "");
		return;
	}
	if (!strcmp(action, "GetTransportInfo")) {
		pthread_mutex_lock(&g_avt.lock);
		const char *st = avt_state_str(g_avt.state);
		pthread_mutex_unlock(&g_avt.lock);
		char inner[512];
		snprintf(inner, sizeof inner,
			"<CurrentTransportState>%s</CurrentTransportState>"
			"<CurrentTransportStatus>OK</CurrentTransportStatus>"
			"<CurrentSpeed>1</CurrentSpeed>", st);
		soap_ok(fd, "GetTransportInfo", inner);
		return;
	}
	if (!strcmp(action, "GetMediaInfo")) {
		char uri[MAX_URL], meta[8192], dur[32];
		char next_uri[MAX_URL], next_meta[8192];
		int ntracks;
		pthread_mutex_lock(&g_avt.lock);
		snprintf(uri, sizeof uri, "%s", g_avt.uri);
		snprintf(meta, sizeof meta, "%s", g_avt.meta);
		snprintf(next_uri, sizeof next_uri, "%s", g_avt.next_uri);
		snprintf(next_meta, sizeof next_meta, "%s", g_avt.next_meta);
		ntracks = g_avt.next_uri[0] ? 2 : 1;
		time_str(avt_duration_locked(), dur, sizeof dur);
		pthread_mutex_unlock(&g_avt.lock);
		sbuf inner; sb_init(&inner);
		char nt[32];
		snprintf(nt, sizeof nt, "<NrTracks>%d</NrTracks>", ntracks);
		sb_puts(&inner, nt);
		sb_puts(&inner, "<MediaDuration>");
		sb_puts(&inner, dur);
		sb_puts(&inner, "</MediaDuration><CurrentURI>");
		xml_escape_into(&inner, uri);
		sb_puts(&inner, "</CurrentURI><CurrentURIMetaData>");
		xml_escape_into(&inner, meta);
		sb_puts(&inner, "</CurrentURIMetaData><NextURI>");
		xml_escape_into(&inner, next_uri);
		sb_puts(&inner, "</NextURI><NextURIMetaData>");
		xml_escape_into(&inner, next_meta);
		sb_puts(&inner, "</NextURIMetaData>"
			      "<PlayMedium>NETWORK</PlayMedium><RecordMedium>NOT_IMPLEMENTED</RecordMedium>"
			      "<WriteStatus>NOT_IMPLEMENTED</WriteStatus>");
		soap_ok(fd, "GetMediaInfo", inner.p ? inner.p : "");
		sb_free(&inner);
		return;
	}
	if (!strcmp(action, "GetPositionInfo")) {
		char uri[MAX_URL], meta[8192], dur[32], pos[32];
		pthread_mutex_lock(&g_avt.lock);
		snprintf(uri, sizeof uri, "%s", g_avt.uri);
		snprintf(meta, sizeof meta, "%s", g_avt.meta);
		time_str(avt_duration_locked(), dur, sizeof dur);
		time_str(avt_position_locked(), pos, sizeof pos);
		pthread_mutex_unlock(&g_avt.lock);
		sbuf inner; sb_init(&inner);
		sb_puts(&inner, "<Track>1</Track><TrackDuration>");
		sb_puts(&inner, dur);
		sb_puts(&inner, "</TrackDuration><TrackMetaData>");
		xml_escape_into(&inner, meta);
		sb_puts(&inner, "</TrackMetaData><TrackURI>");
		xml_escape_into(&inner, uri);
		sb_puts(&inner, "</TrackURI><RelTime>");
		sb_puts(&inner, pos);
		sb_puts(&inner, "</RelTime><AbsTime>");
		sb_puts(&inner, pos);
		sb_puts(&inner, "</AbsTime><RelCount>0</RelCount><AbsCount>0</AbsCount>");
		soap_ok(fd, "GetPositionInfo", inner.p ? inner.p : "");
		sb_free(&inner);
		return;
	}
	if (!strcmp(action, "GetDeviceCapabilities")) {
		soap_ok(fd, "GetDeviceCapabilities",
			"<PlayMedia>NETWORK</PlayMedia><RecMedia>NOT_IMPLEMENTED</RecMedia>"
			"<RecQualityModes>NOT_IMPLEMENTED</RecQualityModes>");
		return;
	}
	if (!strcmp(action, "GetTransportSettings")) {
		soap_ok(fd, "GetTransportSettings",
			"<PlayMode>NORMAL</PlayMode><RecQualityMode>NOT_IMPLEMENTED</RecQualityMode>");
		return;
	}
	if (!strcmp(action, "SetPlayMode")) {
		soap_ok(fd, "SetPlayMode", "");
		return;
	}
	if (!strcmp(action, "GetCurrentTransportActions")) {
		soap_ok(fd, "GetCurrentTransportActions", "<Actions>Play,Pause,Stop,Seek</Actions>");
		return;
	}
	if (!strcmp(action, "Next")) {
		avt_play_next();
		soap_ok(fd, "Next", "");
		return;
	}
	if (!strcmp(action, "Previous")) {
		soap_ok(fd, "Previous", "");
		return;
	}
	soap_fault(fd, 401, "Invalid Action");
}

static void handle_cm_soap(int fd, const char *action)
{
	if (!strcmp(action, "GetProtocolInfo")) {
		soap_ok(fd, "GetProtocolInfo",
			"<Source></Source><Sink>"
			"http-get:*:video/mp4:*,"
			"http-get:*:video/mp2t:*,"
			"http-get:*:video/x-flv:*,"
			"http-get:*:application/vnd.apple.mpegurl:*,"
			"http-get:*:application/dash+xml:*,"
			"http-get:*:audio/mpeg:*,"
			"http-get:*:audio/mp4:*"
			"</Sink>");
		return;
	}
	if (!strcmp(action, "GetCurrentConnectionIDs")) {
		soap_ok(fd, "GetCurrentConnectionIDs", "<ConnectionIDs>0</ConnectionIDs>");
		return;
	}
	if (!strcmp(action, "GetCurrentConnectionInfo")) {
		soap_ok(fd, "GetCurrentConnectionInfo",
			"<RcsID>0</RcsID><AVTransportID>0</AVTransportID>"
			"<ProtocolInfo>http-get:*:*:*</ProtocolInfo>"
			"<PeerConnectionManager></PeerConnectionManager><PeerConnectionID>-1</PeerConnectionID>"
			"<Direction>Input</Direction><Status>OK</Status>");
		return;
	}
	soap_fault(fd, 401, "Invalid Action");
}

static void handle_rc_soap(int fd, const char *action, const char *body)
{
	if (!strcmp(action, "GetVolume")) {
		char inner[96];
		snprintf(inner, sizeof inner, "<CurrentVolume>%d</CurrentVolume>", g_volume);
		soap_ok(fd, "GetVolume", inner);
		return;
	}
	if (!strcmp(action, "SetVolume")) {
		char v[32] = "";
		xml_find(body, "DesiredVolume", v, sizeof v);
		if (v[0]) {
			int n = atoi(v);
			if (n < 0) n = 0;
			if (n > 100) n = 100;
			g_volume = n;
		}
		soap_ok(fd, "SetVolume", "");
		return;
	}
	if (!strcmp(action, "GetMute")) {
		char inner[64];
		snprintf(inner, sizeof inner, "<CurrentMute>%d</CurrentMute>", g_mute ? 1 : 0);
		soap_ok(fd, "GetMute", inner);
		return;
	}
	if (!strcmp(action, "SetMute")) {
		char v[32] = "";
		xml_find(body, "DesiredMute", v, sizeof v);
		if (v[0]) {
			if (!strcasecmp(v, "true") || !strcmp(v, "1"))
				g_mute = 1;
			else if (!strcasecmp(v, "false") || !strcmp(v, "0"))
				g_mute = 0;
		}
		soap_ok(fd, "SetMute", "");
		return;
	}
	if (!strcmp(action, "ListPresets")) {
		soap_ok(fd, "ListPresets", "<CurrentPresetNameList>FactoryDefaults</CurrentPresetNameList>");
		return;
	}
	if (!strcmp(action, "SelectPreset")) {
		soap_ok(fd, "SelectPreset", "");
		return;
	}
	soap_fault(fd, 401, "Invalid Action");
}

static void handle_soap(int fd, const char *svc, const char *soap_action, const char *body,
		       const char *ua, const char *ref)
{
	char action[64] = "";
	const char *hash = strrchr(soap_action, '#');
	if (hash)
		snprintf(action, sizeof action, "%.63s", hash + 1);
	else
		snprintf(action, sizeof action, "%.63s", soap_action);
	/* SOAPACTION 头通常是 "urn:...#Action"（带引号） */
	char *a = trim(action);
	if (*a == '"' || *a == '\'')
		memmove(action, a + 1, strlen(a));
	size_t al = strlen(action);
	while (al && (action[al - 1] == '"' || action[al - 1] == '\'' || isspace((unsigned char)action[al - 1])))
		action[--al] = 0;
	t_svc = svc;
	if (!strcmp(svc, "avt")) handle_avt_soap(fd, action, body, ua, ref);
	else if (!strcmp(svc, "cm")) handle_cm_soap(fd, action);
	else if (!strcmp(svc, "rc")) handle_rc_soap(fd, action, body);
	else soap_fault(fd, 401, "Invalid Action");
}

/* GENA ------------------------------------------------------------ */

static void handle_subscribe(int fd, const char *svc, struct hreq *r)
{
	int service = !strcmp(svc, "avt") ? 0 : (!strcmp(svc, "cm") ? 1 : 2);
	if (r->sid[0]) {
		/* 续订 */
		pthread_mutex_lock(&g_subs_lock);
		for (struct sub *s = g_subs; s; s = s->next)
			if (!strcmp(s->sid, r->sid)) s->expires = time(NULL) + 1800;
		pthread_mutex_unlock(&g_subs_lock);
		char extra[128];
		snprintf(extra, sizeof extra, "SID: %s\r\nTIMEOUT: Second-1800\r\n", r->sid);
		send_resp(fd, 200, "text/xml", extra, "", 0);
		return;
	}
	char cb[512] = "";
	const char *a = strchr(r->callback, '<');
	const char *b = strchr(r->callback, '>');
	if (a && b && b > a) {
		size_t n = (size_t)(b - a - 1);
		if (n >= sizeof cb) n = sizeof cb - 1;
		memcpy(cb, a + 1, n);
		cb[n] = 0;
	}
	struct sub *s = calloc(1, sizeof *s);
	if (!s) { send_resp(fd, 500, "text/plain", NULL, "oom", 3); return; }
	char tmp[32];
	gen_id(tmp, sizeof tmp);
	snprintf(s->sid, sizeof s->sid, "uuid:%s", tmp);
	snprintf(s->callback, sizeof s->callback, "%s", cb);
	s->service = service;
	s->expires = time(NULL) + 1800;
	pthread_mutex_lock(&g_subs_lock);
	s->next = g_subs;
	g_subs = s;
	pthread_mutex_unlock(&g_subs_lock);
	char extra[160];
	snprintf(extra, sizeof extra, "SID: %s\r\nTIMEOUT: Second-1800\r\n", s->sid);
	send_resp(fd, 200, "text/xml", extra, "", 0);
	if (service == 0) {
		/* 初始 LastChange：推送真实当前状态 */
		avt_emit_state();
	}
}

static void handle_unsubscribe(int fd, struct hreq *r)
{
	pthread_mutex_lock(&g_subs_lock);
	struct sub **pp = &g_subs;
	while (*pp) {
		if (!strcmp((*pp)->sid, r->sid)) {
			struct sub *d = *pp;
			*pp = d->next;
			free(d);
			break;
		}
		pp = &(*pp)->next;
	}
	pthread_mutex_unlock(&g_subs_lock);
	send_resp(fd, 200, "text/plain", NULL, "", 0);
}

/* player page ----------------------------------------------------- */

static const char *player_html =
"<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">\n"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
"<title>castd 播放器</title><style>\n"
"html,body{margin:0;background:#000;color:#eee;font-family:system-ui,sans-serif;height:100%}\n"
"#v{width:100vw;height:100vh;object-fit:contain;background:#000;display:block}\n"
"#info{position:fixed;left:8px;top:8px;padding:4px 8px;background:rgba(0,0,0,.55);font-size:12px;color:#bbb;border-radius:4px;pointer-events:none;max-width:60vw;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}\n"
"#cache{position:fixed;right:8px;top:8px;padding:4px 10px;background:rgba(0,0,0,.55);font-size:12px;color:#9fd0ff;border-radius:4px;max-width:42vw;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}\n"
"#ctl{position:fixed;left:0;right:0;bottom:0;display:flex;align-items:center;gap:10px;padding:8px 12px;background:linear-gradient(rgba(0,0,0,0),rgba(0,0,0,.78))}\n"
"#ctl button{border:0;background:rgba(255,255,255,.12);color:#fff;width:34px;height:34px;border-radius:6px;font-size:14px;cursor:pointer;flex:none}\n"
"#seek{position:relative;flex:1;height:22px;min-width:80px}"
"#buf{position:absolute;left:0;top:9px;height:4px;background:rgba(255,255,255,.30);border-radius:2px;pointer-events:none;width:0}"
"#sk{position:relative;width:100%;-webkit-appearance:none;appearance:none;background:transparent;height:22px;margin:0}"
"#sk::-webkit-slider-runnable-track{height:4px;background:rgba(255,255,255,.18);border-radius:2px}"
"#sk::-webkit-slider-thumb{-webkit-appearance:none;width:14px;height:14px;border-radius:50%;background:#2f6fd0;margin-top:-5px;border:0}"
"#sk::-moz-range-track{height:4px;background:rgba(255,255,255,.18);border-radius:2px}"
"#sk::-moz-range-thumb{width:14px;height:14px;border-radius:50%;background:#2f6fd0;border:0}\n"
"#tm{font-variant-numeric:tabular-nums;color:#ddd;min-width:104px;text-align:right}\n"
"#ov{position:fixed;inset:0;display:none;flex-direction:column;align-items:center;justify-content:center;gap:14px;background:rgba(0,0,0,.82);text-align:center;padding:24px;box-sizing:border-box}\n"
"#ov.show{display:flex}\n"
"#msg{font-size:15px;line-height:1.5;max-width:520px;color:#f5c2c2}\n"
"#sub{font-size:12px;color:#999;max-width:520px;word-break:break-all}\n"
"#retry{display:none;padding:9px 22px;font-size:14px;border:0;border-radius:6px;background:#2f6fd0;color:#fff;cursor:pointer}\n"
"#retry.show{display:inline-block}\n"
"#spin{width:34px;height:34px;border:3px solid #333;border-top-color:#2f6fd0;border-radius:50%;animation:sp 0.9s linear infinite}\n"
"@keyframes sp{to{transform:rotate(360deg)}}\n"
"</style></head><body>\n"
"<video id=\"v\" autoplay playsinline></video>\n"
"<div id=\"info\"></div><div id=\"cache\"></div>\n"
"<div id=\"ctl\"><button id=\"pp\">&#9208;</button>\n"
"<div id=\"seek\"><div id=\"buf\"></div><input id=\"sk\" type=\"range\" min=\"0\" max=\"1\" step=\"0.1\" value=\"0\"></div>\n"
"<span id=\"tm\">0:00 / 0:00</span><button id=\"fs\">&#9974;</button></div>\n"
"<div id=\"ov\" class=\"show\"><div id=\"spin\"></div><div id=\"msg\"></div>\n"
"<div id=\"sub\"></div><button id=\"retry\">重试</button></div>\n"
"<noscript><div style=\"padding:20px\">需要启用 JavaScript 才能播放。</div></noscript>\n"
"<script src=\"/static/hls.min.js\"></script><script src=\"/static/dash.min.js\"></script>\n"
"<script src=\"/static/mpegts.min.js\"></script><script>\n"
"var p=new URLSearchParams(location.search),id=p.get('id'),live=p.get('live')==='1',\n"
"hls=p.get('hls')==='1',dash=p.get('dash')==='1',ext=(p.get('ext')||'').toLowerCase(),\n"
"seek=p.get('seek')==='1',dur=Number(p.get('duration')||0),t0=Number(p.get('t')||0);\n"
"var v=document.getElementById('v'),info=document.getElementById('info'),\n"
"ov=document.getElementById('ov'),msg=document.getElementById('msg'),\n"
"sub=document.getElementById('sub'),retry=document.getElementById('retry'),\n"
"spin=document.getElementById('spin'),ce=document.getElementById('cache'),\n"
"sk=document.getElementById('sk'),tm=document.getElementById('tm'),bufEl=document.getElementById('buf'),\n"
"pp=document.getElementById('pp'),fs=document.getElementById('fs');\n"
"var pl=null,reloaded=false,cacheDur=dur>0?dur:0,dragging=false,waitTimer=null,taskSt='';\n"
"function fmt(s){s=Math.max(0,Math.floor(s||0));var h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;\n"
"return (h?h+':':'')+(m<10?(h?'0':''):'')+m+':'+(x<10?'0':'')+x;}\n"
"function showLoad(t){ov.className='show';spin.style.display='block';retry.className='';\n"
"msg.style.color='#bbb';msg.textContent=t||'加载中…';sub.textContent='';}\n"
"function fail(t,d){ov.className='show';spin.style.display='none';\n"
"msg.style.color='#f5c2c2';msg.textContent='播放失败：'+t;sub.textContent=d||'';retry.className='show';}\n"
"function ok(){ov.className='';spin.style.display='none';}\n"
"function endMsg(t){ov.className='show';spin.style.display='none';retry.className='';\n"
"msg.style.color='#bbb';msg.textContent=t;sub.textContent='';}\n"
"function destroy(){try{if(pl&&pl.destroy)pl.destroy();if(window.__hls){window.__hls.destroy();window.__hls=null;}\n"
"if(window.__dash){window.__dash.reset();window.__dash=null;}}catch(e){}pl=null;}\n"
"function srcUrl(){return dash?('/cast/'+encodeURIComponent(id)+'/index.mpd'):\n"
"(hls?('/cast/'+encodeURIComponent(id)+'/index.m3u8'):\n"
"('/cast/'+encodeURIComponent(id)+(((ext!=='ts'&&ext!=='flv')||seek||(live&&dur>0))?'/file':'/stream')));}\n"
"function start(){destroy();reloaded=false;showLoad('');\n"
"var src=srcUrl();\n"
"info.textContent=(dash?'DASH ':(hls?'HLS ':(live?'直播 ':'点播 ')))+src;\n"
"if(dash&&window.dashjs){\n"
"var dp=dashjs.MediaPlayer().create();dp.initialize(v,src,live);pl=dp;window.__dash=dp;\n"
"dp.on('error',function(e){var m=(e&&e.error&&(e.error.message||e.error.code))||'未知';fail('DASH '+m,'');},null);\n"
"dp.on('canPlay',ok,null);\n"
"}else if(hls&&window.Hls&&Hls.isSupported()){\n"
"var h=new Hls({enableWorker:true,lowLatencyMode:false});pl=h;window.__hls=h;\n"
"h.loadSource(src);h.attachMedia(v);\n"
"h.on(Hls.Events.MANIFEST_PARSED,function(){v.play().catch(function(){});});\n"
"h.on(Hls.Events.ERROR,function(ev,d){if(!d||!d.fatal)return;\n"
"if(d.type==='networkError'&&!reloaded){reloaded=true;showLoad('网络错误，正在重试…');h.startLoad();return;}\n"
"if(d.type==='mediaError'&&!reloaded){reloaded=true;showLoad('解码错误，正在恢复…');h.recoverMediaError();return;}\n"
"fail(d.type+'/'+d.details,src);});\n"
"}else if(hls){v.src=src;v.play().catch(function(){});}\n"
"else if((ext==='ts'||ext==='flv')&&window.mpegts&&mpegts.isSupported()){\n"
"var cfg;if(live&&dur>0){cfg={type:'flv',isLive:false,url:src,duration:dur,seekType:'range'};}\n"
"else{cfg={type:'mse',isLive:live,url:src};if(dur>0)cfg.duration=dur;}\n"
"var mp=mpegts.createPlayer(cfg);pl=mp;mp.attachMediaElement(v);\n"
"mp.on(mpegts.Events.ERROR,function(t,d){fail('mpegts '+t,d||'');});\n"
"mp.load();mp.play().catch(function(){});}\n"
"else{v.src=src;v.play().catch(function(){});}\n"
"if(t0>0){var once=function(){v.removeEventListener('loadedmetadata',once);\n"
"var mx=cacheDur>0?cacheDur:(isFinite(v.duration)?v.duration:0);\n"
"try{v.currentTime=Math.min(t0,Math.max(0,mx-0.3));}catch(e){}};\n"
"v.addEventListener('loadedmetadata',once);}\n"
"}\n"
"function curDur(){if(isFinite(v.duration)&&v.duration>0)return v.duration;return cacheDur>0?cacheDur:0;}\n"
"function updBuf(){var d=curDur();var e=0;\n"
"try{if(v.buffered&&v.buffered.length)e=v.buffered.end(v.buffered.length-1);}catch(x){}\n"
"bufEl.style.width=(d>0?Math.min(100,e/d*100):0)+'%';}\n"
"function updUI(){\n"
"if(!dragging){var d=curDur();sk.max=d>0?d:1;sk.value=Math.min(v.currentTime||0,d>0?d:1);}\n"
"tm.textContent=fmt(v.currentTime||0)+' / '+fmt(curDur());updBuf();\n"
"pp.innerHTML=v.paused?'&#9654;':'&#9208;';}\n"
"v.addEventListener('timeupdate',updUI);v.addEventListener('play',updUI);\n"
"v.addEventListener('pause',updUI);v.addEventListener('durationchange',updUI);\n"
"v.addEventListener('progress',updBuf);v.addEventListener('seeked',updBuf);\n"
"setInterval(updBuf,1000);\n"
"sk.addEventListener('input',function(){dragging=true;tm.textContent=fmt(sk.value)+' / '+fmt(Number(sk.max));});\n"
"sk.addEventListener('change',function(){dragging=false;t0=Number(sk.value);start();});\n"
"pp.onclick=function(){if(v.paused)v.play().catch(function(){});else v.pause();};\n"
"fs.onclick=function(){if(document.fullscreenElement)document.exitFullscreen();\n"
"else if(document.documentElement.requestFullscreen)document.documentElement.requestFullscreen();};\n"
"function pollCache(){if(!live)return;\n"
"fetch('/api/tasks').then(function(r){return r.json();}).then(function(ts){\n"
"var t=null;for(var i=0;i<ts.length;i++)if(ts[i].id===id)t=ts[i];\n"
"if(t)taskSt=t.status||'';\n"
"if(!t)return;var d=Number(t.duration)||0;if(d<=0)return;\n"
"cacheDur=d;ce.textContent='已缓存 '+fmt(d);updUI();\n"
"if(waitTimer&&d>dur+1){clearTimeout(waitTimer);waitTimer=null;t0=Math.max(0,dur-0.3);dur=d;start();}\n"
"}).catch(function(){});}\n"
"setInterval(pollCache,3000);pollCache();\n"
"v.addEventListener('playing',ok);\n"
"v.addEventListener('ended',function(){\n"
"if(!live){endMsg('播放结束');return;}\n"
"pollCache();\n"
"if(cacheDur>dur+1){t0=Math.max(0,dur-0.3);dur=cacheDur;start();return;}\n"
"ok();\n"
"if(taskSt==='downloading'){endMsg('已播放到缓存末尾，等待新内容…');\n"
"waitTimer=setTimeout(function(){waitTimer=null;pollCache();},3000);}\n"
"else{endMsg('已播放到缓存末尾（录制已结束）');}\n"
"});\n"
"v.addEventListener('error',function(){var e=v.error;\n"
"var codes={1:'加载被中止',2:'网络错误',3:'解码失败',4:'格式/编码不支持'};\n"
"fail(codes[e&&e.code]||'媒体错误',(e&&e.message)||srcUrl());});\n"
"retry.onclick=function(){start();};\n"
"if(!id){fail('缺少播放参数 id','请从投屏任务列表点击「播放」');}else{start();}\n"
"</script></body></html>\n";

/* route ----------------------------------------------------------- */

static void route(int fd, struct hreq *r, struct sockaddr_in *peer)
{
	if (!g_cfg.allow_public && !is_private_ip(peer->sin_addr.s_addr)) {
		send_resp(fd, 403, "text/plain", NULL, "lan only", 8);
		return;
	}
	const char *path = r->path;

	if (!strncmp(path, "/ctl/", 5) || !strcmp(path, "/description.xml")) {
		logmsg("req %s %s%s%s ua=%.48s from %s", r->method, path,
		       r->soap_action[0] ? " action=" : "",
		       r->soap_action[0] ? r->soap_action : "",
		       r->ua, inet_ntoa(peer->sin_addr));
	}
	if (!strcmp(r->method, "OPTIONS")) {
		send_resp(fd, 200, "text/plain", NULL, "", 0);
		return;
	}
	if (!strcmp(path, "/") || !strcmp(path, "/player")) {
		send_resp(fd, 200, "text/html; charset=utf-8", NULL, player_html, strlen(player_html));
		return;
	}
	if (!strcmp(path, "/description.xml")) {
		char body[4096];
		const char *fname = g_cfg.friendly[0] ? g_cfg.friendly : "castd";
		sbuf fe;
		sb_init(&fe);
		xml_escape_into(&fe, fname);
		int n = snprintf(body, sizeof body, desc_xml, fe.p ? fe.p : "castd", g_udn, g_udn);
		sb_free(&fe);
		send_resp(fd, 200, "text/xml; charset=utf-8", NULL, body, (size_t)n);
		return;
	}
	if (!strcmp(path, "/scpd/avt.xml")) {
		send_resp(fd, 200, "text/xml", NULL, avt_scpd, strlen(avt_scpd));
		return;
	}
	if (!strcmp(path, "/scpd/cm.xml")) {
		send_resp(fd, 200, "text/xml", NULL, cm_scpd, strlen(cm_scpd));
		return;
	}
	if (!strcmp(path, "/scpd/rc.xml")) {
		send_resp(fd, 200, "text/xml", NULL, rc_scpd, strlen(rc_scpd));
		return;
	}
	if (!strcmp(path, "/ctl/avt") || !strcmp(path, "/ctl/cm") || !strcmp(path, "/ctl/rc")) {
		if (strcmp(r->method, "POST")) { send_resp(fd, 405, "text/plain", NULL, "post", 4); return; }
		const char *svc = path[5] == 'a' ? "avt" : (path[5] == 'c' ? "cm" : "rc");
		handle_soap(fd, svc, r->soap_action, r->body ? r->body : "",
			    r->ua, r->referer);
		return;
	}
	if (!strncmp(path, "/evt/", 5)) {
		const char *svc = path + 5;
		if (!strcmp(r->method, "SUBSCRIBE")) { handle_subscribe(fd, svc, r); return; }
		if (!strcmp(r->method, "UNSUBSCRIBE")) { handle_unsubscribe(fd, r); return; }
		send_resp(fd, 405, "text/plain", NULL, "method", 6);
		return;
	}
	if (!strcmp(path, "/api/tasks")) {
		char *j = tasks_json();
		send_json(fd, 200, j ? j : "[]");
		free(j);
		return;
	}
	if (!strcmp(path, "/api/status")) {
		sbuf jb;
		sb_init(&jb);
		sb_puts(&jb, "{\"ok\":true,\"version\":\"");
		json_escape_into(&jb, CASTD_VERSION);
		sb_puts(&jb, "\",\"friendly\":\"");
		json_escape_into(&jb, g_cfg.friendly[0] ? g_cfg.friendly : "castd");
		sb_puts(&jb, "\",\"lan_ip\":\"");
		json_escape_into(&jb, g_lan_ip);
		char tail[96];
		snprintf(tail, sizeof tail, "\",\"port\":%d,\"tasks\":%d}", g_cfg.port, g_task_count);
		sb_puts(&jb, tail);
		send_json(fd, 200, jb.p ? jb.p : "{}");
		sb_free(&jb);
		return;
	}
	if (!strcmp(path, "/healthz")) {
		/* 健康检查：状态 + 下载目录磁盘余量（同受内网限制保护） */
		char j[512];
		long long fb = disk_free_bytes(g_cfg.dir);
		snprintf(j, sizeof j,
			 "{\"ok\":%s,\"version\":\"%s\",\"dir\":\"%s\",\"disk_free\":%lld,"
			 "\"disk_free_mb\":%lld}",
			 fb >= 0 ? "true" : "false", CASTD_VERSION, g_cfg.dir, fb,
			 fb >= 0 ? fb / (1024 * 1024) : -1);
		send_json(fd, 200, j);
		return;
	}
	if (!strcmp(path, "/api/cast") && !strcmp(r->method, "POST")) {
		char url[MAX_URL] = "", title[MAX_NAME] = "", ua[256] = "", ref[512] = "";
		if (r->body && r->body[0] == '{') {
			json_error_t e;
			json_t *o = json_loads(r->body, 0, &e);
			if (o) {
				const char *u = json_string_value(json_object_get(o, "url"));
				const char *t = json_string_value(json_object_get(o, "title"));
				if (u) snprintf(url, sizeof url, "%s", u);
				if (t) snprintf(title, sizeof title, "%s", t);
				const char *ju = json_string_value(json_object_get(o, "ua"));
				const char *jr = json_string_value(json_object_get(o, "referer"));
				if (ju) snprintf(ua, sizeof ua, "%s", ju);
				if (jr) snprintf(ref, sizeof ref, "%s", jr);
				json_decref(o);
			}
		} else if (r->body) {
			char *save = NULL;
			for (char *kv = strtok_r(r->body, "&", &save); kv; kv = strtok_r(NULL, "&", &save)) {
				char *eq = strchr(kv, '=');
				if (!eq) continue;
				*eq = 0;
				if (!strcmp(kv, "url")) { url_decode(eq + 1, url, sizeof url); }
				else if (!strcmp(kv, "title")) { url_decode(eq + 1, title, sizeof title); }
				else if (!strcmp(kv, "ua")) { url_decode(eq + 1, ua, sizeof ua); }
				else if (!strcmp(kv, "referer")) { url_decode(eq + 1, ref, sizeof ref); }
			}
		}
		if (!url[0]) { send_json(fd, 400, "{\"ok\":false,\"error\":\"url required\"}"); return; }
		g_tl_ua = ua[0] ? ua : NULL;
		g_tl_ref = ref[0] ? ref : NULL;
		struct task *t = task_create(url, title);
		g_tl_ua = NULL;
		g_tl_ref = NULL;
		if (!t) {
			if (g_task_count >= g_cfg.max_tasks)
				send_json(fd, 429, "{\"ok\":false,\"error\":\"任务数已达上限\"}");
			else
				send_json(fd, 500, "{\"ok\":false,\"error\":\"oom\"}");
			return;
		}
		task_start(t);
		char j[256];
		snprintf(j, sizeof j, "{\"ok\":true,\"id\":\"%s\"}", t->id);
		send_json(fd, 200, j);
		return;
	}
	if (!strncmp(path, "/api/task/", 10)) {
		char id[64] = "";
		const char *p = path + 10;
		const char *slash = strchr(p, '/');
		if (slash) {
			size_t n = (size_t)(slash - p);
			if (n >= sizeof id) n = sizeof id - 1;
			memcpy(id, p, n);
			id[n] = 0;
			const char *act = slash + 1;
			struct task *t = task_find(id);
			if (!t) { send_json(fd, 404, "{\"ok\":false,\"error\":\"no task\"}"); return; }
			if (!strcmp(act, "cancel")) task_cancel(t);
			else if (!strcmp(act, "pause")) task_pause(t);
			else if (!strcmp(act, "stop")) task_stop(t);
			else if (!strcmp(act, "delete")) task_delete(t);
			else if (!strcmp(act, "resume")) task_resume(t);
			send_json(fd, 200, "{\"ok\":true}");
			return;
		}
	}
	if (!strncmp(path, "/cast/", 6)) {
		char id[64] = "";
		const char *p = path + 6;
		const char *slash = strchr(p, '/');
		if (slash) {
			size_t n = (size_t)(slash - p);
			if (n >= sizeof id) n = sizeof id - 1;
			memcpy(id, p, n);
			id[n] = 0;
			const char *act = slash + 1;
			struct task *t = task_find(id);
			if (!t) { send_resp(fd, 404, "text/plain", NULL, "no task", 7); return; }
			if (t->dash) {
				if (!strcmp(act, "index.mpd")) {
					for (int i = 0; i < 50 && access(t->path, F_OK) != 0; i++)
						usleep(100000);
					if (access(t->path, F_OK) != 0) {
						send_resp(fd, 503, "text/plain", "Retry-After: 1\r\n", "not ready", 9);
						return;
					}
					serve_static(fd, t->path, "application/dash+xml");
					return;
				}
				if (!strncmp(act, "dash/", 5)) {
					const char *rest = act + 5;
					int is_audio = !strncmp(rest, "a/", 2);
					if (!strncmp(rest, "v/", 2) || is_audio) {
						const char *name = rest + 2;
						if (!strncmp(name, "init.mp4", 8)) {
							char ip[MAX_PATH];
							snprintf(ip, sizeof ip, "%s/%sinit.mp4", t->hls_dir,
								 is_audio ? "a" : "");
							serve_static(fd, ip, "video/mp4");
							return;
						}
						int idx = atoi(name);
						if (task_fetch_track(t, is_audio ? 1 : 0, idx) != 0) {
							send_resp(fd, 503, "text/plain", "Retry-After: 1\r\n", "segment not ready", 17);
							return;
						}
						char sp[MAX_PATH];
						if (is_audio)
							task_aseg_path(t, idx, sp, sizeof sp);
						else
							task_seg_path(t, idx, sp, sizeof sp);
						serve_static(fd, sp, is_audio ? "audio/mp4" : "video/mp4");
						return;
					}
					send_resp(fd, 404, "text/plain", NULL, "dash", 4);
					return;
				}
			}
			if (t->hls) {
				if (!strcmp(act, "index.m3u8")) {
					for (int i = 0; i < 50 && access(t->path, F_OK) != 0; i++)
						usleep(100000);
					if (access(t->path, F_OK) != 0) {
						send_resp(fd, 503, "text/plain", "Retry-After: 1\r\n", "not ready", 9);
						return;
					}
					serve_static(fd, t->path, "application/vnd.apple.mpegurl");
					return;
				}
				if (!strncmp(act, "seg/", 4) || !strncmp(act, "seg_", 4)) {
					/* seg/<n> 新格式；seg_00000.ts 旧清单文件名（兼容已下载任务） */
					int idx = atoi(act + 4);
					if (task_fetch_seg(t, idx) != 0) {
						send_resp(fd, 503, "text/plain", "Retry-After: 1\r\n", "segment not ready", 17);
						return;
					}
					char sp[MAX_PATH];
					task_seg_path(t, idx, sp, sizeof sp);
					serve_static(fd, sp, t->use_mp4 ? "video/mp4" : "video/mp2t");
					return;
				}
				if (!strcmp(act, "init.mp4")) {
					char ip[MAX_PATH];
					snprintf(ip, sizeof ip, "%s/init.mp4", t->hls_dir);
					serve_static(fd, ip, "video/mp4");
					return;
				}
				send_resp(fd, 404, "text/plain", NULL, "hls", 3);
				return;
			}
			char ext[16] = "";
			url_ext(t->file, ext, sizeof ext);
			const char *ct = mime_of_ext(ext);
			if (!strcmp(act, "stream")) {
				if (r->range[0])
					serve_file_range(fd, t, ct, r->range);
				else
					serve_stream(fd, t, ct);
			}
			else if (!strcmp(act, "file")) serve_file_range(fd, t, ct, r->range);
			else send_resp(fd, 404, "text/plain", NULL, "no", 2);
			return;
		}
	}
	if (!strcmp(path, "/static/mpegts.min.js")) {
		serve_static(fd, "/usr/share/cast/mpegts.min.js", "application/javascript");
		return;
	}
	if (!strcmp(path, "/static/hls.min.js")) {
		serve_static(fd, "/usr/share/cast/hls.min.js", "application/javascript");
		return;
	}
	if (!strcmp(path, "/static/dash.min.js")) {
		serve_static(fd, "/usr/share/cast/dash.min.js", "application/javascript");
		return;
	}
	send_resp(fd, 404, "text/plain", NULL, "not found", 9);
}

static volatile int g_conns;

static void *conn_thread(void *arg)
{
	int fd = (int)(intptr_t)arg;
	struct sockaddr_in peer;
	socklen_t pl = sizeof peer;
	getpeername(fd, (struct sockaddr *)&peer, &pl);
	struct hreq r;
	memset(&r, 0, sizeof r);
	if (read_request(fd, &r) == 0)
		route(fd, &r, &peer);
	hreq_free(&r);
	close(fd);
	__sync_sub_and_fetch(&g_conns, 1);
	return NULL;
}

static void *http_thread(void *arg)
{
	(void)arg;
	int s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0) { logmsg("http socket: %s", strerror(errno)); return NULL; }
	int one = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)g_cfg.port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
		logmsg("http bind %d: %s", g_cfg.port, strerror(errno));
		close(s);
		g_fatal = 1;
		return NULL;
	}
	listen(s, 32);
	g_http_ready = 1;
	logmsg("http listening on 0.0.0.0:%d (lan %s)", g_cfg.port, g_lan_ip);
	while (g_running) {
		struct sockaddr_in p;
		socklen_t pl = sizeof p;
		int c = accept(s, (struct sockaddr *)&p, &pl);
		if (c < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if (__sync_add_and_fetch(&g_conns, 1) > 64) {
			__sync_sub_and_fetch(&g_conns, 1);
			close(c);
			continue;
		}
		pthread_t th;
		if (pthread_create(&th, NULL, conn_thread, (void *)(intptr_t)c) == 0)
			pthread_detach(th);
		else {
			__sync_sub_and_fetch(&g_conns, 1);
			close(c);
		}
	}
	close(s);
	return NULL;
}

/* ------------------------------------------------------------------ */
/* private protocol (CPP1)                                            */
/*                                                                    */
/* 自有投屏协议，供配套客户端/脚本使用（乐联/Lelink 为加密私有协议，  */
/* 无 SDK 与抓包无法兼容，故这里提供我们自己的可编程协议）：           */
/*                                                                    */
/*  UDP <proto_port>: 发现。发送 "CASTD-DISCOVER"（或任意含该串的     */
/*    数据报），设备回一个 JSON 广播包：                              */
/*    {"castd":1,"name":..,"ip":..,"port":<http>,"proto_port":<n>,    */
/*     "udn":..,"version":..}                                         */
/*                                                                    */
/*  TCP <proto_port>: 换行分隔 JSON 命令，每行一条，每行回一行 JSON： */
/*    {"cmd":"cast","url":"...","title":"..."}                        */
/*    {"cmd":"play"} {"cmd":"pause"} {"cmd":"stop"}                   */
/*    {"cmd":"seek","pos":12.5}                                       */
/*    {"cmd":"volume","v":50} {"cmd":"mute","m":1}                    */
/*    {"cmd":"status"}                                                */
/*  响应统一为 {"ok":true,...} 或 {"ok":false,"error":"..."}。        */
/* ------------------------------------------------------------------ */

static void proto_status_json(char *out, size_t outsz)
{
	pthread_mutex_lock(&g_avt.lock);
	const char *st = avt_state_str(g_avt.state);
	double pos = avt_position_locked();
	double dur = avt_duration_locked();
	char title[MAX_NAME], uri[MAX_URL], tid[40];
	snprintf(title, sizeof title, "%s", g_avt.title);
	snprintf(uri, sizeof uri, "%s", g_avt.uri);
	snprintf(tid, sizeof tid, "%s", g_avt.task_id);
	pthread_mutex_unlock(&g_avt.lock);
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"ok\":true,\"state\":\"");
	json_escape_into(&b, st);
	char mid[128];
	snprintf(mid, sizeof mid, "\",\"pos\":%.3f,\"duration\":%.3f,\"title\":\"", pos, dur);
	sb_puts(&b, mid);
	json_escape_into(&b, title);
	sb_puts(&b, "\",\"uri\":\"");
	json_escape_into(&b, uri);
	sb_puts(&b, "\",\"task\":\"");
	json_escape_into(&b, tid);
	char tail[64];
	snprintf(tail, sizeof tail, "\",\"volume\":%d,\"mute\":%d}", g_volume, g_mute ? 1 : 0);
	sb_puts(&b, tail);
	snprintf(out, outsz, "%s", b.p ? b.p : "{\"ok\":false}");
	sb_free(&b);
}

static void proto_dispatch(const char *line, char *out, size_t outsz)
{
	out[0] = 0;
	json_error_t e;
	json_t *o = json_loads(line, 0, &e);
	if (!o) {
		snprintf(out, outsz, "{\"ok\":false,\"error\":\"bad json\"}");
		return;
	}
	const char *cmd = json_string_value(json_object_get(o, "cmd"));
	if (!cmd) {
		snprintf(out, outsz, "{\"ok\":false,\"error\":\"no cmd\"}");
		json_decref(o);
		return;
	}
	if (!strcmp(cmd, "cast")) {
		const char *url = json_string_value(json_object_get(o, "url"));
		const char *title = json_string_value(json_object_get(o, "title"));
		if (!url || !*url) {
			snprintf(out, outsz, "{\"ok\":false,\"error\":\"url required\"}");
		} else {
			sbuf mb;
			sb_init(&mb);
			sb_puts(&mb, "<DIDL-Lite><item><dc:title>");
			xml_escape_into(&mb, title && *title ? title : "");
			sb_puts(&mb, "</dc:title></item></DIDL-Lite>");
			const char *pua = json_string_value(json_object_get(o, "ua"));
			const char *pref = json_string_value(json_object_get(o, "referer"));
			g_tl_ua = (pua && *pua) ? pua : NULL;
			g_tl_ref = (pref && *pref) ? pref : NULL;
			avt_set_uri(url, mb.p ? mb.p : "");
			g_tl_ua = NULL;
			g_tl_ref = NULL;
			sb_free(&mb);
			struct task *t = task_find(g_avt.task_id);
			snprintf(out, outsz, "{\"ok\":true,\"task\":\"%s\"}",
				 t ? t->id : "");
		}
	} else if (!strcmp(cmd, "play")) {
		pthread_mutex_lock(&g_avt.lock);
		g_avt.start = time(NULL);
		g_avt.state = 2;
		pthread_mutex_unlock(&g_avt.lock);
		avt_emit_state();
		snprintf(out, outsz, "{\"ok\":true}");
	} else if (!strcmp(cmd, "pause")) {
		pthread_mutex_lock(&g_avt.lock);
		g_avt.base_pos = avt_position_locked();
		g_avt.state = 3;
		pthread_mutex_unlock(&g_avt.lock);
		avt_emit_state();
		snprintf(out, outsz, "{\"ok\":true}");
	} else if (!strcmp(cmd, "stop")) {
		pthread_mutex_lock(&g_avt.lock);
		g_avt.base_pos = 0;
		g_avt.state = 1;
		pthread_mutex_unlock(&g_avt.lock);
		avt_emit_state();
		snprintf(out, outsz, "{\"ok\":true}");
	} else if (!strcmp(cmd, "seek")) {
		double pos = json_number_value(json_object_get(o, "pos"));
		pthread_mutex_lock(&g_avt.lock);
		g_avt.base_pos = pos < 0 ? 0 : pos;
		g_avt.start = time(NULL);
		pthread_mutex_unlock(&g_avt.lock);
		snprintf(out, outsz, "{\"ok\":true,\"pos\":%.3f}", pos < 0 ? 0 : pos);
	} else if (!strcmp(cmd, "volume")) {
		int v = (int)json_integer_value(json_object_get(o, "v"));
		if (v < 0) v = 0;
		if (v > 100) v = 100;
		g_volume = v;
		snprintf(out, outsz, "{\"ok\":true,\"volume\":%d}", g_volume);
	} else if (!strcmp(cmd, "mute")) {
		g_mute = json_is_true(json_object_get(o, "m")) ||
			 json_integer_value(json_object_get(o, "m")) ? 1 : 0;
		snprintf(out, outsz, "{\"ok\":true,\"mute\":%d}", g_mute);
	} else if (!strcmp(cmd, "status")) {
		proto_status_json(out, outsz);
	} else if (!strcmp(cmd, "ping")) {
		snprintf(out, outsz, "{\"ok\":true,\"pong\":1}");
	} else {
		snprintf(out, outsz, "{\"ok\":false,\"error\":\"unknown cmd\"}");
	}
	json_decref(o);
}

static void proto_handle_client(int fd, struct sockaddr_in *peer)
{
	if (!g_cfg.allow_public && !is_private_ip(peer->sin_addr.s_addr)) {
		const char *deny = "{\"ok\":false,\"error\":\"lan only\"}\n";
		send(fd, deny, strlen(deny), MSG_NOSIGNAL);
		return;
	}
	char buf[8192];
	size_t used = 0;
	struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	while (used < sizeof buf - 1) {
		ssize_t n = recv(fd, buf + used, sizeof buf - 1 - used, 0);
		if (n <= 0)
			break;
		used += (size_t)n;
		buf[used] = 0;
		char *start = buf;
		char *nl;
		while ((nl = strchr(start, '\n')) != NULL) {
			*nl = 0;
			char *cmd = trim(start);
			if (*cmd) {
				char out[4096];
				proto_dispatch(cmd, out, sizeof out);
				size_t ol = strlen(out);
				out[ol++] = '\n';
				if (send(fd, out, ol, MSG_NOSIGNAL) < 0)
					return;
			}
			start = nl + 1;
		}
		/* 未成行的部分移到开头 */
		size_t rem = used - (size_t)(start - buf);
		if (rem)
			memmove(buf, start, rem);
		used = rem;
	}
}

static void proto_discover_reply(int fd, struct sockaddr_in *from)
{
	char ip[64];
	snprintf(ip, sizeof ip, "%s", g_lan_ip);
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"castd\":1,\"name\":\"");
	json_escape_into(&b, g_cfg.friendly[0] ? g_cfg.friendly : "castd");
	sb_puts(&b, "\",\"ip\":\"");
	json_escape_into(&b, ip);
	sb_puts(&b, "\",\"udn\":\"");
	json_escape_into(&b, g_udn);
	sb_puts(&b, "\",\"version\":\"");
	json_escape_into(&b, CASTD_VERSION);
	sb_puts(&b, "\"");
	char tail[96];
	snprintf(tail, sizeof tail, ",\"port\":%d,\"proto_port\":%d}",
		 g_cfg.port, g_cfg.proto_port);
	sb_puts(&b, tail);
	sendto(fd, b.p, b.len, 0, (struct sockaddr *)from, sizeof *from);
	sb_free(&b);
}

static void *proto_thread(void *arg)
{
	(void)arg;
	int tcp = socket(AF_INET, SOCK_STREAM, 0);
	int udp = socket(AF_INET, SOCK_DGRAM, 0);
	if (tcp < 0 || udp < 0) {
		logmsg("proto socket failed: %s", strerror(errno));
		if (tcp >= 0) close(tcp);
		if (udp >= 0) close(udp);
		return NULL;
	}
	int one = 1;
	setsockopt(tcp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	setsockopt(udp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)g_cfg.proto_port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(tcp, (struct sockaddr *)&a, sizeof a) < 0) {
		logmsg("proto tcp bind %d: %s", g_cfg.proto_port, strerror(errno));
		close(tcp);
		close(udp);
		return NULL;
	}
	if (bind(udp, (struct sockaddr *)&a, sizeof a) < 0) {
		logmsg("proto udp bind %d: %s", g_cfg.proto_port, strerror(errno));
		close(tcp);
		close(udp);
		return NULL;
	}
	listen(tcp, 16);
	logmsg("private protocol (CPP1) on tcp/udp %d", g_cfg.proto_port);

	while (g_running) {
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(tcp, &rf);
		FD_SET(udp, &rf);
		int maxfd = tcp > udp ? tcp : udp;
		struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
		int r = select(maxfd + 1, &rf, NULL, NULL, &tv);
		if (r <= 0)
			continue;
		if (FD_ISSET(udp, &rf)) {
			char buf[1024];
			struct sockaddr_in from;
			socklen_t fl = sizeof from;
			int n = (int)recvfrom(udp, buf, sizeof buf - 1, 0,
					      (struct sockaddr *)&from, &fl);
			if (n > 0) {
				buf[n] = 0;
				/* 仅接受标准发现报文；默认只响应内网来源 */
				if (strncmp(buf, "CASTD-DISCOVER", 14))
					continue;
				if (!g_cfg.allow_public &&
				    !is_private_ip(from.sin_addr.s_addr))
					continue;
				proto_discover_reply(udp, &from);
			}
		}
		if (FD_ISSET(tcp, &rf)) {
			struct sockaddr_in p;
			socklen_t pl = sizeof p;
			int c = accept(tcp, (struct sockaddr *)&p, &pl);
			if (c >= 0) {
				proto_handle_client(c, &p);
				close(c);
			}
		}
	}
	close(tcp);
	close(udp);
	return NULL;
}



static void on_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

int main(int argc, char **argv)
{
	int no_ssdp = 0;
	cfg_default();
	cfg_load();
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--no-ssdp")) no_ssdp = 1;
		else if (!strcmp(argv[i], "--port") && i + 1 < argc) g_cfg.port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--dir") && i + 1 < argc) snprintf(g_cfg.dir, sizeof g_cfg.dir, "%s", argv[++i]);
		else if (!strcmp(argv[i], "--friendly") && i + 1 < argc) snprintf(g_cfg.friendly, sizeof g_cfg.friendly, "%s", argv[++i]);
		else if (!strcmp(argv[i], "--ua") && i + 1 < argc) snprintf(g_cfg.ua, sizeof g_cfg.ua, "%s", argv[++i]);
		else if (!strcmp(argv[i], "--referer") && i + 1 < argc) snprintf(g_cfg.referer, sizeof g_cfg.referer, "%s", argv[++i]);
		else if (!strcmp(argv[i], "--maxbw") && i + 1 < argc) g_cfg.max_bw = atol(argv[++i]);
		else if (!strcmp(argv[i], "--max-tasks") && i + 1 < argc) g_cfg.max_tasks = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--no-proto")) g_cfg.proto_enabled = 0;
		else if (!strcmp(argv[i], "--proto-port") && i + 1 < argc) g_cfg.proto_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--help")) {
			printf("castd %s\n--no-ssdp --port N --dir PATH --friendly NAME --ua STR --referer STR --maxbw N --max-tasks N --no-proto --proto-port N\n", CASTD_VERSION);
			return 0;
		}
	}
	if (g_cfg.port <= 0 || g_cfg.port > 65535) g_cfg.port = 49152;
	if (g_cfg.max_tasks < 1) g_cfg.max_tasks = 1;
	if (g_cfg.max_tasks > MAX_TASKS) g_cfg.max_tasks = MAX_TASKS;

	srand((unsigned)time(NULL) ^ (unsigned)getpid());
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	curl_global_init(CURL_GLOBAL_DEFAULT);

	detect_lan_ip();
	detect_udn();
	ensure_dir(g_cfg.dir);
	task_load_all();
	if (!g_cfg.friendly[0]) {
		char h[128] = "castd";
		gethostname(h, sizeof h);
		char *d = strchr(h, '.');
		if (d) *d = 0;
		snprintf(g_cfg.friendly, sizeof g_cfg.friendly, "%s", h);
	}

	g_log_syslog = g_cfg.log_syslog;
#ifdef __linux__
	if (g_log_syslog)
		openlog("castd", LOG_PID, LOG_DAEMON);
#endif

	logmsg("castd %s starting: dir=%s port=%d lan=%s udn=%s",
	       CASTD_VERSION, g_cfg.dir, g_cfg.port, g_lan_ip, g_udn);

	pthread_t ht;
	pthread_create(&ht, NULL, http_thread, NULL);
	pthread_t st;
	if (!no_ssdp)
		pthread_create(&st, NULL, ssdp_thread, NULL);
	pthread_t pt;
	if (g_cfg.proto_enabled)
		pthread_create(&pt, NULL, proto_thread, NULL);

	/* 等待 HTTP 监听就绪；若关键端口 bind 失败则快速失败 */
	for (int i = 0; i < 50 && !g_http_ready && !g_fatal; i++)
		usleep(100000);
	if (g_fatal) {
		logmsg("fatal: HTTP port %d unavailable, exiting", g_cfg.port);
		return 1;
	}

	while (g_running)
		sleep(1);

	if (!no_ssdp && g_ssdp_fd >= 0)
		ssdp_notify("ssdp:byebye");
	logmsg("castd stopping");
	return 0;
}

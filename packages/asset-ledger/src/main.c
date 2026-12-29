#include "app.h"
#include <signal.h>
#include <unistd.h>
#include <zlib.h>

static struct mg_mgr s_mgr;
static int g_running = 1;

/* 在 d[0..n) 里找 needle（长度 nl），返回首次出现的位置；找不到返回 NULL。
     不用 memmem：那是 GNU 扩展，musl 目标上不一定提供，且部分实现忽略 len 直接按
     字符串比较，结果不可靠（曾导致 index.html 的版本指纹替换不生效）。 */
static const unsigned char *find_bytes(const unsigned char *d, unsigned int n,
                                       const unsigned char *needle, unsigned int nl) {
    if (!d || !needle || nl == 0 || n < nl) return NULL;
    unsigned char first = needle[0];
    for (unsigned int i = 0; i + nl <= n; i++) {
        if (d[i] != first) continue;
        int hit = 1;
        for (unsigned int k = 1; k < nl; k++)
            if (d[i + k] != needle[k]) { hit = 0; break; }
        if (hit) return d + i;
    }
    return NULL;
}

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

/* ---------- 静态资源缓存：gzip 预压缩 + ETag（P1 性能） ----------
   此前后端对静态文件既不 gzip 也无 ETag，还强制 Connection: close：
   app.js 231KB 每次全量下载、每个视图的首屏多个请求各开新连接。
   改为：启动时一次性 gzip 压缩 + FNV-1a ETag，命中 If-None-Match 回 304，
   支持 keep-alive（去掉 Connection: close），并在 Accept-Encoding 时发 gzip。 */
typedef struct {
    const emb_file *f;
    const unsigned char *body;    /* 实际发出的字节（html 可能是替换后的副本） */
    unsigned int blen;
    unsigned char *own;            /* body 若非 f->data，则必须 free */
    unsigned char *gz; unsigned int gzlen;
    char etag_raw[24], etag_gz[24];
} emb_cached;
static emb_cached *g_emb = NULL;
static int g_emb_n = 0;
static char g_build_id[64] = "local";

/* 从内嵌 app.js 字节里提取 const BUILD_ID = 'xxxx'; 的 xxxx（构建号）。
   app.js 由 stamp_build_id.py 写死构建号，与 index.html 的 ?v= 指纹同源。
   此前服务端用 -DBUILD_ID 宏替换 index.html，但 stamp-web 改 app.js 的 BUILD_ID 时
   embedded.o 重编、main.o 不重编 → 宏滞后，index.html 指纹与 app.js 实际版本不一致
   （表现：标题栏/源码已是新构建号，浏览器仍按旧指纹缓存旧 app.js）。
   改为运行时从 app.js 提取：两者永远一致，不依赖 make 对宏的依赖跟踪。 */
static void extract_build_id(const unsigned char *data, unsigned int len) {
    static const unsigned char key[] = "const BUILD_ID = '";
    const unsigned char *p = find_bytes(data, len, key, (unsigned int)(sizeof(key) - 1));
    if (!p) return;
    p += sizeof(key) - 1;
    unsigned int i = 0;
    while (i + 1 < sizeof(g_build_id) && (unsigned int)(p - data) < len) {
        unsigned char ch = *p;
        if (!(ch >= '0' && ch <= '9') && !(ch >= 'a' && ch <= 'f')) break;
        g_build_id[i++] = (char)ch; p++;
    }
    g_build_id[i] = 0;
}

/* 运行时构建号访问器：/api/health 用它（见 app.h），与 app.js 实际版本同源。 */
const char *app_build_id(void) { return g_build_id; }

static void fnv1a(const unsigned char *d, unsigned int n, char out[24]) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned int i = 0; i < n; i++) { h ^= d[i]; h *= 1099511628211ULL; }
    snprintf(out, 24, "\"%016llx\"", (unsigned long long)h);
}
static unsigned char *gz_compress(const unsigned char *src, unsigned int slen, unsigned int *outlen) {
    /* compress2() 输出的是 **zlib** 流（2 字节 zlib 头 + Adler32），不是 gzip：
       浏览器按 Content-Encoding: gzip 解码会 ERR_CONTENT_DECODING_FAILED（curl 不校验所以没暴露）。
       必须用 deflateInit2 + windowBits=15|16 生成真正的 gzip 流（0x1f 0x8b 头）。 */
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_BEST_SPEED, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return NULL;
    uLongf dlen = compressBound(slen);
    unsigned char *dst = malloc(dlen ? dlen : 1);
    if (!dst) { deflateEnd(&zs); return NULL; }
    zs.next_in = (Bytef *)src; zs.avail_in = slen;
    zs.next_out = dst; zs.avail_out = dlen;
    if (deflate(&zs, Z_FINISH) != Z_STREAM_END) { deflateEnd(&zs); free(dst); return NULL; }
    *outlen = (unsigned int)zs.total_out;
    deflateEnd(&zs);
    return dst;
}
static void emb_init(void) {
    if (g_emb) return;
    int n = embed_count();
    g_emb = calloc(n > 0 ? n : 1, sizeof(emb_cached));
    g_emb_n = n;
    /* 先提取构建号（内嵌 app.js 是唯一可信来源），再替换 index.html 指纹，
       保证 ?v= 与 app.js 的 const BUILD_ID 完全一致。 */
    for (int i = 0; i < n; i++) {
        const emb_file *f = embed_at(i);
        if (f->path && strcmp(f->path, "/app.js") == 0) {
            extract_build_id(f->data, f->len);
            break;
        }
    }
    for (int i = 0; i < n; i++) {
        const emb_file *f = embed_at(i);
        emb_cached *e = &g_emb[i];
        e->f = f;
        e->body = f->data;
        e->blen = f->len;
        /* index.html 里 /style.css?v="__BUILD_ID__" 、/app.js?v="__BUILD_ID__" 是缓存指纹：
           版本一变 URL 就变，浏览器必然重新取 app.js。不做这一步，用户浏览器里的旧
           app.js 会在 304/启发式缓存下一直留着，表现为「明明部署了新二进制，前端还是
           旧行为」（如已修好的 U 位校验仍报错）。替换后的字节才是 ETag/gzip 的输入。 */
        if (strstr(f->mime, "text/html")) {
            /* 逐次替换所有出现（index.html 里有两处：style.css / app.js 的 ?v=） */
            const unsigned char *ph = (const unsigned char *)"__BUILD_ID__";
            unsigned int plen = (unsigned int)strlen((const char *)ph);
            const unsigned char *p = find_bytes(f->data, f->len, ph, plen);
            if (p) {
                unsigned char *nb = malloc(f->len + 64);
                if (nb) {
                    const unsigned char *base = f->data;
                    const unsigned char *src = base;
                    unsigned int total = 0, bl = (unsigned int)strlen(g_build_id);
                    while (p) {
                        memcpy(nb + total, src, (unsigned int)(p - src));
                        total += (unsigned int)(p - src);
                        memcpy(nb + total, g_build_id, bl); total += bl;
                        src = p + plen;
                        p = find_bytes(src, f->len - (unsigned int)(src - base), ph, plen);
                    }
                    memcpy(nb + total, src, f->len - (unsigned int)(src - base));
                    total += f->len - (unsigned int)(src - base);
                    e->body = nb; e->blen = total; e->own = nb;
                }
            }
        }
        fnv1a(e->body, e->blen, e->etag_raw);
        /* 只压缩文本类 >256B（小文件压缩反而更大）；非文本保持原样 */
        int text = strstr(f->mime, "javascript") || strstr(f->mime, "text/css")
                || strstr(f->mime, "text/html") || strstr(f->mime, "json");
        if (text && e->blen > 256) {
            e->gz = gz_compress(e->body, e->blen, &e->gzlen);
            if (e->gz) fnv1a(e->gz, e->gzlen, e->etag_gz);
            else snprintf(e->etag_gz, sizeof(e->etag_gz), "%s", e->etag_raw);
        } else snprintf(e->etag_gz, sizeof(e->etag_gz), "%s", e->etag_raw);
    }
}
static int accepts_gzip(struct mg_http_message *hm) {
    struct mg_str *ae = mg_http_get_header(hm, "Accept-Encoding");
    if (!ae || !ae->buf) return 0;
    size_t n = ae->len;
    for (size_t i = 0; i + 3 < n; i++)
        if (ae->buf[i] == 'g' && ae->buf[i+1] == 'z' && ae->buf[i+2] == 'i' && ae->buf[i+3] == 'p') return 1;
    return 0;
}

/* 构建号：现在以运行时从内嵌 app.js 提取的 const BUILD_ID 为准（见 extract_build_id），
   index.html 的 ?v="__BUILD_ID__" 指纹替换也用同一值，前端标题栏显示 v<id> 与指纹一致。
   -DBUILD_ID 宏保留作兜底（app.js 缺失时），但不再参与 index.html 替换。 */
#ifndef BUILD_ID
#define BUILD_ID "local"
#endif

/* Serve a static file from the embedded web/ assets. */
static void serve_static(struct mg_connection *c, struct mg_http_message *hm) {
    char path[512];
    size_t n = hm->uri.len < sizeof(path) - 1 ? hm->uri.len : sizeof(path) - 1;
    memcpy(path, hm->uri.buf, n);
    path[n] = 0;
    if (strcmp(path, "/") == 0) strcpy(path, "/index.html");
    /* strip any trailing slash */
    size_t pl = strlen(path);
    while (pl > 1 && path[pl - 1] == '/') path[--pl] = 0;

    emb_init();
    emb_cached *hit = NULL;
    for (int i = 0; i < g_emb_n; i++)
        if (strcmp(g_emb[i].f->path, path) == 0) { hit = &g_emb[i]; break; }
    if (!hit) {
        mg_http_reply(c, 404, "Content-Type: text/plain; charset=utf-8\r\n", "Not found");
        return;
    }
    int gz = accepts_gzip(hm) && hit->gz != NULL;
    const char *etag = gz ? hit->etag_gz : hit->etag_raw;
    /* 304：浏览器缓存命中，省去 231KB 重传。
       注意 mongoose 的 headers 参数是逐字发送的（非 printf），ETag 需先拼好。 */
    struct mg_str *inm = mg_http_get_header(hm, "If-None-Match");
    if (inm && inm->len && inm->buf && strncmp(inm->buf, etag, inm->len) == 0) {
        char hdrs[128];
        snprintf(hdrs, sizeof(hdrs),
                 "Cache-Control: no-cache\r\n"
                 "ETag: %s\r\n", etag);
        mg_http_reply(c, 304, hdrs, "");
        return;
    }
    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs),
             "Content-Type: %s\r\n"
             "Cache-Control: no-cache\r\n"
             "ETag: %s\r\n"
             "Vary: Accept-Encoding\r\n"
             "%s",
             hit->f->mime, etag, gz ? "Content-Encoding: gzip\r\n" : "");
    /* 二进制体必须手写 mg_printf(头)+mg_send(体)：mongoose 的 %.*s 在精度处用 strnlen，
       遇 NUL 字节即截断（gzip 流大量 NUL），Content-Length 会变小 → 浏览器 gzip 解码失败。
       发完后置 c->pfn_data=NULL 通知 mongoose「响应已完成」（与 mg_http_reply 同款标记），
       连接才进入 keep-alive；否则 mongoose 发完即关闭，浏览器按 keep-alive 复用已被
       服务端关闭的 socket → 子资源卡死（线上 style.css 一直 pending 的根因）。 */
    const unsigned char *send = gz ? hit->gz : hit->body;
    unsigned int slen = gz ? hit->gzlen : hit->blen;
    mg_printf(c, "HTTP/1.1 200 OK\r\n%sContent-Length: %u\r\n\r\n", hdrs, slen);
    mg_send(c, send, slen);
    c->pfn_data = NULL;
}

static void event_handler(struct mg_connection *c, int ev, void *ev_data) {
    if (ev == MG_EV_HTTP_MSG) {
        struct mg_http_message *hm = (struct mg_http_message *)ev_data;
        /* API prefix: /api/... */
        if (hm->uri.len >= 5 && strncmp(hm->uri.buf, "/api/", 5) == 0) {
            api_handle(c, hm);
        } else {
            serve_static(c, hm);
        }
    }
}

static void usage(const char *argv0) {
    fprintf(stderr,
            "Usage: %s [-d DB_PATH] [-l LISTEN] [-p PORT]\n"
            "  -d DB_PATH   sqlite database path (default /etc/asset-ledger/asset-ledger.db)\n"
            "  -l LISTEN    listen address (default 0.0.0.0)\n"
            "  -p PORT      listen port (default 8080)\n",
            argv0);
}

int main(int argc, char **argv) {
    const char *db_path = "/etc/asset-ledger/asset-ledger.db";
    const char *listen = "0.0.0.0";
    int port = 8080;

    int opt;
    while ((opt = getopt(argc, argv, "d:l:p:h")) != -1) {
        switch (opt) {
        case 'd': db_path = optarg; break;
        case 'l': listen = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'h': usage(argv[0]); return 0;
        default: usage(argv[0]); return 1;
        }
    }

    if (db_open(db_path) != 0) {
        fprintf(stderr, "cannot open database: %s\n", db_path);
        return 1;
    }
    if (db_migrate() != 0) {
        fprintf(stderr, "database migration failed\n");
        return 1;
    }

    /* 启动即初始化内嵌静态文件（提取 app.js 的 const BUILD_ID）。
       原先 emb_init 只在首次静态请求时惰性跑：/api/health 若先于任何页面到达，
       g_build_id 仍是 "local"，health 的 build 字段失真。 */
    emb_init();

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    mg_mgr_init(&s_mgr);
    char url[128];
    snprintf(url, sizeof(url), "http://%s:%d", listen, port);
    struct mg_connection *c = mg_http_listen(&s_mgr, url, event_handler, NULL);
    if (!c) {
        fprintf(stderr, "cannot listen on %s\n", url);
        return 1;
    }
    printf("asset-ledger listening on %s, db=%s\n", url, db_path);
    fflush(stdout);

    while (g_running) {
        mg_mgr_poll(&s_mgr, 200);
    }

    mg_mgr_free(&s_mgr);
    db_close();
    printf("asset-ledger stopped\n");
    return 0;
}

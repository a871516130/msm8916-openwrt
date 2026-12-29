/*
 * op-server — usbredirect 服务端（OP 侧）
 *
 * 职责：
 *   1. 监听控制通道 OP:CTRL_PORT，接受 PC 的主动连接
 *   2. 处理 HELLO / REG / ATTACH_REQ / DETACH_REQ / UNREG
 *   3. ATTACH_REQ（由 PC 发起）时：分配数据端口 Di + 内部端口 Ii，
 *      fork worker 在 Ii(127.0.0.1, vhci attach 连) ↔ Di(0.0.0.0, PC 连) 之间双向 relay
 *   4. fork attach 子进程执行 `usbip attach -r 127.0.0.1 -p Ii -b busid`，
 *      完成后回连本进程控制端口发内部 ATTACH_DONE，转给对应 PC
 *
 * 设计要点：vhci/usbip-host 内核模块零改动；USB/IP 线协议在隧道中透明穿行。
 */
#define _GNU_SOURCE          /* accept4 等 GNU 扩展 */
#include "proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <poll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/mman.h>

#define MAXFDS      512
#define MAX_PAYLOAD 2048
#define MAX_SLOTS_HARD 32     /* 静态数组上限（须 >= vhci 最大端口数） */
#define RELAY_ACCEPT_TIMEOUT_MS 10000
/* relay-only 下 s 端是 PC2 手动 `usbip attach`，可能晚于 PC1 接入，故给足等待时间 */
#define RELAY_ONLY_ACCEPT_TIMEOUT_MS 600000

struct slot {
	int    used;
	int    pc_fd;
	uint8_t port;        /* 内部 port id（递增，仅日志用） */
	int    vhci_port;    /* 真实 vhci 端口号（attach 后从 status 抓取，-1=未知） */
	int    ii, di;
	int    relay_port;   /* relay-only：PC2 侧接入端口（仅 relay_only 模式用） */
	pid_t  worker;       /* relay worker 子进程 pid（detach 时终止，0=未知） */
	volatile int *stop_flag; /* worker 共享停止标志（mmap MAP_SHARED，父进程置 1 → worker 退出） */
	int    stop_wr;      /* worker 停止通道写端（socketpair，父进程写字节/关闭 → worker poll 唤醒） */
	uint16_t vid, pid;   /* 设备 id（DEVLIST 方向B 返回用，REG 时记录） */
	char   busid[40];
};
static struct slot slots[MAX_SLOTS_HARD];
static int max_slots = 16;    /* 实际可用槽位 = vhci_hcd 端口数（运行时从 nports 读取） */

/* ---- 转发/打洞会话池（relay-only）：独立于 vhci 槽位，中继不占槽位 ---- */
#define MAX_RSESS    64
#define RSESS_HB_TIMEOUT_MS 30000    /* 心跳超时：登记端失联即移除 */
#define HOLE_FALLBACK_TIMEOUT_MS 5000 /* 打洞等待窗口（保留定义；回落改由客户端经心跳请求，OP 不自动超时回落） */
struct rsess {
	int    used;
	int    fd;              /* 控制连接 fd */
	int    role;            /* RELAY_ROLE_SERVER/CLIENT */
	char   key[64];         /* 配对密钥 */
	char   devinfo[64];     /* 设备描述（仅日志） */
	char   ip[64];          /* OP 观察到的源 IP */
	int    port;            /* OP 观察到的源端口 */
	int    hole_port;       /* PC 上报的打洞监听端口 */
	long long last_hb;      /* 最近心跳（now_ms） */
	int    paired;          /* 已找到同 key 对端 */
	int    peer;            /* 对端 rsess 索引（配对时设置） */
	long long hole_t0;      /* 打洞开始时刻（配对时置），0=未打洞 */
	int    hole_ok;         /* 打洞成功（两端都报 ok） */
	int    fallback;        /* 已进入回落转发 */
	int    di, relay_port;  /* 回落转发两端端口 */
	pid_t  worker;          /* 回落 worker pid */
	volatile int *stop_flag; /* 回落 worker 共享停止标志 */
	int    stop_wr;         /* 回落 worker 停止通道写端（socketpair） */
};
static struct rsess rsess[MAX_RSESS];

static long long now_ms(void);   /* 前置声明（定义在 relay_run 前） */
static void stop_worker_pid(pid_t pid, volatile int **stop_flag, int *stop_wr, const char *tag);
static pid_t spawn_worker(const char *s_ip, int s_port, int di,
                          volatile int **stop_flag, int *stop_wr);

static int      ctrl_port    = USBR_CTRL_PORT;
static int      data_port_base = USBR_DATA_PORT_BASE;
static int      next_di      = USBR_DATA_PORT_BASE;
static int      next_ii_n    = 2;   /* vhci 用 loopback IP 127.0.0.N + 固定端口 3240 */
static uint8_t  next_port_id = 0;
static int      vhci_port    = 3240;   /* USB/IP 线协议端口（可配置） */
static int      relay_only   = 0;      /* 纯转发/打洞模式：OP 不挂 vhci，worker 监听外部端口供 PC2 连入 */
static int      relay_port_base = 3241; /* relay-only：PC2 接入端口基址（每设备 +1） */
static int      next_relay_port = 3241;
static char     auth_token[128] = "";  /* PSK token；空 = 不启用认证 */
static uint8_t  fd_dir[4096];          /* fd → 数据方向（HELLO 时确定） */
static time_t   last_status = 0;       /* 上次写状态文件时间 */
static volatile sig_atomic_t g_detach_all = 0;  /* SIGUSR1：主动断开所有设备 */

static void on_detach_signal(int sig)
{
	(void)sig;
	g_detach_all = 1;
}

static void log_(const char *fmt, ...)
{
	va_list ap;
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	va_start(ap, fmt);
	{
		char tbuf[32];
		strftime(tbuf, sizeof tbuf, "%H:%M:%S", tm);
		fprintf(stderr, "[%s] ", tbuf);
	}
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	fflush(stderr);
	va_end(ap);
}

static int tcp_listen(const char *addr, int port)
{
	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -1;
	int one = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in a = { 0 };
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	if (!inet_pton(AF_INET, addr, &a.sin_addr)) {
		close(s);
		return -1;
	}
	if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
		close(s);
		return -1;
	}
	if (listen(s, 8) < 0) {
		close(s);
		return -1;
	}
	return s;
}

static int tcp_connect(const char *host, int port)
{
	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -1;
	struct sockaddr_in a = { 0 };
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	if (!inet_pton(AF_INET, host, &a.sin_addr)) {
		close(s);
		return -1;
	}
	if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
		close(s);
		return -1;
	}
	return s;
}

/* ---------- worker：s 端（vhci attach 或 PC2 连入）↔ Di（pc-agent 连入）双向 relay ---------- */
/* fork 子进程不保留父进程的监听/客户端 fd（含共享 epoll 实例）。否则子进程退出时
 * 关闭这些 fd 会连带扰动共享 epoll 实例，使父进程间歇性误判客户端断开。
 * 仅保留 0/1/2（stdin/stdout/stderr）与 keep（worker 停止管道读端），
 * 后续由子进程自行建立所需 socket。 */
static void child_close_inherited_fds(int keep)
{
	for (int fd = 3; fd < 1024; fd++)
		if (fd != keep)
			close(fd);
}

/* worker 收到 SIGTERM（detach/控制断开）时立即退出。
 * 必须 async-signal-safe：worker 的 stderr 重定向到文件（全缓冲），若在此调用 log_/fprintf，
 * glibc stdio 非可重入 —— 父进程恰好也在 log_ 中时会在同一把 stdio 锁上死锁，
 * 表现为"日志已打印 退出，但进程仍存活、relay 仍在转发"。
 * 故只用 write() 落一条诊断标记，再直接 _exit()，不碰 stdio。 */
static void worker_on_term(int sig)
{
	char m[80];
	int n = snprintf(m, sizeof m, "worker pid=%d: SIGTERM received, exiting\n", (int)getpid());
	if (n > 0)
		write(2, m, (size_t)n);
	_exit(128 + sig);
}

/* 停止一个 worker：先写停止管道（主通道），再 SIGKILL 兜底。
 * 不依赖信号捕获语义 —— 本环境下 fork 出的 worker 对 SIGTERM 处理不稳定，
 * SIGKILL 不可被捕获，且 worker 每 200ms 自检一次停止管道，双保险。 */
/* 兜底：已请求停止但可能仍存活的 worker pid（本环境 SIGKILL 投递异常偏慢），
 * 主循环每 500ms 重发 SIGKILL 直至进程消失。 */
#define MAX_PENDING_STOP 128
static pid_t pending_stop[MAX_PENDING_STOP];
static int   pending_stop_n = 0;

static void pending_stop_add(pid_t pid)
{
	if (pid <= 0)
		return;
	for (int i = 0; i < pending_stop_n; i++)
		if (pending_stop[i] == pid)
			return;
	if (pending_stop_n < MAX_PENDING_STOP)
		pending_stop[pending_stop_n++] = pid;
}

static void pending_stop_sweep(void)
{
	for (int i = 0; i < pending_stop_n; ) {
		if (kill(pending_stop[i], 0) != 0) {          /* 已消失（含已回收僵尸） */
			pending_stop[i] = pending_stop[--pending_stop_n];
		} else {
			kill(pending_stop[i], SIGKILL);           /* 仍存活：重发，处理迟投递 */
			i++;
		}
	}
}

/* 停止一个 worker（双通道，先发后杀）：
 *  1) socketpair 停止通道：父进程写一字节并关闭写端 → worker 的 poll 立即唤醒（主通道，可靠）。
 *  2) mmap 共享标志：置位作兜底（worker 每轮 poll 前检查）。
 *  3) SIGKILL 兜底 + 重发（本环境对 fork 出的 worker 信号投递偏慢/不稳定，仅作最后手段）。 */
static void stop_worker_pid(pid_t pid, volatile int **stop_flag, int *stop_wr, const char *tag)
{
	if (stop_wr && *stop_wr >= 0) {
		ssize_t n = write(*stop_wr, "s", 1);
		log_("%s: 写停止通道 stop_wr=%d n=%zd", tag, *stop_wr, n);
		close(*stop_wr);
		*stop_wr = -1;
	} else {
		log_("%s: 停止通道不可用 stop_wr=%d", tag, stop_wr ? *stop_wr : -99);
	}
	if (stop_flag && *stop_flag) {
		*(*stop_flag) = 1;   /* 置位即可；不 munmap（同一 flag 可能被 pair 的两个会话共享，
		                        * munmap 会使另一个指针悬空 → 段错误）。页面随进程退出释放。 */
		*stop_flag = NULL;
	}
	if (pid > 0) {
		kill(pid, SIGKILL);
		pending_stop_add(pid);
	}
	log_("%s: 停止 worker pid=%d", tag, (int)pid);
}

/* vhci 槽位的 worker 停止 */
static void stop_worker(int i)
{
	stop_worker_pid(slots[i].worker, &slots[i].stop_flag, &slots[i].stop_wr, "detach/vhci");
	slots[i].worker = 0;
}

/* 转发/打洞会话的 worker 停止（回落转发路径，不占 vhci 槽位） */
static void stop_rsess(int i)
{
	char tag[40];
	snprintf(tag, sizeof tag, "rsess[%d] key=%s", i, rsess[i].key);
	stop_worker_pid(rsess[i].worker, &rsess[i].stop_flag, &rsess[i].stop_wr, tag);
	rsess[i].worker = 0;
}

/* 释放 rsess[idx] 并级联处理配对：配对是整体单元，一端退出则对端也无意义。
 * 对端若已回落转发，停其 worker；整对释放后密钥可复用（重新 JOIN 不报冲突）。 */
static void rsess_unlink(int idx)
{
	if (idx < 0 || idx >= MAX_RSESS || !rsess[idx].used)
		return;
	int pe = rsess[idx].peer;
	rsess[idx].used = 0;
	if (pe >= 0 && pe < MAX_RSESS && pe != idx && rsess[pe].used) {
		log_("rsess[%d] 对端 rsess[%d] 退出，级联释放（配对破坏）", pe, idx);
		if (rsess[pe].fallback) {
			stop_rsess(pe);
			rsess[pe].fallback = 0;
		}
		rsess[pe].used = 0;
	}
}

/* 两端并发 accept（poll 轮询，先到先接）+ 总超时：避免"先等 A 再等 B"的顺序依赖导致
 * 误超时（relay-only 下 PC2 手动 usbip attach，可能晚于 PC1 接入）。
 * 缺陷2修复：任一超时则 worker 自行退出，防进程泄漏。 */
static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* 非阻塞 push：把 buf 写向 d，写不下则缓入 pending（下轮 POLLOUT 补写）。
 * 返回 0 正常，-1 对端断开（真错误）。 */
static int relay_push(int d, const uint8_t *buf, size_t len, uint8_t *pb, size_t *pl, size_t pb_max)
{
	size_t off = 0;
	while (off < len) {
		ssize_t w = write(d, buf + off, len - off);
		if (w < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;              /* 对端缓冲满：剩余缓存，等 POLLOUT */
			log_("worker: push 写 fd=%d 错误 errno=%d", d, errno);
			return -1;
		}
		if (w == 0) {
			log_("worker: push 写 fd=%d 返回 0", d);
			return -1;
		}
		off += (size_t)w;
	}
	if (off < len) {
		size_t rem = len - off, room = pb_max - *pl;
		size_t take = rem < room ? rem : room;
		if (take) {
			memcpy(pb + *pl, buf + off, take);
			*pl += take;
		}
	}
	return 0;
}

/* 把 pending 缓冲尽量写出（目标 fd = d）。返回 0 正常，-1 对端断开。 */
static int relay_drain(int d, uint8_t *pb, size_t *pl)
{
	size_t off = 0;
	while (off < *pl) {
		ssize_t w = write(d, pb + off, *pl - off);
		if (w < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			log_("worker: drain 写 fd=%d 错误 errno=%d", d, errno);
			return -1;
		}
		if (w == 0) {
			log_("worker: drain 写 fd=%d 返回 0", d);
			return -1;
		}
		off += (size_t)w;
	}
	memmove(pb, pb + off, *pl - off);
	*pl -= off;
	return 0;
}

/* 停止通道是否有触发：父进程写字节或关闭写端 → 我们读到数据/EOF。读空缓冲区。 */
static int stop_channel_triggered(int fd)
{
	if (fd < 0)
		return 0;
	char c;
	for (;;) {
		ssize_t r = read(fd, &c, 1);
		if (r > 0)
			return 1;
		if (r == 0)
			return 1;                 /* EOF：父进程已关闭写端 */
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return 0;
		if (errno == EINTR)
			continue;
		return 1;                      /* 其他错误视为触发，退出 */
	}
}

static void relay_run(const char *s_ip, int s_port, int di, volatile int *stop_flag, int stop_fd)
{
	child_close_inherited_fds(stop_fd);   /* 保留停止通道 fd（socketpair 读端），其余全关 */
	/* 停止通道读端设为非阻塞：stop_channel_triggered 的 read 在无数据时立即 EAGAIN 返回，
	 * 否则阻塞读会卡死 worker（永远到不了 poll/accept）。 */
	fcntl(stop_fd, F_SETFL, fcntl(stop_fd, F_GETFL) | O_NONBLOCK);
	signal(SIGTERM, worker_on_term);
	/* s 端 = vhci attach 连的 127.0.0.N:vhci_port（vhci 模式），或
	 *        PC2 的 usbip attach 连的 0.0.0.0:relay_port（relay-only 转发/打洞，OP 不挂 vhci）。
	 * Di 端 = pc-agent 数据通道。OP 仅在两路字节流间做透明 relay，不解析 USB/IP 线协议。 */
	int si = tcp_listen(s_ip, s_port);
	int sd = tcp_listen("0.0.0.0", di);
	if (si < 0 || sd < 0) {
		log_("worker: listen 失败 s=%s:%d Di=%d", s_ip, s_port, di);
		_exit(1);
	}
	log_("worker[%s]: listen s=%s:%d Di=%d(pc)", relay_only ? "relay-only" : "vhci",
	     s_ip, s_port, di);

	long long t0 = now_ms();
	long long timeout_ms = relay_only ? RELAY_ONLY_ACCEPT_TIMEOUT_MS : RELAY_ACCEPT_TIMEOUT_MS;
	int a = -1, b = -1;
	while ((a < 0 || b < 0) && now_ms() - t0 <= timeout_ms) {
		if ((stop_flag && *stop_flag) || stop_channel_triggered(stop_fd)) {
			log_("worker: 停止（detach）accept 阶段，退出");
			_exit(0);
		}
		struct pollfd pf[3];
		int n = 0;
		pf[n].fd = stop_fd; pf[n].events = POLLIN; n++;   /* 停止通道（detach）优先 */
		if (a < 0) { pf[n].fd = si; pf[n].events = POLLIN; n++; }
		if (b < 0) { pf[n].fd = sd; pf[n].events = POLLIN; n++; }
		if (poll(pf, n, 500) <= 0)
			continue;
		if (pf[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			log_("worker: 停止通道事件（detach）accept 阶段，退出");
			_exit(0);
		}
		for (int i = 1; i < n; i++) {
			if (!(pf[i].revents & POLLIN))
				continue;
			int c = accept4(pf[i].fd, NULL, NULL, 0);
			if (c < 0)
				continue;
			if (pf[i].fd == si)
				a = c;
			else
				b = c;
		}
	}
	if (a < 0 || b < 0) {
		log_("worker: 等待两端连接超时 %lldms（s=%s:%d Di=%d），退出",
		     timeout_ms, s_ip, s_port, di);
		_exit(1);
	}
	log_("worker: relay fd%d(s) <-> fd%d(Di)", a, b);

	/* USB/IP 交互式小包（CBW/CSW 31/13B）：两端都禁 Nagle，否则每包 ~40ms 延迟 */
	{
		int one = 1;
		setsockopt(a, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
		setsockopt(b, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
		/* 非阻塞：worker 绝不卡在 write()，保证每 200ms 能回查停止标志（detach 无残留） */
		fcntl(a, F_SETFL, fcntl(a, F_GETFL) | O_NONBLOCK);
		fcntl(b, F_SETFL, fcntl(b, F_GETFL) | O_NONBLOCK);
	}

	/* 转发循环：poll(200ms) 短超时 + 每轮查停止（socketpair 通道在 poll 内，父进程写即唤醒；
	 * mmap 共享标志兜底）。stop_fd 完整纳入 poll 并处理（此前版本漏处理导致残留）。 */
	uint8_t buf[16384];
	uint8_t pend[3][16384];          /* 按 fd 槽位(1=a,2=b)索引的待发缓冲 */
	size_t plen[3] = { 0, 0, 0 };
	int alive = 2;
	int fds[3] = { -1, a, b };
	int peer[3] = { -1, 2, 1 };
	while (alive > 0) {
		if ((stop_flag && *stop_flag) || stop_channel_triggered(stop_fd)) {
			log_("worker: 停止（detach）relay 阶段，退出");
			_exit(0);
		}
		struct pollfd pf[3] = {
			{ .fd = stop_fd, .events = POLLIN },
			{ .fd = a, .events = POLLIN | (plen[2] ? POLLOUT : 0) },
			{ .fd = b, .events = POLLIN | (plen[1] ? POLLOUT : 0) },
		};
		poll(pf, 3, 200);
		if (pf[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			log_("worker: 停止通道事件（detach）relay 阶段，退出");
			_exit(0);
		}
		for (int i = 1; i <= 2 && alive > 0; i++) {
			int d = fds[i], dp = peer[i];
			if ((pf[i].revents & POLLOUT) && plen[dp] > 0) {
				if (relay_drain(d, pend[dp], &plen[dp]) < 0) {
					alive--;
					shutdown(d, SHUT_RDWR);
					continue;
				}
			}
			if (!(pf[i].revents & POLLIN))
				continue;
			ssize_t r = read(d, buf, sizeof buf);
			if (r < 0) {
				if (errno == EAGAIN || errno == EWOULDBLOCK)
					continue;           /* 非阻塞无数据：正常跳过 */
				alive--;                /* 真错误 */
				shutdown(d, SHUT_RDWR);
				continue;
			}
			if (r == 0) {                       /* EOF：该路关闭 */
				alive--;
				shutdown(d, SHUT_RDWR);
				continue;
			}
			if (relay_push(fds[dp], buf, (size_t)r, pend[dp], &plen[dp], sizeof pend[0]) < 0) {
				alive--;
				shutdown(d, SHUT_RDWR);
			}
		}
	}
	log_("worker: relay ended (s=%s:%d Di=%d)", s_ip, s_port, di);
	_exit(0);
}

static pid_t spawn_worker(const char *s_ip, int s_port, int di,
                          volatile int **stop_flag, int *stop_wr)
{
	/* 停止机制（双通道）：
	 *  1) socketpair（主通道）：父进程写一字节或关闭写端 → worker 的 poll 立刻被唤醒，
	 *     stop_fd 完整纳入 poll 并处理，worker 立即退出。实测可靠（socket 事件必唤醒 poll）。
	 *  2) mmap MAP_SHARED 标志（兜底）：fork 后父子共享同一物理页，父进程置位即可见。
	 * 不依赖信号（本环境 fork 出的 worker 对 SIGKILL 投递也不稳定，仅作最后兜底）。 */
	volatile int *flag = mmap(NULL, sizeof(int), PROT_READ | PROT_WRITE,
	                           MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (flag == MAP_FAILED)
		return -1;
	*flag = 0;
	int sp[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp) < 0) {
		munmap((void *)(uintptr_t)flag, sizeof(int));
		return -1;
	}
	pid_t p = fork();
	if (p < 0) {
		close(sp[0]);
		close(sp[1]);
		munmap((void *)(uintptr_t)flag, sizeof(int));
		return -1;
	}
	if (p == 0) {
		close(sp[1]);               /* 子进程不持有写端 */
		relay_run(s_ip, s_port, di, flag, sp[0]);
		_exit(0);                  /* 不应到达 */
	}
	close(sp[0]);
	*stop_flag = flag;
	if (stop_wr)
		*stop_wr = sp[1];
	return p;
}

/* ---------- 转发/打洞信令核心（relay-only，不占 vhci 槽位） ----------
 * 模型：两端异步上线（不并发）。先上线的端 JOIN_REQ 登记 + 心跳保活；
 * 对端上线且密钥匹配（同 key、角色相反）→ 立即配对 → 下发对端地址打洞；
 * 打洞失败/超时 → 回落 OP 转发。不同密钥的多对会话互不干扰（密钥唯一配对）。 */

static int rsess_alloc(void)
{
	for (int i = 0; i < MAX_RSESS; i++)
		if (!rsess[i].used)
			return i;
	return -1;
}

static int rsess_by_fd(int fd)
{
	for (int i = 0; i < MAX_RSESS; i++)
		if (rsess[i].used && rsess[i].fd == fd)
			return i;
	return -1;
}

/* 找同 key、角色相反、尚未配对的登记端（多客户端靠密钥区分，避免错配） */
static int rsess_find_peer(int role, const char *key)
{
	for (int i = 0; i < MAX_RSESS; i++)
		if (rsess[i].used && !rsess[i].paired && rsess[i].role != role &&
		    !strcmp(rsess[i].key, key))
			return i;
	return -1;
}

/* 下发对端地址给本端，促其尝试 P2P 打洞 */
static void relay_hole_punch(int me)
{
	int pe = rsess[me].peer;
	if (pe < 0)
		return;
	uint8_t pl[128];
	uint8_t *w = pl;
	w += p_str(w, rsess[pe].ip);
	p_u16(w, (uint16_t)rsess[pe].hole_port);
	w += 2;
	p_u16(w, (uint16_t)rsess[me].hole_port);
	w += 2;
	frame_write(rsess[me].fd, MSG_HOLE_PUNCH, pl, (uint32_t)(w - pl));
	log_("HOLE_PUNCH -> rsess[%d] 对端 %s:%d 本端打洞端口 %d",
	     me, rsess[pe].ip, rsess[pe].hole_port, rsess[me].hole_port);
}

/* 配对：标记双方，回 JOIN_ACK{PAIRED}，互发对端地址开始打洞 */
static void relay_pair(int s, int p)
{
	rsess[s].paired = 1; rsess[s].peer = p; rsess[s].hole_t0 = now_ms(); rsess[s].hole_ok = 0;
	rsess[p].paired = 1; rsess[p].peer = s; rsess[p].hole_t0 = now_ms(); rsess[p].hole_ok = 0;
	log_("配对成功: key=%s server[%d] <-> client[%d]，开始打洞", rsess[s].key, s, p);
	for (int k = 0; k < 2; k++) {
		int me = k ? s : p;
		uint8_t r[5];
		r[0] = JOIN_PAIRED;
		p_u16(r + 1, 0);
		p_u16(r + 3, 0);
		frame_write(rsess[me].fd, MSG_JOIN_ACK, r, 5);
	}
	relay_hole_punch(s);
	relay_hole_punch(p);
}

/* 回落：打洞失败/超时，两端回连 OP 透明转发（复用 relay_run 转发内核） */
static void relay_fallback(int s)
{
	int p = rsess[s].peer;
	if (p < 0 || rsess[s].fallback)
		return;
	int di = next_di++;
	int rp = next_relay_port++;
	volatile int *sf = NULL;
	int sw = -1;
	pid_t w = spawn_worker("0.0.0.0", rp, di, &sf, &sw);
	if (w < 0) {
		log_("回落转发 fork 失败 key=%s", rsess[s].key);
		return;
	}
	rsess[s].fallback = rsess[p].fallback = 1;
	rsess[s].di = rsess[p].di = di;
	rsess[s].relay_port = rsess[p].relay_port = rp;
	rsess[s].worker = rsess[p].worker = w;
	rsess[s].stop_flag = rsess[p].stop_flag = sf;
	rsess[s].stop_wr = rsess[p].stop_wr = sw;
	log_("回落 OP 转发: key=%s di=%d rp=%d worker=%d", rsess[s].key, di, rp, (int)w);
	for (int k = 0; k < 2; k++) {
		int me = k ? s : p;
		uint8_t r[5];
		r[0] = JOIN_FALLBACK;
		p_u16(r + 1, (uint16_t)rp);
		p_u16(r + 3, (uint16_t)di);
		frame_write(rsess[me].fd, MSG_JOIN_ACK, r, 5);
	}
}

/* JOIN_REQ：登记 + 记录源地址/密钥/打洞端口；有同 key 对端则立即配对 */
static void on_join_req(int fd, const uint8_t *p, uint32_t plen)
{
	if (!relay_only) {
		uint8_t e[64];
		uint8_t *z = e;
		z += p_str(z, "relay-only-required");
		frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
		return;
	}
	const uint8_t *q = p;
	uint16_t role = 0;
	if ((size_t)(q - p) + 2 <= plen) { role = g_u16(q); q += 2; }
	char key[64] = "";
	if ((size_t)(q - p) < plen) q += s_str(q, key, sizeof key);
	char devinfo[64] = "";
	if ((size_t)(q - p) < plen) q += s_str(q, devinfo, sizeof devinfo);
	uint16_t hole_port = 0;
	if ((size_t)(q - p) + 2 <= plen) hole_port = g_u16(q);
	/* 记录 OP 观察到的源地址（打洞时下发对端） */
	char ip[64] = "?";
	int port = 0;
	struct sockaddr_in sa;
	socklen_t sl = sizeof sa;
	if (getpeername(fd, (struct sockaddr *)&sa, &sl) == 0) {
		inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof ip);
		port = ntohs(sa.sin_port);
	}
	int idx = rsess_alloc();
	if (idx < 0) {
		log_("JOIN_REQ 无空闲 rsess（>%d）", MAX_RSESS);
		uint8_t e[64];
		uint8_t *z = e;
		z += p_str(z, "no-rsess");
		frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
		return;
	}
	/* 密钥冲突检测：同一密钥只能有一对（一 server + 一 client）。
	 * 同角色同密钥重复登记 → key-conflict（客户端换 key 重选）；
	 * 密钥已配对完整 → key-in-use（第三端不可再用）。 */
	for (int i = 0; i < MAX_RSESS; i++) {
		if (!rsess[i].used || strcmp(rsess[i].key, key))
			continue;
		if (rsess[i].role == role) {
			log_("JOIN_REQ fd=%d key=%s 同角色冲突（role=%d 已登记 rsess[%d]）",
			     fd, key, role, i);
			uint8_t e[64]; uint8_t *z = e;
			z += p_str(z, rsess[i].paired ? "key-in-use" : "key-conflict");
			frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
			return;
		}
		if (rsess[i].paired) {
			log_("JOIN_REQ fd=%d key=%s 已被配对占用（rsess[%d]）", fd, key, i);
			uint8_t e[64]; uint8_t *z = e;
			z += p_str(z, "key-in-use");
			frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
			return;
		}
	}
	rsess[idx].used = 1; rsess[idx].fd = fd; rsess[idx].role = role;
	snprintf(rsess[idx].key, sizeof rsess[idx].key, "%s", key);
	snprintf(rsess[idx].devinfo, sizeof rsess[idx].devinfo, "%s", devinfo);
	snprintf(rsess[idx].ip, sizeof rsess[idx].ip, "%s", ip);
	rsess[idx].port = port;
	rsess[idx].hole_port = hole_port;
	rsess[idx].last_hb = now_ms();
	rsess[idx].paired = 0; rsess[idx].peer = -1;
	rsess[idx].hole_t0 = 0; rsess[idx].hole_ok = 0; rsess[idx].fallback = 0;
	rsess[idx].di = 0; rsess[idx].relay_port = 0;
	rsess[idx].worker = 0; rsess[idx].stop_flag = NULL; rsess[idx].stop_wr = -1;
	log_("JOIN_REQ fd=%d role=%s key=%s dev=%s src=%s:%d hole_port=%d -> rsess[%d]",
	     fd, role == RELAY_ROLE_SERVER ? "server" : "client", key, devinfo,
	     ip, port, hole_port, idx);
	int pe = rsess_find_peer(role, key);
	if (pe < 0) {
		uint8_t r[5];
		r[0] = JOIN_WAITING;
		p_u16(r + 1, 0);
		p_u16(r + 3, 0);
		frame_write(fd, MSG_JOIN_ACK, r, 5);
		log_("JOIN_ACK -> rsess[%d] WAITING（等待对端上线，心跳保活）", idx);
	} else {
		relay_pair(idx, pe);
	}
}

/* HOLE_RESULT：ok=1 打洞成功（双方都成功则取消回落）；ok=0 立即回落 OP 转发 */
static void on_hole_result(int fd, const uint8_t *p, uint32_t plen)
{
	int idx = rsess_by_fd(fd);
	if (idx < 0 || plen < 1)
		return;
	uint8_t ok = p[0];
	rsess[idx].hole_ok = ok ? 1 : 0;
	log_("HOLE_RESULT fd=%d rsess[%d] ok=%d key=%s", fd, idx, ok, rsess[idx].key);
	int pe = rsess[idx].peer;
	if (pe < 0)
		return;
	if (ok) {
		if (rsess[pe].hole_ok)
			log_("打洞成功（P2P 直连），OP 取消回落，key=%s", rsess[idx].key);
	} else {
		relay_fallback(idx);
	}
}

/* 主循环周期任务：打洞超时回落 + 心跳超时移除登记 */
static void rsess_tick(void)
{
	long long now = now_ms();
	for (int i = 0; i < MAX_RSESS; i++) {
		if (!rsess[i].used)
			continue;
		/* 心跳超时：登记端失联，移除（若已回落转发则停 worker；对端配对级联清理） */
		if (now - rsess[i].last_hb > RSESS_HB_TIMEOUT_MS) {
			log_("rsess[%d] key=%s 心跳超时，移除登记", i, rsess[i].key);
			stop_rsess(i);
			rsess_unlink(i);
			continue;
		}
		/* 打洞失败回落改由客户端驱动：客户端经心跳 PING{mode=FALLBACK} 主动请求，
		 * 或回 HOLE_RESULT{ok=0}。OP 不再用定时器自动回落。 */
	}
}

/* ---------- attach 子进程：跑 usbip attach，完成后回连主进程上报 ---------- */
static pid_t spawn_attach(const char *busid, const char *ii_ip)
{
	pid_t p = fork();
	if (p < 0)
		return -1;
	if (p != 0)
		return p;

	child_close_inherited_fds(-1);   /* spawn_attach 子进程不需要停止管道 */
	/* system() 的 waitpid 需要 SIGCHLD 非 SIG_IGN，否则返回 -1（ECHILD）误报 */
	signal(SIGCHLD, SIG_DFL);

	/* 等 worker 起来再 attach（usbip 固定连 3240，靠 loopback IP 区分） */
	usleep(200 * 1000);
	char cmd[192];
	snprintf(cmd, sizeof cmd, "usbip attach -r %s -b %s", ii_ip, busid);
	log_("attach: %s", cmd);
	int rc = system(cmd);
	int ok = (rc == 0);
	log_("attach: busid=%s rc=%d", busid, rc);

	/* 内部通知：HELLO{pc_id="op"} → ATTACH_DONE{busid,ok,err} */
	int fd = tcp_connect("127.0.0.1", ctrl_port);
	if (fd >= 0) {
		uint8_t pl[8];
		p_str(pl, "op");
		p_u16(pl + 1 + 2, 1);
		frame_write(fd, MSG_HELLO, pl, 3);
		uint8_t t, rp[64];
		uint32_t rl;
		frame_read(fd, &t, rp, sizeof rp, &rl);

		uint8_t dp[96];
		uint8_t *w = dp;
		w += p_str(w, busid);
		*w++ = ok ? 1 : 0;
		w += p_str(w, ok ? "ok" : "attach-failed");
		frame_write(fd, MSG_ATTACH_DONE, dp, (uint32_t)(w - dp));
		close(fd);
	}
	_exit(0);
}

/* ---------- 已用槽位 / OP 设备扫描 ---------- */
/* 从 vhci status 找"已连接但尚未被任何 slot 记录"的真实端口号。
 * attach 完成后调用，把内核分配的 vhci port 记入 slot（供后续精确 detach）。 */
static int vhci_new_used_port(void)
{
	FILE *f = fopen("/sys/devices/platform/vhci_hcd.0/status", "r");
	if (!f)
		return -1;
	char line[256];
	int found = -1;
	while (fgets(line, sizeof line, f)) {
		char hub[8], lbusid[40];
		int p, sta, spd;
		unsigned devid, sockfd;
		if (sscanf(line, "%7s %04x %03x %03x %08x %06x %39s",
		           hub, &p, &sta, &spd, &devid, &sockfd, lbusid) != 7)
			continue;
		if (sta == 0)
			continue;   /* 004 = VDEV_ST_NULL 空闲 */
		int recorded = 0;
		for (int i = 0; i < max_slots; i++)
			if (slots[i].used && slots[i].vhci_port == p) {
				recorded = 1;
				break;
			}
		if (!recorded) { found = p; break; }
	}
	fclose(f);
	return found;
}

/* 按 busid 在 vhci status 表中反查 vhci 端口号（usbip detach 只认 -p）。
 * status 行格式：hs/ss  PORT  STA  SPD  DEVID  SOCKFD  LOCAL_BUSID
 * LOCAL_BUSID 即 attach 后内核分配的 "1-X"，对应 PC 传来的 busid。 */
static int vhci_port_of_busid(const char *busid)
{
	FILE *f = fopen("/sys/devices/platform/vhci_hcd.0/status", "r");
	if (!f)
		return -1;
	char line[256];
	int port = -1;
	while (fgets(line, sizeof line, f)) {
		char hub[8], lbusid[40];
		int p, sta, spd;
		unsigned devid, sockfd;
		if (sscanf(line, "%7s %04x %03x %03x %08x %06x %39s",
		           hub, &p, &sta, &spd, &devid, &sockfd, lbusid) != 7)
			continue;
		if (sta == 0 || strcmp(lbusid, busid))
			continue;
		port = p;
		break;
	}
	fclose(f);
	return port;
}

/* 按密钥断开打洞会话：整对（server+client 同 key）回收，停回落 worker。
 * 打洞会话无 busid，LuCI 断开按钮经 detach 文件带 key:<key> 前缀触发。 */
static int rsess_detach_by_key(const char *key)
{
	if (!key || !key[0])
		return -1;
	int n = 0;
	for (int i = 0; i < MAX_RSESS; i++)
		if (rsess[i].used && !strcmp(rsess[i].key, key)) {
			log_("detach(punch): key=%s 停止 rsess[%d]", key, i);
			stop_rsess(i);
			rsess_unlink(i);
			n++;
		}
	return n ? 0 : -1;
}

/* 主动断开一个设备：从 vhci 卸载并释放 slot。返回 0=成功。 */
static int detach_busid(const char *busid)
{
	/* relay-only：无 vhci 可 detach，终止对应 worker 并释放 slot（复用 relay 端口）。 */
	if (relay_only) {
		int found = 0;
		for (int i = 0; i < max_slots; i++) {
			if (slots[i].used && !strcmp(slots[i].busid, busid)) {
				stop_worker(i);
				slots[i].used = 0;
				found = 1;
				log_("detach(relay-only): busid=%s 已终止 worker 并释放 slot=%d", busid, i);
			}
		}
		return found ? 0 : -1;
	}
	int port = -1;
	/* 优先用 attach 完成后记录的真实 vhci 端口 */
	for (int i = 0; i < max_slots; i++)
		if (slots[i].used && !strcmp(slots[i].busid, busid) && slots[i].vhci_port >= 0)
			port = slots[i].vhci_port;
	if (port < 0)
		port = vhci_port_of_busid(busid);
	if (port < 0) {
		/* 兜底：遍历 status 中所有已用端口（本地 busid 与 PC busid 不同，无法匹配时） */
		FILE *f = fopen("/sys/devices/platform/vhci_hcd.0/status", "r");
		if (f) {
			char line[256];
			while (fgets(line, sizeof line, f)) {
				char hub[8], lb[40]; int p, sta, spd; unsigned d, s;
				if (sscanf(line, "%7s %04x %03x %03x %08x %06x %39s",
				           hub, &p, &sta, &spd, &d, &s, lb) == 7 && sta != 0) {
					port = p;
					break;
				}
			}
			fclose(f);
		}
	}
	if (port < 0) {
		log_("detach: busid=%s 未找到对应 vhci 端口", busid);
		return -1;
	}
	char cmd[128];
	snprintf(cmd, sizeof cmd, "usbip detach -p %d", port);
	/* SIGCHLD=SIG_IGN 会让 system() 返回 -1(ECHILD)，即使命令成功；临时恢复 */
	void (*oldchld)(int) = signal(SIGCHLD, SIG_DFL);
	int st = system(cmd);
	signal(SIGCHLD, oldchld);
	int rc = (st < 0) ? -1 : WEXITSTATUS(st);
	log_("detach: busid=%s port=%d rc=%d", busid, port, rc);
	/* 释放 slot（无论 detach 成败，避免槽位泄漏）。
	 * busid 可能是 vhci local_busid(1-1) 或 PC 侧 busid(1-6)，故也按 vhci_port 匹配。 */
	for (int i = 0; i < max_slots; i++)
		if (slots[i].used && (!strcmp(slots[i].busid, busid) ||
		                      (port >= 0 && slots[i].vhci_port == port)))
			slots[i].used = 0;
	return rc == 0 ? 0 : -1;
}

static int used_slots(void)
{
	int n = 0;
	for (int i = 0; i < max_slots; i++)
		if (slots[i].used)
			n++;
	return n;
}

/* 读 sysfs 小文件到 buf（去尾部空白），失败返回 -1 */
static int read_sysfs_small(const char *path, char *buf, size_t len)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	if (!fgets(buf, (int)len, f)) { fclose(f); return -1; }
	fclose(f);
	size_t n = strlen(buf);
	while (n && (buf[n-1] == '\n' || buf[n-1] == '\r' || buf[n-1] == ' '))
		buf[--n] = 0;
	return 0;
}

/* 写运行时状态文件（LuCI 读取显示剩余槽位/已连接设备）。
 * 额外输出 dev_<busid>=<厂商> <产品> <vid>:<pid>，供 LuCI 显示友好设备名。 */
static void write_status(void)
{
	FILE *f = fopen("/tmp/op-server.status", "w");
	if (!f)
		return;
	fprintf(f, "remaining_slots=%d\nmax_slots=%d\nactive=%d\nmode=%s\n",
	        max_slots - used_slots(), max_slots, used_slots(),
	        relay_only ? "relay-only" : "vhci");

	/* relay-only：无 vhci status，列出活跃转发会话（供 LuCI 显示两端端口） */
	if (relay_only) {
		for (int i = 0; i < max_slots; i++)
			if (slots[i].used)
				fprintf(f, "relay_%s=Di:%d pc2:%d pid:%d\n",
				        slots[i].busid, slots[i].di,
				        slots[i].relay_port, (int)slots[i].worker);
		/* 打洞会话（rsess，密钥配对）：LuCI 显示配对状态/对端/端口。
		 * 同一密钥的 server+client 各一行（idx 区分）；断开按 key 整对回收。 */
		for (int i = 0; i < MAX_RSESS; i++) {
			if (!rsess[i].used)
				continue;
			const char *st = "waiting";
			if (rsess[i].fallback)
				st = "fallback";
			else if (rsess[i].paired)
				st = rsess[i].hole_ok ? "p2p" : "punching";
			const char *peer = "-";
			if (rsess[i].peer >= 0 && rsess[i].peer < MAX_RSESS &&
			    rsess[rsess[i].peer].used)
				peer = rsess[rsess[i].peer].ip;
			fprintf(f, "punch_%d=key:%s role:%s state:%s peer:%s di:%d rp:%d pid:%d\n",
			        i, rsess[i].key,
			        rsess[i].role == RELAY_ROLE_SERVER ? "server" : "client",
			        st, peer, rsess[i].di, rsess[i].relay_port,
			        (int)rsess[i].worker);
		}
		fclose(f);
		return;
	}

	/* vhci 已连接设备的友好名（遍历 sysfs USB 设备，仅 vhci 总线） */
	FILE *d = fopen("/sys/devices/platform/vhci_hcd.0/status", "r");
	if (d) {
		char line[256];
		while (fgets(line, sizeof line, d)) {
			char hub[8], lbusid[40]; int p, sta, spd; unsigned devid, sockfd;
			if (sscanf(line, "%7s %04x %03x %03x %08x %06x %39s",
			           hub, &p, &sta, &spd, &devid, &sockfd, lbusid) != 7)
				continue;
			if (!sta || sta == 4 || !strcmp(lbusid, "0-0"))
				continue;
			char path[160], vendor[64] = "", product[64] = "", vid[16] = "", pid[16] = "";
			snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/manufacturer", lbusid);
			read_sysfs_small(path, vendor, sizeof vendor);
			snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/product", lbusid);
			read_sysfs_small(path, product, sizeof product);
			snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/idVendor", lbusid);
			read_sysfs_small(path, vid, sizeof vid);
			snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/idProduct", lbusid);
			read_sysfs_small(path, pid, sizeof pid);
			fprintf(f, "dev_%s=%s %s %s:%s\n", lbusid,
			        vendor[0] ? vendor : "USB", product[0] ? product : "Device", vid, pid);
		}
		fclose(d);
	}
	fclose(f);
}

/* 判断设备是否位于 vhci（虚拟）总线上：root hub product 含 "Virtual Host Controller"。
 * 方向B 只应列出 OP 真实可重定向设备，vhci 内部设备（PC 已重定向过来）不可再导出。 */
static int on_vhci_bus(const char *busnum)
{
	char path[256], prod[64] = "";
	snprintf(path, sizeof path, "/sys/bus/usb/devices/usb%s/product", busnum);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	if (fgets(prod, sizeof prod, f))
		prod[strcspn(prod, "\n")] = 0;
	fclose(f);
	return strstr(prod, "Virtual Host Controller") != NULL;
}

/* 方向B：扫描 OP 本机 USB 设备（/sys/bus/usb/devices/），回 MSG_DEVLIST_REP
 * payload: [u8 count][count × {str busid, u16 vid, u16 pid, str name}]
 * 仅列真实设备：跳过 root hub 伪设备(usb1/usb2)与 vhci 总线上的虚拟设备 */
static int srv_devlist(int fd)
{
	uint8_t buf[MAX_PAYLOAD];
	uint8_t *w = buf + 1;          /* buf[0] 预留 count */
	int n = 0;
	const int MAXDEV = 16;

	DIR *d = opendir("/sys/bus/usb/devices");
	if (d) {
		struct dirent *e;
		while ((e = readdir(d)) != NULL && n < MAXDEV) {
			if (e->d_name[0] == '.' || strchr(e->d_name, ':'))
				continue;             /* 跳过点号项与接口目录(1-1:1.0) */
			if (!strchr(e->d_name, '-'))
				continue;             /* 跳过 root hub 伪设备（usb1/usb2） */
			char path[256];
			unsigned vid = 0, pid = 0;
			char busnum[16] = "";
			snprintf(path, sizeof path,
			         "/sys/bus/usb/devices/%s/busnum", e->d_name);
			FILE *f = fopen(path, "r");
			if (f) { fscanf(f, "%15s", busnum); fclose(f); }
			if (busnum[0] && on_vhci_bus(busnum))
				continue;             /* 跳过 vhci 虚拟设备（PC 已重定向来） */
			snprintf(path, sizeof path,
			         "/sys/bus/usb/devices/%s/idVendor", e->d_name);
			f = fopen(path, "r");
			if (!f)
				continue;             /* 非设备项 */
			if (fscanf(f, "%x", &vid) != 1) { fclose(f); continue; }
			fclose(f);
			snprintf(path, sizeof path,
			         "/sys/bus/usb/devices/%s/idProduct", e->d_name);
			if ((f = fopen(path, "r"))) { fscanf(f, "%x", &pid); fclose(f); }
			char name[40] = "";
			snprintf(path, sizeof path,
			         "/sys/bus/usb/devices/%s/product", e->d_name);
			if ((f = fopen(path, "r"))) {
				fgets(name, sizeof name, f);
				fclose(f);
				name[strcspn(name, "\n")] = 0;
			}
			w += p_str(w, e->d_name);
			p_u16(w, (uint16_t)vid);  w += 2;
			p_u16(w, (uint16_t)pid);   w += 2;
			w += p_str(w, name);
			n++;
		}
		closedir(d);
	}
	buf[0] = (uint8_t)n;
	log_("DEVLIST_REQ fd=%d -> %d 台 OP 真实设备", fd, n);
	return frame_write(fd, MSG_DEVLIST_REP, buf, (uint32_t)(w - buf));
}

/* 方向B（链式正向，relay-only）：列出已注册/已注入的转发设备（PC1 注入，OP 可导出给 PC2）。
 * 这些设备的 di/relay_port 已由 relay-only ATTACH_REQ 分配，worker 已在 di↔relay_port 间 relay。
 * payload 与 srv_devlist 相同：[u8 count][count×{str busid, u16 vid, u16 pid, str name}] */
static int srv_devlist_relay(int fd)
{
	uint8_t buf[MAX_PAYLOAD];
	uint8_t *w = buf + 1;
	int n = 0;
	const int MAXDEV = 16;
	for (int i = 0; i < max_slots && n < MAXDEV; i++) {
		if (!slots[i].used)
			continue;
		w += p_str(w, slots[i].busid);
		p_u16(w, slots[i].vid); w += 2;
		p_u16(w, slots[i].pid);  w += 2;
		w += p_str(w, "chain-forward");
		n++;
	}
	buf[0] = (uint8_t)n;
	log_("DEVLIST_REQ fd=%d relay-only -> %d 台已注入转发设备", fd, n);
	return frame_write(fd, MSG_DEVLIST_REP, buf, (uint32_t)(w - buf));
}

/* ---------- 消息处理 ---------- */
static void handle(int fd, uint8_t type, const uint8_t *p, uint32_t plen)
{
	switch (type) {
	case MSG_HELLO: {
		char pcid[64];
		const uint8_t *q = p;
		q += s_str(q, pcid, sizeof pcid);
		q += 2;                      /* 跳过 u16 version */
		char token[128] = "";
		if ((size_t)(q - p) < plen)
			s_str(q, token, sizeof token);
		uint8_t dir = DIR_PC_TO_OP;
		if ((size_t)(q - p) < plen)
			dir = *q++;
		fd_dir[fd & 0xFFF] = dir;
		log_("HELLO pc_id=%s fd=%d direction=%s", pcid, fd,
		    dir == DIR_OP_TO_PC ? "OP_TO_PC(正向)" : "PC_TO_OP(反向)");
		/* PSK token 认证：auth_token 非空则校验（内部 attach 上报 pc_id="op" 跳过） */
		if (auth_token[0] && strcmp(pcid, "op") != 0) {
			if (strcmp(token, auth_token) != 0) {
				log_("HELLO 认证失败 pc_id=%s（token 不匹配）", pcid);
				uint8_t e[64];
				uint8_t *z = e;
				z += p_str(z, "auth-failed");
				frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
				close(fd);
				break;
			}
			log_("HELLO 认证通过 pc_id=%s", pcid);
		}
		/* 握手即告知运行模式：relay-only 时 PC 据此后置流程（无 ATTACH_DONE），
		 * 并打印 PC2 接入端口提示，不等待挂载结果。 */
		uint8_t ack_mode = (uint8_t)(relay_only ? OP_SERVER_RELAY : OP_SERVER_VHCI);
		log_("HELLO_ACK fd=%d mode=%s", fd,
		    relay_only ? "relay-only(转发/打洞)" : "vhci(反向重定向)");
		frame_write(fd, MSG_HELLO_ACK, &ack_mode, 1);
		break;
	}
	case MSG_REG: {
		char busid[40], serial[64];
		const uint8_t *q = p;
		q += s_str(q, busid, sizeof busid);
		uint16_t vid = g_u16(q); q += 2;
		uint16_t pvn = g_u16(q); q += 2;
		q += s_str(q, serial, sizeof serial);
		uint8_t cls = q[0];
		/* 缺陷1修复：busid 已注册则拒绝（同一物理设备只能一个客户端独占） */
		int dup = 0;
		for (int i = 0; i < max_slots; i++)
			if (slots[i].used && !strcmp(slots[i].busid, busid)) {
				log_("REG fd=%d busid=%s 已注册 slot=%d，拒绝重复注册",
				    fd, busid, i);
				dup = 1;
				break;
			}
		if (dup) {
			uint8_t e[64];
			uint8_t *z = e;
			z += p_str(z, "busid-already-registered");
			frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
			close(fd);
			break;
		}
		uint8_t sid = next_port_id++;
		for (int i = 0; i < max_slots; i++) {
			if (!slots[i].used) {
				slots[i].used = 1;
				slots[i].vhci_port = -1;
				slots[i].stop_flag = NULL;
				slots[i].stop_wr = -1;
				slots[i].pc_fd = fd;
				slots[i].port = sid;
				slots[i].vid = vid;
				slots[i].pid = pvn;
				strncpy(slots[i].busid, busid, sizeof slots[i].busid - 1);
				break;
			}
		}
		log_("REG fd=%d busid=%s vid=%04x pid=%04x serial=%s class=%d -> slot=%d",
		    fd, busid, vid, pvn, serial, cls, sid);
		uint8_t rep[1] = { sid };
		frame_write(fd, MSG_SLOT_ACK, rep, 1);
		write_status();          /* 立即刷新：status 的 relay_* pid 只由 ATTACH 后写入，REG 后先落地槽位状态 */
		break;
	}
	case MSG_ATTACH_REQ: {
		char busid[40];
		s_str(p, busid, sizeof busid);
		int di = next_di++;
		/* relay-only（转发/打洞）：OP 不挂 vhci，worker 在 0.0.0.0:relay_port（PC2 usbip attach 连）
		 * 与 0.0.0.0:di（PC1 pc-agent 连）之间透明 relay。ATTACH_ACK 的 Ii_n 字段复用为
		 * relay 端口（PC2 用 `usbip attach -r <OP_IP> -p <relay_port>` 接入）。 */
		if (relay_only) {
			int rp = next_relay_port++;
			log_("ATTACH_REQ fd=%d busid=%s -> relay 0.0.0.0:%d <-> Di=%d(pc) [relay-only]",
			     fd, busid, rp, di);
			volatile int *sf = NULL;
			int sw = -1;
			pid_t w = spawn_worker("0.0.0.0", rp, di, &sf, &sw);
			if (w < 0) {
				uint8_t e[64];
				uint8_t *z = e;
				z += p_str(z, "worker-fork-failed");
				frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
				break;
			}
			uint8_t rep[4];
			p_u16(rep, di);
			p_u16(rep + 2, (uint16_t)rp);
			frame_write(fd, MSG_ATTACH_ACK, rep, 4);
			for (int i = 0; i < max_slots; i++)
				if (slots[i].used && !strcmp(slots[i].busid, busid)) {
					slots[i].di = di;
					slots[i].relay_port = rp;
					slots[i].worker = w;
					slots[i].stop_flag = sf;
					slots[i].stop_wr = sw;
				}
			write_status();          /* 立即刷新：LuCI/测试可立刻读到本会话 worker pid（消除 5s 陈旧窗口） */
			log_("PC2 接入命令: usbip attach -r <OP_IP> -p %d -b <busid>", rp);
			break;
		}
		int ii_n = next_ii_n++;
		char ii_ip[16];
		snprintf(ii_ip, sizeof ii_ip, "127.0.0.%d", ii_n);
		log_("ATTACH_REQ fd=%d busid=%s -> Ii=%s:%d Di=%d", fd, busid, ii_ip, vhci_port, di);
		volatile int *sf = NULL;
		int sw = -1;
		pid_t w = spawn_worker(ii_ip, vhci_port, di, &sf, &sw);
		if (w < 0) {
			uint8_t e[64];
			uint8_t *z = e;
			z += p_str(z, "worker-fork-failed");
			frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
			break;
		}
		uint8_t rep[4];
		p_u16(rep, di);
		p_u16(rep + 2, ii_n);
		frame_write(fd, MSG_ATTACH_ACK, rep, 4);
		for (int i = 0; i < max_slots; i++)
			if (slots[i].used && !strcmp(slots[i].busid, busid)) {
				slots[i].ii = ii_n, slots[i].di = di;
				slots[i].worker = w;
				slots[i].stop_flag = sf;
				slots[i].stop_wr = sw;
			}
		spawn_attach(busid, ii_ip);
		break;
	}
	case MSG_ATTACH_DONE: {
		/* 内部上报（来自 spawn_attach 子进程，pc_id="op"）：解析后转给对应 PC */
		char busid[40];
		const uint8_t *q = p;
		q += s_str(q, busid, sizeof busid);
		uint8_t ok = *q++;
		char err[64];
		q += s_str(q, err, sizeof err);
		int pfd = -1;
		for (int i = 0; i < max_slots; i++) {
			if (slots[i].used && !strcmp(slots[i].busid, busid)) {
				pfd = slots[i].pc_fd;
				if (ok && slots[i].vhci_port < 0) {
					slots[i].vhci_port = vhci_new_used_port();
					if (slots[i].vhci_port >= 0)
						log_("ATTACH_DONE: 记录 busid=%s 真实 vhci port=%d",
						     busid, slots[i].vhci_port);
				}
			}
		}
		log_("ATTACH_DONE busid=%s ok=%d err=%s -> pc fd=%d", busid, ok, err, pfd);
		if (pfd < 0)
			break;
		/* 重建标准 payload：{ok:u8, devpath:str, err:str} */
		uint8_t dp[96];
		uint8_t *w = dp;
		*w++ = ok;
		w += p_str(w, "");
		w += p_str(w, err);
		frame_write(pfd, MSG_ATTACH_DONE, dp, (uint32_t)(w - dp));
		break;
	}
	case MSG_DETACH_REQ: {
		char busid[40];
		s_str(p, busid, sizeof busid);
		log_("DETACH_REQ fd=%d busid=%s", fd, busid);
		int rc = detach_busid(busid);
		uint8_t dp[96];
		uint8_t *w = dp;
		*w++ = (rc == 0) ? 1 : 0;
		w += p_str(w, "");
		w += p_str(w, (rc == 0) ? "detached" : "detach-failed");
		frame_write(fd, MSG_ATTACH_DONE, dp, (uint32_t)(w - dp));
		break;
	}
	case MSG_UNREG: {
		char busid[40];
		s_str(p, busid, sizeof busid);
		log_("UNREG busid=%s", busid);
		for (int i = 0; i < max_slots; i++)
			if (slots[i].used && !strcmp(slots[i].busid, busid))
				slots[i].used = 0;
		break;
	}
	case MSG_DEVLIST_REQ:
		/* 方向B：PC 请求 OP 列出可重定向设备。
		 * relay-only（链式正向）：列已注入的转发设备（PC1 已注册）；否则扫 OP 本机 USB。 */
		if (relay_only)
			srv_devlist_relay(fd);
		else
			srv_devlist(fd);
		break;
	case MSG_JOIN_REQ:
		/* 转发/打洞：登记 + 密钥配对（异步上线，心跳保活，对端上线即配对） */
		on_join_req(fd, p, plen);
		break;
	case MSG_HOLE_RESULT:
		on_hole_result(fd, p, plen);
		break;
	case MSG_SELECT_REQ: {
		/* 方向B：PC 选择 OP 设备重定向到 PC（控制层：分配 slot/Di/Ii） */
		char busid[40];
		s_str(p, busid, sizeof busid);
		if (relay_only) {
			/* 链式正向：设备已由 PC1（注入方）经 relay-only ATTACH_REQ 注册，
			 * worker 已在 di↔relay_port 间 relay。此处 SELECT 只把该设备的
			 * di/relay_port 回给 PC2（消费方），PC2 用 relay_port 接入。
			 * SELECT_ACK 复用 {Di, Ii_n}：Di=生产者数据端口，Ii_n=PC2 接入端口。 */
			int found = 0;
			uint8_t rep[4];
			for (int i = 0; i < max_slots; i++)
				if (slots[i].used && !strcmp(slots[i].busid, busid)) {
					/* 消费方晚到加固：worker 可能已自然退出（两端断连或等待窗口超时），
					 * 而 slot 仍占用。此时重挂 worker，使 SELECT 仍能连上 relay_port。
					 * （PC1 数据通道需重连 di，USB/IP 的 stub 会重连） */
					if (slots[i].worker > 0 && kill(slots[i].worker, 0) != 0) {
						if (slots[i].stop_wr >= 0)
							close(slots[i].stop_wr);   /* 释放旧 worker 的停止通道写端 */
						volatile int *sf = NULL;
						int sw = -1;
						pid_t w2 = spawn_worker("0.0.0.0", slots[i].relay_port,
						                        slots[i].di, &sf, &sw);
						if (w2 > 0) {
							slots[i].worker = w2;
							slots[i].stop_flag = sf;
							slots[i].stop_wr = sw;
							log_("SELECT_REQ: worker 已退，重挂 relay worker pid=%d "
							     "di=%d relay_port=%d", (int)w2, slots[i].di,
							     slots[i].relay_port);
						}
					}
					p_u16(rep, (uint16_t)slots[i].di);
					p_u16(rep + 2, (uint16_t)slots[i].relay_port);
					found = 1;
					log_("SELECT_REQ fd=%d busid=%s relay-only -> Di=%d relay_port=%d",
					     fd, busid, slots[i].di, slots[i].relay_port);
					break;
				}
			if (!found) {
				log_("SELECT_REQ fd=%d busid=%s 未注册（relay-only 无此设备）", fd, busid);
				uint8_t e[64];
				uint8_t *z = e;
				z += p_str(z, "busid-not-registered");
				frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
				break;
			}
			frame_write(fd, MSG_SELECT_ACK, rep, 4);
			break;
		}
		log_("SELECT_REQ fd=%d busid=%s 方向=%s", fd, busid,
		    fd_dir[fd & 0xFFF] == DIR_OP_TO_PC ? "OP_TO_PC(正向)" : "PC_TO_OP(反向)");
		uint8_t rep[4];
		int found = 0;
		for (int i = 0; i < max_slots; i++)
			if (slots[i].used && !strcmp(slots[i].busid, busid)) {
				p_u16(rep, slots[i].di);
				p_u16(rep + 2, slots[i].ii);
				found = 1;
			}
		if (!found) {
			int ii_n = next_ii_n++;
			char ii_ip[16];
			snprintf(ii_ip, sizeof ii_ip, "127.0.0.%d", ii_n);
			int di = next_di++;
			volatile int *sf = NULL;
			int sw = -1;
			pid_t w = spawn_worker(ii_ip, vhci_port, di, &sf, &sw);
			if (w < 0) {
				uint8_t e[64]; uint8_t *z = e;
				z += p_str(z, "worker-fork-failed");
				frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
				break;
			}
			int got = 0;
			for (int i = 0; i < max_slots; i++)
				if (!slots[i].used) {
					slots[i].used = 1;
					slots[i].vhci_port = -1;
					slots[i].stop_flag = NULL;
					slots[i].stop_wr = -1;
					slots[i].pc_fd = fd;
					slots[i].port = next_port_id++;
					strncpy(slots[i].busid, busid, sizeof slots[i].busid - 1);
					slots[i].ii = ii_n;
					slots[i].di = di;
					slots[i].worker = w;
					slots[i].stop_flag = sf;
					slots[i].stop_wr = sw;
					got = 1;
					break;
				}
			if (!got) {
				uint8_t e[64]; uint8_t *z = e;
				z += p_str(z, "no-slot");
				frame_write(fd, MSG_ERROR, e, (uint32_t)(z - e));
				break;
			}
			p_u16(rep, di);
			p_u16(rep + 2, ii_n);
			log_("SELECT_ACK Di=%d Ii=127.0.0.%d（方向B数据路径待 OP stub server）",
			    di, ii_n);
		}
		frame_write(fd, MSG_SELECT_ACK, rep, 4);
		break;
	}
	case MSG_PING: {
		/* 心跳应答：带剩余槽位数 */
		int rem = max_slots - used_slots();
		uint8_t r = (uint8_t)rem;
		/* 转发/打洞登记端：刷新在线时间（心跳保活） */
		int ri = rsess_by_fd(fd);
		if (ri >= 0) {
			rsess[ri].last_hb = now_ms();
			/* 客户端经心跳上传当前模式/角色：mode=FALLBACK → 主动请求回落。
			 * PING payload={mode:u8, role:u8}；旧客户端空 payload 不触发。 */
			if (plen >= 2) {
				uint8_t mode = p[0];
				uint8_t role = p[1];
				if (role == RELAY_ROLE_SERVER || role == RELAY_ROLE_CLIENT)
					rsess[ri].role = role;
				if (mode == RELAY_MODE_FALLBACK && rsess[ri].paired &&
				    !rsess[ri].fallback) {
					log_("PING fd=%d rsess[%d] mode=FALLBACK（客户端请求回落）key=%s",
					     fd, ri, rsess[ri].key);
					relay_fallback(ri);
				}
			}
		}
		log_("PING fd=%d 剩余槽位=%d/32", fd, rem);
		write_status();
		frame_write(fd, MSG_PONG, &r, 1);
		break;
	}
	default:
		log_("unknown msg type=0x%02x from fd=%d", type, fd);
		break;
	}
	(void)plen;
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--ctrl-port") && i + 1 < argc)
			ctrl_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--data-port-base") && i + 1 < argc)
			data_port_base = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--vhci-port") && i + 1 < argc)
			vhci_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--relay-only"))
			relay_only = 1;
		else if (!strcmp(argv[i], "--relay-port-base") && i + 1 < argc)
			relay_port_base = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--auth-token") && i + 1 < argc)
			snprintf(auth_token, sizeof auth_token, "%s", argv[++i]);
	}
	next_di = data_port_base;
	next_relay_port = relay_port_base;

	/* 实际槽位数 = vhci_hcd 端口数（nports）。内核编译期固定 16，
	 * 之前硬编码 32 会接受 17-32 号注册但 usbip attach 必失败（无物理端口）。 */
	{
		FILE *f = fopen("/sys/devices/platform/vhci_hcd.0/nports", "r");
		if (f) {
			int np = 0;
			if (fscanf(f, "%d", &np) == 1 && np > 0 && np <= MAX_SLOTS_HARD)
				max_slots = np;
			fclose(f);
		}
		log_("op-server: vhci nports=%d -> 可用槽位 %d", max_slots, max_slots);
	}

	signal(SIGCHLD, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGUSR1, on_detach_signal);   /* OP 主动断开所有 vhci 设备 */

	/* 预分配 vhci 用 loopback IP（usbip attach 固定连 3240，靠 IP 区分多设备）。
	 * 数量与 vhci 端口数一致：127.0.0.2 .. 127.0.0.(1+max_slots)。
	 * relay-only 模式不挂 vhci，无需 loopback IP（OP 侧零内核依赖）。 */
	if (!relay_only)
		for (int n = 2; n <= max_slots + 1; n++) {
			char ip[16], cmd[96];
			snprintf(ip, sizeof ip, "127.0.0.%d", n);
			snprintf(cmd, sizeof cmd, "ip addr add %s/8 dev lo 2>/dev/null", ip);
			system(cmd);
		}

	int ctrl = tcp_listen("0.0.0.0", ctrl_port);
	if (ctrl < 0) {
		log_("bind ctrl port %d failed: %s\n", ctrl_port, strerror(errno));
		return 1;
	}
	log_("op-server: mode=%s ctrl=%d data_base=%d %s",
	     relay_only ? "relay-only(转发/打洞)" : "vhci(反向重定向)",
	     ctrl_port, data_port_base,
	     relay_only ? "relay_base" : "ii_base");
	log_("op-server: %s", relay_only
	     ? "端口分配 relay_base（PC2 接入端口，每设备 +1）"
	     : "端口分配 vhci_port（vhci attach 连 127.0.0.N:vhci_port）");
	log_("op-server: vhci_port=%d relay_base=%d auth=%s",
	     vhci_port, relay_port_base, auth_token[0] ? "on" : "off");

	int ep = epoll_create1(0);
	struct epoll_event ev = { .events = EPOLLIN, .data.fd = ctrl };
	epoll_ctl(ep, EPOLL_CTL_ADD, ctrl, &ev);

	while (1) {
		struct epoll_event evs[MAXFDS];
		int n = epoll_wait(ep, evs, MAXFDS, 500);
		/* 转发/打洞：心跳超时移除 + 打洞超时回落（500ms 粒度） */
		if (relay_only)
			rsess_tick();
		/* 兜底：重发 SIGKILL 直至已请求停止的 worker 消失 */
		pending_stop_sweep();
		/* 每 5s 刷新状态文件（LuCI 读剩余槽位） */
		if (time(NULL) - last_status >= 5) {
			write_status();
			last_status = time(NULL);
		}
		/* SIGUSR1：OP 主动断开所有已 attach 的 vhci 设备（卸载 /dev/sdX） */
		if (g_detach_all) {
			g_detach_all = 0;
			log_("SIGUSR1: 主动断开所有 vhci 设备");
			char busids[max_slots][40];
			int cnt = 0;
			for (int i = 0; i < max_slots && cnt < max_slots; i++)
				if (slots[i].used) {
					snprintf(busids[cnt], sizeof busids[0], "%s", slots[i].busid);
					cnt++;
				}
			for (int i = 0; i < cnt; i++)
				detach_busid(busids[i]);
			write_status();
		}
		/* LuCI 单设备断开请求：写 /tmp/op-server.detach = <busid>（如 1-1） */
		{
			FILE *rq = fopen("/tmp/op-server.detach", "r");
			if (rq) {
				char req[64] = "";
				if (fgets(req, sizeof req, rq)) {
					size_t rl = strlen(req);
					while (rl && (req[rl-1] == '\n' || req[rl-1] == '\r')) req[--rl] = 0;
					if (rl) {
						/* 打洞会话按 key 断开（key:<key>）；否则按 busid 断开 vhci/relay slot */
						if (!strncmp(req, "key:", 4)) {
							log_("detach 请求文件: key=%s", req + 4);
							rsess_detach_by_key(req + 4);
						} else {
							log_("detach 请求文件: busid=%s", req);
							detach_busid(req);
						}
						write_status();
					}
				}
				fclose(rq);
				unlink("/tmp/op-server.detach");
			}
		}
		for (int i = 0; i < n; i++) {
			int fd = evs[i].data.fd;
			if (fd == ctrl) {
				/* SOCK_CLOEXEC：accepted fd 不得被 fork 出的 worker/system 子进程继承，
				 * 否则子进程退出时关闭这些 fd 会连带清掉共享 epoll 实例上的
				 * 监听/客户端 interest，导致主进程误判"客户端断开"。 */
				int c = accept4(ctrl, NULL, NULL, SOCK_CLOEXEC);
				if (c >= 0) {
					struct epoll_event e2 = { .events = EPOLLIN, .data.fd = c };
					epoll_ctl(ep, EPOLL_CTL_ADD, c, &e2);
				}
			} else {
				uint8_t type, payload[MAX_PAYLOAD];
				uint32_t plen;
				if (frame_read(fd, &type, payload, sizeof payload, &plen) < 0) {
					/* 客户端断开：释放它占用的 slot，busid 回归可用（kill -9 无 UNREG 也能恢复）。
					 * relay-only：同步终止对应 worker，避免"slot 已释放但 relay 仍转发"的残留
					 * （控制连接断开即无 PC1 端，转发隧道无意义）。 */
					for (int i = 0; i < max_slots; i++)
						if (slots[i].used && slots[i].pc_fd == fd) {
							log_("client fd=%d 断开，释放 slot=%d busid=%s",
							    fd, i, slots[i].busid);
							if (relay_only)
								stop_worker(i);
							slots[i].used = 0;
						}
					/* 转发/打洞：登记端断开 → 移除登记，停回落 worker */
					int ri = rsess_by_fd(fd);
					if (ri >= 0) {
						log_("rsess[%d] key=%s 控制断开，移除登记", ri, rsess[ri].key);
						stop_rsess(ri);
						rsess_unlink(ri);
					}
					epoll_ctl(ep, EPOLL_CTL_DEL, fd, NULL);
					close(fd);
					continue;
				}
				handle(fd, type, payload, plen);
			}
		}
	}
	return 0;
}
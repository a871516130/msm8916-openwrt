/*
 * platform.h — pc-agent 跨平台胶水层（Linux / Windows）
 *
 * USB 访问统一用 libusb（跨平台 API）：Windows 上 libusb 自动走 **WinUSB 后端**
 * （见 backend_win.c），因此 USB 代码（pick_device / control / bulk）无需改动。
 * 本头只封装平台差异，Linux 路径与既有实现完全一致（不改变已验证行为）：
 *   - socket 读写：POSIX read/write  vs  Winsock recv/send
 *   - socket 创建/关闭：SOCK_CLOEXEC vs 无
 *   - 信号：SIGPIPE(SIG_IGN) vs 不存在（Ctrl-C 仍走 SIGINT）
 *   - 线程：pthread vs _beginthreadex（适配器见 backend_win.c）
 *   - 单调时钟：clock_gettime vs QueryPerformanceCounter
 *
 * Windows 构建：
 *   1) 用 MSYS2 mingw-w64（x86_64）；
 *   2) 提供 libusb-1.0（WinUSB 后端，官方 libusb releases 或 MSYS2 libusb）；
 *   3) gcc -O2 -Wall -o pc-agent-v2.exe pc-agent-v2.c backend_win.c \
 *        -lusb-1.0 -lws2_32 -lpthread
 *      （-lpthread 仅当系统提供 winpthreads；否则由 backend_win.c 的
 *        _beginthreadex 适配器承担线程，无需链接 winpthreads。）
 */
#ifndef USBR_PLATFORM_H
#define USBR_PLATFORM_H

#include <stdint.h>
#include <string.h>

#ifdef _WIN32

/* ---------- Windows ---------- */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>
#include <stdio.h>

/* WSAPoll 等待 socket 可读：1=可读，0=超时，-1=错误 */
static inline int usbr_wait_readable(int fd, int timeout_ms)
{
	WSAPOLLFD p = { .fd = (SOCKET)fd, .events = POLLRDNORM, .revents = 0 };
	int r = WSAPoll(&p, 1, timeout_ms);
	if (r > 0)
		return (p.revents & (POLLRDNORM | POLLHUP | POLLERR)) ? 1 : -1;
	return r == 0 ? 0 : -1;
}

typedef HANDLE usbr_thread;
/* 线程入口签名：void(void*) —— 与 Linux pthread 一致 */
typedef void (*usbr_thread_fn)(void *);

static inline ssize_t usbr_read(int fd, void *buf, size_t len)
{
	int r = recv(fd, (char *)buf, (int)len, 0);
	return (r < 0) ? -1 : r;
}
static inline ssize_t usbr_write(int fd, const void *buf, size_t len)
{
	int w = send(fd, (const char *)buf, (int)len, 0);
	return (w < 0) ? -1 : w;
}
static inline int usbr_close(int fd)
{
	return closesocket(fd);
}
static inline int usbr_socket(void)
{
	return socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
}
/* Windows socket 无效值：INVALID_SOCKET（= ~0），非负 */
#define USBR_FD_INVALID(s) ((s) == INVALID_SOCKET)
#define USBR_ERRNO_WS        WSA_LAST_ERROR()

/* Winsock 下 errno 需先调 WSASetLastError 才能被 recv/send 设置 */
static inline void usbr_pre_recv_send(void)
{
	WSASetLastError(0);
}

/* SO_RCVTIMEO 在 Winsock 是 DWORD（毫秒） */
static inline int usbr_set_rcvtimeout(int fd, int timeout_ms)
{
	DWORD ms = (DWORD)timeout_ms;
	return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof ms) == 0 ? 0 : -1;
}
static inline void usbr_sleep_s(unsigned int sec)
{
	Sleep(sec * 1000);
}
static inline long long usbr_clock_ns(void)
{
	static LARGE_INTEGER fq = { 0 };
	LARGE_INTEGER ft;
	if (!fq.QuadPart)
		QueryPerformanceFrequency(&fq);
	QueryPerformanceCounter(&ft);
	return (long long)((__int64)ft.QuadPart * 1000000000LL / fq.QuadPart);
}
/* 线程 start/join 见 backend_win.c（_beginthreadex 适配器，无需 winpthreads） */
int  usbr_thread_start(usbr_thread *t, usbr_thread_fn fn, void *arg);
void usbr_thread_join(usbr_thread t);

#else

/* ---------- Linux / POSIX ---------- */
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <poll.h>
#include <pthread.h>

typedef pthread_t    usbr_thread;
typedef void (*usbr_thread_fn)(void *);

/* pthread 入口要求 void*(*)(void*)：把 void(*)(void*) 包成 pthread 兼容形式 */
struct usbr_thr_arg { usbr_thread_fn fn; void *arg; };
static void *linux_thr_trampoline(void *p)
{
	struct usbr_thr_arg *a = p;
	a->fn(a->arg);
	free(a);
	return NULL;
}

static inline ssize_t usbr_read(int fd, void *buf, size_t len) { return read(fd, buf, len); }
static inline ssize_t usbr_write(int fd, const void *buf, size_t len) { return write(fd, buf, len); }
static inline int usbr_close(int fd) { return close(fd); }
static inline int usbr_socket(void) { return socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0); }
#define USBR_FD_INVALID(s) ((s) < 0)
#define USBR_ERRNO_WS      errno

static inline void usbr_pre_recv_send(void) { /* POSIX: 无需 */ }

static inline int usbr_set_rcvtimeout(int fd, int timeout_ms)
{
	struct timeval to;
	to.tv_sec  = timeout_ms / 1000;
	to.tv_usec = (timeout_ms % 1000) * 1000;
	return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to) == 0 ? 0 : -1;
}
static inline int usbr_wait_readable(int fd, int timeout_ms)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	int r = poll(&p, 1, timeout_ms);
	if (r > 0)
		return (p.revents & (POLLIN | POLLHUP | POLLERR)) ? 1 : -1;
	return r == 0 ? 0 : -1;
}
static inline void usbr_sleep_s(unsigned int sec)
{
	sleep(sec);
}
static inline long long usbr_clock_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
static inline int usbr_thread_start(usbr_thread *t, usbr_thread_fn fn, void *arg)
{
	struct usbr_thr_arg *a = malloc(sizeof(*a));
	if (!a)
		return -1;
	a->fn = fn;
	a->arg = arg;
	if (pthread_create(t, NULL, linux_thr_trampoline, a) != 0) {
		free(a);
		return -1;
	}
	return 0;
}
static inline void usbr_thread_join(usbr_thread t)
{
	(void)t;
	pthread_join(t, NULL);
}

#endif /* _WIN32 */

/* ---------- 平台初始化（Windows: WSAStartup；Linux: no-op）---------- */
static inline int usbr_platform_init(void)
{
#ifdef _WIN32
	static WSADATA wsd;
	if (WSAStartup(MAKEWORD(2, 2), &wsd) != 0)
		return -1;
	return 0;
#else
	return 0;
#endif
}
static inline void usbr_platform_fini(void)
{
#ifdef _WIN32
	WSACleanup();
#endif
}

#endif /* USBR_PLATFORM_H */
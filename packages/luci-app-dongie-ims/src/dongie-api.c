/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Minimal CGI bridge from uhttpd (CGI user nobody) to dongie-ims's
 * AF_UNIX HTTP API.  Only a fixed whitelist of GET endpoints is allowed.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>

#define SOCK_PATH "/var/run/dongie-ims/api.sock"

static const char *allowed[] = {
	"/v1/status",
	"/v1/calls",
	"/v1/messages",
	"/v1/sip",
	"/v1/voicemail",
};

static void url_decode(char *s)
{
	char *d = s;
	while (*s) {
		if (*s == '%' && s[1] && s[2]) {
			int c = 0;
			if (sscanf(s + 1, "%2x", &c) == 1) {
				*d++ = (char)c;
				s += 3;
				continue;
			}
		}
		if (*s == '+')
			*d++ = ' ';
		else
			*d++ = *s;
		s++;
	}
	*d = '\0';
}

static int is_allowed(const char *path)
{
	size_t i;
	for (i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
		size_t n = strlen(allowed[i]);
		if (!strncmp(path, allowed[i], n) && (path[n] == '\0' || path[n] == '?'))
			return 1;
	}
	return 0;
}

static void fail(const char *msg)
{
	printf("Status: 503 Service Unavailable\r\n"
	       "Content-Type: application/json\r\n\r\n"
	       "{\"error\":\"%s\"}\n", msg);
}

int main(void)
{
	const char *qs = getenv("QUERY_STRING");
	char path[256] = "/v1/status";
	char req[512];
	char buf[4096];
	const char *sock_path = getenv("DONGIE_API_SOCK");
	struct sockaddr_un addr;
	int fd;
	ssize_t n;
	int in_body = 0;

	if (qs) {
		if (strncmp(qs, "path=", 5))
			return fail("bad query"), 0;
		snprintf(path, sizeof(path), "%s", qs + 5);
		url_decode(path);
	}
	if (!is_allowed(path))
		return fail("endpoint not allowed"), 0;

	if (!sock_path)
		sock_path = SOCK_PATH;
	if (strlen(sock_path) >= sizeof(addr.sun_path))
		return fail("socket path too long"), 0;

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return fail("socket() failed"), 0;

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strcpy(addr.sun_path, sock_path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return fail("dongie-ims not reachable"), 0;
	}

	snprintf(req, sizeof(req),
	         "GET %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n",
	         path);
	if (write(fd, req, strlen(req)) != (ssize_t)strlen(req)) {
		close(fd);
		return fail("write failed"), 0;
	}

	printf("Content-Type: application/json\r\n\r\n");
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		if (in_body) {
			fwrite(buf, 1, (size_t)n, stdout);
			continue;
		}
		/* Skip the upstream HTTP response header block. */
		size_t off = 0;
		const char *e = memmem(buf, (size_t)n, "\r\n\r\n", 4);
		if (e) {
			in_body = 1;
			off = (size_t)(e + 4 - buf);
			if (off < (size_t)n)
				fwrite(buf + off, 1, (size_t)n - off, stdout);
		}
	}
	close(fd);
	fflush(stdout);
	return 0;
}

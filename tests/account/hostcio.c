/* plain-HTTP cio_get for host tests (the mock servers are http://127.0.0.1) */
#include "curlio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
void plog(const char *f, ...) { (void)f; }
int cio_get(const CioRequest *rq, int *status, char *err, size_t errsz)
{
    *status = 0;
    const char *u = rq->url;
    if (strncmp(u, "http://", 7)) { snprintf(err, errsz, "host test: http only"); return -1; }
    char host[64]; int port = 80; const char *p = u + 7, *sl = strchr(p, '/');
    snprintf(host, sizeof host, "%.*s", (int)(sl - p), p);
    char *c = strchr(host, ':'); if (c) { *c = 0; port = atoi(c + 1); }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { 0 }; a.sin_family = AF_INET; a.sin_port = htons(port); inet_pton(AF_INET, host, &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); snprintf(err, errsz, "connect failed"); return -1; }
    int post = rq->method && !strcmp(rq->method, "POST");
    char req[8192]; int k = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n%s", post ? "POST" : "GET", sl, host, rq->extra_headers ? rq->extra_headers : "");
    if (post) k += snprintf(req + k, sizeof req - k, "Content-Type: %s\r\nContent-Length: %zu\r\n", rq->content_type, rq->body_len);
    k += snprintf(req + k, sizeof req - k, "\r\n");
    send(fd, req, k, 0);
    if (post && rq->body_len) send(fd, rq->body, rq->body_len, 0);
    static char buf[300000]; size_t n = 0; int r;
    while ((r = recv(fd, buf + n, sizeof buf - n - 1, 0)) > 0) n += r;
    close(fd); buf[n] = 0;
    sscanf(buf, "HTTP/1.%*d %d", status);
    char *b = strstr(buf, "\r\n\r\n"); if (b) { b += 4; rq->data(rq->ctx, (const uint8_t *)b, n - (b - buf)); }
    return 0;
}

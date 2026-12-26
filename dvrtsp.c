/* Small RTSP server (RTP over TCP) for the H.265 frames that vtap.so leaves in RAM.
 *   rtsp://dvr/ch1 .. /ch8          main streams
 *   rtsp://dvr/ch1_sub .. /ch8_sub  sub streams                                       */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "ring.h"

#define MAXC 24
#define OUTCAP (768 * 1024)
#define MTU 1400

struct client {
    int fd, inlen, ch, playing, needkey, il, dead;
    u32 rpos, ssrc, sess, epoch; u16 seq;
    u8 *out; int outlen, outpos;
    char in[4096];
};
static struct client *C[MAXC];
static struct ring *R;
static u8 frame[MAIN_SIZE];

static void ring_attach(void)
{
    struct stat st;
    int fd = open(RING_PATH, O_RDONLY);
    if (fd < 0) return;
    if (!fstat(fd, &st) && st.st_size >= (off_t)RING_BYTES) {
        void *p = mmap(0, RING_BYTES, PROT_READ, MAP_SHARED, fd, 0);
        if (p != MAP_FAILED) R = p;
    }
    close(fd);
}
static int ready(void) { if (!R) ring_attach(); return R && R->magic == RING_MAGIC; }

static void copy(const struct chan *c, u32 pos, void *d, u32 n)
{
    const u8 *b = (const u8 *)R + c->offset;
    u32 at = pos & (c->size - 1), run = c->size - at;
    if (run > n) run = n;
    memcpy(d, b + at, run); memcpy((u8 *)d + run, b, n - run);
}
/* 1 = frame read, 0 = nothing new, -1 = overrun */
static int read_frame(const struct chan *c, u32 *pos, struct rec *h)
{
    u32 w = c->wpos; barrier();
    if (w == *pos) return 0;
    if (w - *pos > c->size) return -1;
    copy(c, *pos, h, sizeof *h); barrier();
    if (c->reserve - *pos > c->size || h->magic != REC_MAGIC || h->len > sizeof frame) return -1;
    copy(c, *pos + sizeof *h, frame, h->len); barrier();
    if (c->reserve - *pos > c->size) return -1;
    *pos += (sizeof *h + h->len + 7) & ~7u;
    return 1;
}
/* Next NAL unit without its start code. */
static const u8 *nal(const u8 *p, const u8 *e, const u8 **next, int *n)
{
    while (p + 3 <= e && !(p[0] == 0 && p[1] == 0 && p[2] == 1)) p++;
    if (p + 3 > e) return 0;
    const u8 *s = p + 3, *q = s;
    while (q + 3 <= e && !(q[0] == 0 && q[1] == 0 && q[2] <= 1)) q++;
    if (q + 3 > e) q = e;
    *next = q; *n = q - s;
    return s;
}

/* The recorder squeezes 16:9 pictures (960x1080, 352x240) without saying so. Add the pixel
 * aspect ratio to the SPS so players widen them again. Returns the new length, or 0 to leave
 * the SPS alone when it holds anything unexpected. */
struct br { const u8 *d; int n, p, bad; };
static u32 rb(struct br *b, int k)
{
    u32 v = 0;
    while (k--) { if (b->p >= b->n * 8) { b->bad = 1; return 0; } v = v << 1 | (b->d[b->p / 8] >> (7 - b->p % 8) & 1); b->p++; }
    return v;
}
static u32 ue(struct br *b) { int z = 0; while (!rb(b, 1)) if (b->bad || ++z > 24) { b->bad = 1; return 0; } return (1u << z) - 1 + rb(b, z); }
static int fix_sps(const u8 *s, int n, u8 *o, int cap)
{
    u8 r[256], w[300]; int rn = 0, wn = 0, on = 0;
    if (n < 16 || n > 200) return 0;
    for (int i = 0; i < n; i++) { if (i > 3 && s[i] == 3 && !s[i - 1] && !s[i - 2]) continue; r[rn++] = s[i]; }
    struct br b = { r, rn, 16, 0 };
    rb(&b, 4); if (rb(&b, 3)) return 0;                           /* sub-layers */
    rb(&b, 1); b.p += 96; ue(&b); if (ue(&b) != 1) return 0;      /* 4:2:0 only */
    u32 pw = ue(&b), ph = ue(&b);
    if (rb(&b, 1)) { u32 l = ue(&b), rr = ue(&b), t = ue(&b), bo = ue(&b); pw -= 2 * (l + rr); ph -= 2 * (t + bo); }
    ue(&b); ue(&b); u32 poc = ue(&b) + 4; rb(&b, 1);
    for (int i = 0; i < 9; i++) ue(&b);
    if (rb(&b, 1)) return 0;                                      /* scaling lists */
    rb(&b, 2); if (rb(&b, 1)) return 0;                           /* pcm */
    if (ue(&b)) return 0;                                         /* reference picture sets */
    if (rb(&b, 1)) for (u32 i = ue(&b); i && !b.bad; i--) rb(&b, poc + 1);
    rb(&b, 2); if (!rb(&b, 1)) return 0;                          /* needs an existing VUI */
    int at = b.p; if (rb(&b, 1) || b.bad || !pw || !ph || pw > 8192 || ph > 8192) return 0;
    u32 a = 16 * ph, c = 9 * pw, x = a, y = c; while (y) { u32 q = x % y; x = y; y = q; } a /= x; c /= x;
    if (a == c || a > 65535 || c > 65535) return 0;
    int end = rn * 8; while (end > at && !(r[(end - 1) / 8] >> (7 - (end - 1) % 8) & 1)) end--;
    memset(w, 0, sizeof w);
#define WB(v) do { if (v) w[wn / 8] |= 0x80 >> (wn % 8); wn++; } while (0)
    for (int i = 0; i < at; i++) WB(r[i / 8] >> (7 - i % 8) & 1);
    WB(1); for (int i = 0; i < 8; i++) WB(1);                     /* aspect_ratio_idc = 255 */
    for (int i = 15; i >= 0; i--) WB(a >> i & 1);
    for (int i = 15; i >= 0; i--) WB(c >> i & 1);
    for (int i = at + 1; i < end; i++) WB(r[i / 8] >> (7 - i % 8) & 1);
    wn = (wn + 7) / 8;
    for (int i = 0, z = 0; i < wn; i++) {
        if (on + 2 > cap) return 0;
        if (z == 2 && w[i] <= 3) { o[on++] = 3; z = 0; }
        o[on++] = w[i]; z = w[i] ? 0 : z + 1;
    }
    return on;
}

static void put(struct client *c, const void *d, int n) { memcpy(c->out + c->outlen, d, n); c->outlen += n; }
static int room(struct client *c, int need)
{
    if (c->outpos) { memmove(c->out, c->out + c->outpos, c->outlen - c->outpos); c->outlen -= c->outpos; c->outpos = 0; }
    return OUTCAP - c->outlen >= need;
}
static void rtp(struct client *c, u32 ts, int mark, const u8 *h, int hn, const u8 *d, int n)
{
    int len = 12 + hn + n;
    u8 p[16] = { '$', c->il, len >> 8, len, 0x80, (mark ? 0x80 : 0) | 96, c->seq >> 8, c->seq,
                 ts >> 24, ts >> 16, ts >> 8, ts, c->ssrc >> 24, c->ssrc >> 16, c->ssrc >> 8, c->ssrc };
    c->seq++; put(c, p, 16); if (hn) put(c, h, hn); put(c, d, n);
}
static void send_nal(struct client *c, u32 ts, int last, const u8 *d, int n)
{
    if (n <= MTU) { rtp(c, ts, last, 0, 0, d, n); return; }
    u8 h[3] = { (d[0] & 0x81) | (49 << 1), d[1], 0x80 | ((d[0] >> 1) & 0x3f) };
    d += 2; n -= 2;
    while (n > 0) {
        int k = n > MTU - 3 ? MTU - 3 : n;
        if (k == n) h[2] |= 0x40;
        rtp(c, ts, last && k == n, h, 3, d, k);
        h[2] &= 0x3f; d += k; n -= k;
    }
}
static void flush(struct client *c)
{
    while (c->outpos < c->outlen) {
        ssize_t k = send(c->fd, c->out + c->outpos, c->outlen - c->outpos, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (k > 0) { c->outpos += k; continue; }
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        c->dead = 1; return;
    }
    c->outpos = c->outlen = 0;
}
static void pump(struct client *c)
{
    if (!ready()) return;
    const struct chan *q = &R->ch[c->ch];
    if (c->epoch != R->epoch) { c->epoch = R->epoch; c->needkey = 1; c->rpos = q->haskey ? q->keypos : q->wpos; }
    for (int i = 0; i < 64; i++) {
        struct rec h;
        int r = read_frame(q, &c->rpos, &h);
        if (!r) break;
        if (r < 0) { c->needkey = 1; c->rpos = q->wpos; break; }
        if (c->needkey && !h.key) continue;
        if (!room(c, h.len + (h.len / (MTU - 3) + 16) * 20)) { c->needkey = 1; continue; }
        c->needkey = 0;
        u32 ts = (u32)(h.pts * 9 / 100);
        const u8 *p = frame, *e = frame + h.len, *s, *nx; int n;
        while ((s = nal(p, e, &nx, &n))) {
            const u8 *a; int m; const u8 *t; u8 fx[320];
            if (((s[0] >> 1) & 0x3f) == 33 && (m = fix_sps(s, n, fx, sizeof fx))) { s = fx; n = m; }
            if (n > 2) send_nal(c, ts, !(a = nal(nx, e, &t, &m)), s, n);
            p = nx;
        }
        flush(c);
        if (c->dead) return;
    }
}

static void b64(char *o, const u8 *d, int n)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (; n > 0; d += 3, n -= 3) {
        u32 v = d[0] << 16 | (n > 1 ? d[1] << 8 : 0) | (n > 2 ? d[2] : 0);
        *o++ = t[v >> 18]; *o++ = t[v >> 12 & 63];
        *o++ = n > 1 ? t[v >> 6 & 63] : '='; *o++ = n > 2 ? t[v & 63] : '=';
    }
    *o = 0;
}
static int describe(int ch, char *o, int cap, const char *ip)
{
    if (!ready() || !R->ch[ch].haskey) return -1;
    struct rec h; char ps[3][400] = { "", "", "" };
    u32 pos = R->ch[ch].keypos;
    if (read_frame(&R->ch[ch], &pos, &h) != 1) return -1;
    const u8 *p = frame, *s, *nx; int n;
    while ((s = nal(p, frame + h.len, &nx, &n))) {
        int t = (s[0] >> 1) & 0x3f, m; u8 fx[320];
        if (t == 33 && (m = fix_sps(s, n, fx, sizeof fx))) { s = fx; n = m; }
        if (t >= 32 && t <= 34 && n < 290) b64(ps[t - 32], s, n);
        p = nx;
    }
    if (!ps[1][0]) return -1;
    return snprintf(o, cap, "v=0\r\no=- 1 1 IN IP4 %s\r\ns=ch%d%s\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\na=control:*\r\n"
        "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H265/90000\r\n"
        "a=fmtp:96 sprop-vps=%s;sprop-sps=%s;sprop-pps=%s\r\na=control:trackID=0\r\n",
        ip, ch % 8 + 1, ch > 7 ? "_sub" : "", ps[0], ps[1], ps[2]);
}
static int parse_ch(const char *u)
{
    const char *p = strstr(u, "/ch"), *e = u + strcspn(u, " \r\n");
    if (!p || p >= e || p[3] < '1' || p[3] > '8') return -1;
    if (!strncmp(p + 4, "_sub", 4)) return p[3] - '1' + 8;
    return (p[4] == ' ' || p[4] == '/' || p[4] == '?') ? p[3] - '1' : -1;
}
static void request(struct client *c, char *q)
{
    char hd[1200] = "", body[2600] = "", o[4200], m[20] = "", u[400] = "", ip[32] = "0.0.0.0";
    const char *st = "200 OK"; int cseq = 0, n = 0, play = 0;
    sscanf(q, "%19s %399s", m, u);
    char *x = strcasestr(q, "\nCSeq:"); if (x) cseq = atoi(x + 6);
    char uu[404]; snprintf(uu, sizeof uu, "%s ", u);
    int ch = parse_ch(uu);
    struct sockaddr_in a; socklen_t al = sizeof a;
    if (!getsockname(c->fd, (void *)&a, &al)) inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);

    if (!strcmp(m, "OPTIONS")) snprintf(hd, sizeof hd, "Public: OPTIONS, DESCRIBE, SETUP, PLAY, GET_PARAMETER, TEARDOWN\r\n");
    else if (!strcmp(m, "DESCRIBE")) {
        if (ch < 0) st = "404 Not Found";
        else if ((n = describe(ch, body, sizeof body, ip)) < 0) { n = 0; st = "503 Service Unavailable"; }
        else snprintf(hd, sizeof hd, "Content-Base: %s/\r\nContent-Type: application/sdp\r\n", u);
    } else if (!strcmp(m, "SETUP")) {
        char *t = strcasestr(q, "\nTransport:"), *i;
        if (ch < 0) st = "404 Not Found";
        else if (!t || !strstr(t, "/TCP")) st = "461 Unsupported Transport";
        else {
            i = strstr(t, "interleaved="); c->il = i ? atoi(i + 12) & 255 : 0; c->ch = ch;
            if (!c->sess) c->sess = (u32)rand() | 1;
            snprintf(hd, sizeof hd, "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d;ssrc=%08X\r\nSession: %08X;timeout=60\r\n",
                     c->il, c->il + 1, c->ssrc, c->sess);
        }
    } else if (!strcmp(m, "PLAY")) {
        if (!c->sess) st = "454 Session Not Found";
        else { play = 1; snprintf(hd, sizeof hd, "Session: %08X\r\nRange: npt=now-\r\n", c->sess); }
    } else if (!strcmp(m, "GET_PARAMETER") || !strcmp(m, "SET_PARAMETER")) snprintf(hd, sizeof hd, "Session: %08X\r\n", c->sess);
    else if (!strcmp(m, "TEARDOWN")) { c->playing = 0; c->dead = 2; }
    else st = "501 Not Implemented";

    int k = snprintf(o, sizeof o, "RTSP/1.0 %s\r\nCSeq: %d\r\n%s", st, cseq, hd);
    if (n) k += snprintf(o + k, sizeof o - k, "Content-Length: %d\r\n", n);
    k += snprintf(o + k, sizeof o - k, "\r\n%s", n ? body : "");
    if (!room(c, k)) { c->dead = 1; return; }
    put(c, o, k); flush(c);
    if (play && !c->playing) { c->playing = 1; c->epoch = R ? R->epoch - 1 : 0; }
}
static void input(struct client *c)
{
    ssize_t k = recv(c->fd, c->in + c->inlen, sizeof c->in - 1 - c->inlen, MSG_DONTWAIT);
    if (k == 0 || (k < 0 && errno != EAGAIN && errno != EINTR)) { c->dead = 1; return; }
    if (k < 0) return;
    c->inlen += k;
    for (;;) {
        int used = 0;
        if (c->inlen >= 1 && c->in[0] == '$') {                 /* RTCP from the client: ignore */
            if (c->inlen < 4) return;
            used = 4 + ((u8)c->in[2] << 8 | (u8)c->in[3]);
            if (used > (int)sizeof c->in - 1) { c->dead = 1; return; }
            if (c->inlen < used) return;
        } else {
            c->in[c->inlen] = 0;
            char *e = memmem(c->in, c->inlen, "\r\n\r\n", 4);
            if (!e) { if (c->inlen >= (int)sizeof c->in - 1) c->dead = 1; return; }
            *e = 0; used = e - c->in + 4;
            char *l = strcasestr(c->in, "\nContent-Length:");
            int bl = l ? atoi(l + 16) : 0;
            if (bl < 0 || bl > 2000) { c->dead = 1; return; }
            if (c->inlen < used + bl) { *e = '\r'; return; }
            used += bl; request(c, c->in);
        }
        memmove(c->in, c->in + used, c->inlen - used); c->inlen -= used;
        if (c->dead || !c->inlen) return;
    }
}
int main(int ac, char **av)
{
    int port = ac > 1 ? atoi(av[1]) : 554, on = 1, idle = 30, iv = 10, cnt = 3;
    signal(SIGPIPE, SIG_IGN); srand(time(0) ^ getpid());
    int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(ls, (void *)&a, sizeof a) || listen(ls, 8)) { perror("listen"); return 1; }
    for (;;) {
        struct pollfd f[MAXC + 1] = { { ls, POLLIN, 0 } }; int id[MAXC + 1], n = 1, play = 0;
        for (int i = 0; i < MAXC; i++) if (C[i]) {
            f[n] = (struct pollfd){ C[i]->fd, POLLIN | (C[i]->outpos < C[i]->outlen ? POLLOUT : 0), 0 };
            id[n++] = i; play |= C[i]->playing;
        }
        poll(f, n, play ? 15 : 1000);
        for (int i = 1; i < n; i++) {
            struct client *c = C[id[i]];
            if (f[i].revents & POLLOUT) flush(c);
            if (!c->dead && f[i].revents & (POLLIN | POLLHUP | POLLERR)) input(c);
            if (!c->dead && c->playing) pump(c);
            if (c->dead) { close(c->fd); free(c->out); free(c); C[id[i]] = 0; }
        }
        if (f[0].revents & POLLIN) {
            int fd = accept4(ls, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC), i = 0;
            if (fd < 0) continue;
            while (i < MAXC && C[i]) i++;
            struct client *c = i < MAXC ? calloc(1, sizeof *c) : 0;
            if (c && !(c->out = malloc(OUTCAP))) { free(c); c = 0; }
            if (!c) { close(fd); continue; }
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
            setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &iv, sizeof iv);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
            c->fd = fd; c->ssrc = (u32)rand() * 2654435761u; c->seq = rand(); C[i] = c;
        }
    }
}

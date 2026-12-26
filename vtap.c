/* Stands in for libhi3515.so (found first through LD_LIBRARY_PATH; the DVR's uClibc has no
 * LD_PRELOAD support) and copies every encoded frame the recorder fetches into a ring in RAM.
 * Built without libc; the real encoder call is always made first and its result is
 * returned unchanged. */
#include "ring.h"

struct pack {                       /* VENC_PACK_S, 0x88 bytes on this SDK */
    u32 phy; u8 *addr; u32 len; u32 pad; u64 pts;
    u32 frame_end, type, offset, datanum, info[24];
};
struct stream { struct pack *pack; u32 count, seq; };
_Static_assert(sizeof(struct pack) == 0x88, "pack layout");

extern void *dlsym(void *, const char *);
extern void *dlopen(const char *, int);
#define RTLD_NEXT ((void *)-1l)

static long sys(long n, long a, long b, long c, long d, long e, long f)
{
    register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b,
        r2 __asm__("r2") = c, r3 __asm__("r3") = d, r4 __asm__("r4") = e, r5 __asm__("r5") = f;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5)
                     : "memory", "cc");
    return r0;
}

static struct ring *R;
static int (*real_get)(int, struct stream *, int);

static void ring_open(void)
{
    long fd = sys(5, (long)RING_PATH, 0x42 /* O_RDWR|O_CREAT */, 0600, 0, 0, 0);
    if (fd < 0) return;
    long ok = sys(93, fd, RING_BYTES, 0, 0, 0, 0);
    long p = ok < 0 ? -1 : sys(192, 0, RING_BYTES, 3, 1, fd, 0);
    sys(6, fd, 0, 0, 0, 0, 0);
    if ((unsigned long)p >= (unsigned long)-4095) return;
    struct ring *r = (struct ring *)p;
    u32 off = DATA_OFF;
    r->magic = 0; barrier();
    for (int i = 0; i < NCH; i++) {
        struct chan *c = &r->ch[i];
        c->reserve = c->wpos = c->keypos = c->haskey = c->frames = c->dropped = 0;
        c->size = i < 8 ? MAIN_SIZE : SUB_SIZE;
        c->offset = off; off += c->size;
    }
    r->version = 1; r->nch = NCH; r->epoch++;
    barrier(); r->magic = RING_MAGIC;
    R = r;
}

int HI_MPI_VENC_GetStream(int ch, struct stream *s, int ms);

/* The original library is loaded underneath this one under the name libhi3515r.so. */
static void find_real(void)
{
    void *p = dlsym(RTLD_NEXT, "HI_MPI_VENC_GetStream");
    if (!p || p == (void *)HI_MPI_VENC_GetStream) {
        void *h = dlopen("libhi3515r.so", 1);
        p = h ? dlsym(h, "HI_MPI_VENC_GetStream") : 0;
    }
    if (p != (void *)HI_MPI_VENC_GetStream) real_get = p;
}

static void put(u8 *base, u32 mask, u32 pos, const u8 *s, u32 n)
{
    while (n) {
        u32 at = pos & mask, run = mask + 1 - at;
        if (run > n) run = n;
        u8 *d = base + at; u32 i = 0;
        if (!(((unsigned long)d | (unsigned long)s) & 3))
            for (; i + 4 <= run; i += 4) *(volatile u32 *)(d + i) = *(const u32 *)(s + i);
        for (; i < run; i++) ((volatile u8 *)d)[i] = s[i];
        pos += run; s += run; n -= run;
    }
}

static int is_key(const u8 *p, u32 n)
{
    u32 i = 0;
    while (i + 4 < n && i < 8 && p[i] == 0) i++;
    if (i < 2 || p[i] != 1) return 0;
    u32 t = (p[i + 1] >> 1) & 0x3f;
    return (t >= 16 && t <= 21) || (t >= 32 && t <= 34);
}

static void tap(int ch, const struct stream *s)
{
    struct chan *c = &R->ch[ch];
    u8 *base = (u8 *)R + c->offset;
    u32 mask = c->size - 1, total = 0, key = 0;
    if (!s->pack || !s->count || s->count > 32) return;
    for (u32 i = 0; i < s->count; i++) {
        const struct pack *p = &s->pack[i];
        if (!p->addr || p->offset > p->len) return;
        total += p->len - p->offset;
        key |= is_key(p->addr + p->offset, p->len - p->offset);
    }
    u32 need = (sizeof(struct rec) + total + 7) & ~7u, start = c->wpos;
    if (!total || need > c->size / 2) { c->dropped++; return; }
    struct rec h = { REC_MAGIC, total, key, s->seq, s->pack[0].pts };
    c->reserve = start + need; barrier();
    put(base, mask, start, (const u8 *)&h, sizeof h);
    u32 pos = start + sizeof h;
    for (u32 i = 0; i < s->count; i++) {
        const struct pack *p = &s->pack[i];
        put(base, mask, pos, p->addr + p->offset, p->len - p->offset);
        pos += p->len - p->offset;
    }
    barrier();
    if (key) { c->keypos = start; c->haskey = 1; }
    barrier();
    c->wpos = start + need; c->frames++;
}

__attribute__((visibility("default")))
int HI_MPI_VENC_GetStream(int ch, struct stream *s, int ms)
{
    static int state;                               /* 0 = new, 1 = opening, 2 = ready */
    if (!real_get) find_real();
    if (!real_get) return -1;
    int r = real_get(ch, s, ms);
    int zero = 0;
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 0 &&
        __atomic_compare_exchange_n(&state, &zero, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        ring_open(); __atomic_store_n(&state, 2, __ATOMIC_RELEASE);
    }
    if (r == 0 && s && ch >= 0 && ch < NCH && __atomic_load_n(&state, __ATOMIC_ACQUIRE) == 2 && R)
        tap(ch, s);
    return r;
}

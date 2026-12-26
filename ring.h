/* Shared-memory layout between vtap.so (writer) and dvrtsp (reader). */
#ifndef RING_H
#define RING_H
typedef unsigned char u8; typedef unsigned short u16;
typedef unsigned int u32; typedef unsigned long long u64;

#define RING_PATH   "/dev/vtap.ring"        /* /dev is a tmpfs on this DVR */
#define RING_MAGIC  0x50415456u
#define REC_MAGIC   0x4d524656u
#define NCH         16                      /* 0-7 main streams, 8-15 sub streams */
#define MAIN_SIZE   (1024u * 1024u)
#define SUB_SIZE    (256u * 1024u)
#define DATA_OFF    4096u
#define RING_BYTES  (DATA_OFF + 8u * MAIN_SIZE + 8u * SUB_SIZE)

/* Positions are free-running byte counters; ring sizes are powers of two. */
struct chan { volatile u32 reserve, wpos, keypos, haskey, size, offset, frames, dropped; };
struct ring { volatile u32 magic; u32 version; volatile u32 epoch; u32 nch; struct chan ch[NCH]; };
struct rec  { u32 magic, len, key, seq; u64 pts; };   /* followed by Annex B data, padded to 8 */
#define barrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

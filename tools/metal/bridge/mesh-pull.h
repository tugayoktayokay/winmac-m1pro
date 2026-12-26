// WINMAC_METAL_MESH_PULL: a mesh program runs as a compute program before its pass and leaves vertices and indices in a
// ring; an indexed draw reads them back. After ZverDVD's tools/macos/metal-bridge.sh (GPL-3.0).
//
// Before a pass, `pull_prep` gives each pulled draw its place in the ring and writes its record. The compute forms then
// run from the records' group counts, and the pass draws from their indexed draw arguments. A draw without groups, or
// one the ring has no room for, gets zeros.

// A draw's record, 64 bytes of the submission's scratch buffer: dwords 0-2 are the program's (the byte of the draw's
// first vertex, the byte of its first index, the first vertex counted from the ring's start), and then:
enum { PULL_RECORD_BYTES = 64, PULL_GROUPS_AT = 16, PULL_DRAW_AT = 32, PULL_ARGS_MOST = 4096 };

struct pull_job { u64 args_gpu; uint32_t groups, threads, vertex_bytes, out_off; };
struct pull_params { uint32_t jobs, ring_bytes; };
struct pull_head { uint32_t cursor, overflows, draws, groups, empty, batch_most; };
_Static_assert(sizeof(struct pull_job) == 24, "pull_job must match MSL PullJob (24 bytes)");

static const char *PULL_SOURCE =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct PullJob { ulong args_gpu; uint groups, threads, vertex_bytes, out_off; };\n"
    "struct PullParams { uint jobs, ring_bytes; };\n"
    // The place to take next (bytes), then counters. One prep runs at a time (encoders are in fence order).
    "struct PullHead { atomic_uint cursor, overflows, draws, groups, empty, batch_most; };\n"
    "static uint groups_of(PullJob j) {\n"
    "    if (j.args_gpu == 0ul) return j.groups;\n"
    "    device const uint *a = (device const uint *)j.args_gpu;\n"
    "#ifdef MESH_N00\n"
    "    return min(a[0], 65535u);\n"
    "#else\n"
    "    return min(a[0], 65535u) * min(a[1], 1u) * min(a[2], 1u);\n"
    "#endif\n"
    "}\n"
    // The vertices, the indices, and a vertex of slack: the first vertex is a whole number of vertices from the ring's start.
    "static ulong need_of(PullJob j, uint groups) {\n"
    "    return groups == 0u ? 0ul : ulong(groups) * ulong(j.threads) * ulong(j.vertex_bytes + 12u) + ulong(j.vertex_bytes);\n"
    "}\n"
    "kernel void pull_prep(device const PullJob *jobs [[buffer(0)]], device uchar *base [[buffer(1)]],\n"
    "                      device PullHead &head [[buffer(2)]], constant PullParams &p [[buffer(3)]],\n"
    "                      uint lane [[thread_index_in_threadgroup]]) {\n"
    "    threadgroup ulong sums[64];\n"
    "    threadgroup ulong run[2];\n"
    "    const uint tiles = (p.jobs + 63u) / 64u;\n"
    // 1: the batch's bytes, and its place.
    "    ulong mine = 0ul;\n"
    "    for (uint i = lane; i < p.jobs; i += 64u) { PullJob j = jobs[i]; mine += need_of(j, groups_of(j)); }\n"
    "    sums[lane] = mine;\n"
    "    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "    if (lane == 0u) {\n"
    "        ulong total = 0ul;\n"
    "        for (uint k = 0u; k < 64u; k++) total += sums[k];\n"
    "        uint cur = atomic_load_explicit(&head.cursor, memory_order_relaxed);\n"
    "        uint take = uint(min(total, ulong(p.ring_bytes)));\n"
    "        uint from = cur > p.ring_bytes - take ? 0u : cur;\n"
    "        atomic_store_explicit(&head.cursor, from + take, memory_order_relaxed);\n"
    "        atomic_fetch_max_explicit(&head.batch_most, take, memory_order_relaxed);\n"
    "        run[0] = 0ul;\n"
    "        run[1] = ulong(from);\n"
    "    }\n"
    "    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    // 2: each draw's place: the batch's, plus the bytes of the draws before it.
    "    for (uint t = 0u; t < tiles; t++) {\n"
    "        uint i = t * 64u + lane;\n"
    "        bool has = i < p.jobs;\n"
    "        PullJob j = jobs[has ? i : 0u];\n"
    "        uint groups = has ? groups_of(j) : 0u;\n"
    "        ulong need = has ? need_of(j, groups) : 0ul;\n"
    "        sums[lane] = need;\n"
    "        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "        for (uint step = 1u; step < 64u; step <<= 1u) {\n"
    "            ulong add = lane >= step ? sums[lane - step] : 0ul;\n"
    "            threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "            sums[lane] += add;\n"
    "            threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "        }\n"
    "        ulong end = run[0] + sums[lane];\n"
    "        ulong tile_end = run[0] + sums[63];\n"
    "        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "        if (lane == 0u) run[0] = tile_end;\n"
    "        threadgroup_barrier(mem_flags::mem_threadgroup);\n"
    "        if (!has) continue;\n"
    "        bool placed = groups != 0u && end <= ulong(p.ring_bytes);\n"
    "        if (groups == 0u) atomic_fetch_add_explicit(&head.empty, 1u, memory_order_relaxed);\n"
    "        else if (!placed) {\n"
    "            atomic_fetch_add_explicit(&head.overflows, 1u, memory_order_relaxed);\n"
    "            groups = 0u;\n"
    "        } else {\n"
    "            atomic_fetch_add_explicit(&head.draws, 1u, memory_order_relaxed);\n"
    "            atomic_fetch_add_explicit(&head.groups, groups, memory_order_relaxed);\n"
    "        }\n"
    "        uint slots = groups * j.threads;\n"
    "        uint start = placed ? uint(run[1] + end - need) : 0u;\n"
    "        uint first = (start + j.vertex_bytes - 1u) / j.vertex_bytes;\n"
    "        uint vertices_at = first * j.vertex_bytes;\n"
    "        uint indices_at = vertices_at + slots * j.vertex_bytes;\n"
    "        uint one = placed ? 1u : 0u;\n"
    "        device uint *out = (device uint *)(base + j.out_off);\n"
    "        out[0] = vertices_at; out[1] = indices_at; out[2] = first; out[3] = 0u;\n"
    "        out[4] = groups; out[5] = one; out[6] = one; out[7] = 0u;\n"
    "        out[8] = slots * 3u; out[9] = one; out[10] = indices_at / 4u; out[11] = 0u; out[12] = 0u;\n"
    "    }\n"
    "}\n";

static id<MTLComputePipelineState> pull_prep_pipeline;
static id<MTLBuffer> pull_ring_buf, pull_head_buf;
static u64 pull_untaken; // pulled draws `pull_job_for` refused, which draw nothing (under the submit lock)

// The ring, made at the first pulled draw; nil where that fails (pulled draws then draw nothing).
// WINMAC_METAL_PULL_RING_MB: its size, 256 by default.
static id<MTLBuffer> pull_ring(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *mb = getenv("WINMAC_METAL_PULL_RING_MB");
        u64 size = mb && atoi(mb) > 0 ? (u64)atoi(mb) : 256;
        if (size > 2048) size = 2048;
        // As the clamp of the mesh draws that are not pulled has it (`clamp_batch_pipeline`).
        const char *n00 = getenv("WINMAC_METAL_MESH_N00");
        MTLCompileOptions *co = [MTLCompileOptions new];
        if (n00 && atoi(n00)) co.preprocessorMacros = @{ @"MESH_N00": @1 };
        NSError *e = nil;
        id<MTLLibrary> l = [device newLibraryWithSource:[NSString stringWithUTF8String:PULL_SOURCE] options:co error:&e];
        id<MTLFunction> f = [l newFunctionWithName:@"pull_prep"];
        pull_prep_pipeline = f ? [device newComputePipelineStateWithFunction:f error:&e] : nil;
        id<MTLBuffer> ring = [device newBufferWithLength:(NSUInteger)(size << 20)
                                                 options:MTLResourceStorageModePrivate | MTLResourceHazardTrackingModeUntracked];
        id<MTLBuffer> head = [device newBufferWithLength:sizeof(struct pull_head)
                                                 options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
        if (!pull_prep_pipeline || !ring || !head) {
            fprintf(stderr, "winmac_metal: mesh pull: no %s; pulled draws draw nothing (run without WINMAC_METAL_MESH_PULL): %s\n",
                    pull_prep_pipeline ? "ring" : "prep compute", e.localizedDescription.UTF8String ?: "?");
            return;
        }
        memset(head.contents, 0, sizeof(struct pull_head));
        ring.label = @"mesh pull ring";
        make_resident(ring);
        make_resident(head);
        pull_head_buf = head;
        pull_ring_buf = ring;
        fprintf(stderr, "winmac_metal: mesh pull (WINMAC_METAL_MESH_PULL): a %llu MiB ring\n", size);
    });
    return pull_ring_buf;
}

// The pulled draws of `w[at..end]` in order. `seen` counts the K_PULL_ARGS passed and `indirects` the K_INDIRECT.
struct pull_walk { const u64 *w; u64 at, end, seen, indirects; const u64 *draw; };

// The next pulled draw's K_PULL_ARGS operands, with its draw command (from the header on) in `draw`; NULL at the end.
static const u64 *pull_next(struct pull_walk *s)
{
    const u64 *pull = NULL;
    while (s->at < s->end) {
        const u64 *c = s->w + s->at;
        u64 k = c[0] & 0xffff, l = (c[0] >> 16) & 0xffff;
        if (!l || l > s->end - s->at) break;
        s->at += l;
        if (k == K_INDIRECT && l == 17) s->indirects++;
        if (k == K_PULL_ARGS && l == 12) {
            pull = c + 1;
            s->seen++;
        } else if (k == K_RENDER_PIPELINE || k == K_END_PASS) {
            pull = NULL;
        } else if (pull && ((k == K_DRAW_MESH && l == 7) || (k == K_INDIRECT && l == 17 && c[1] == 3))) {
            s->draw = c;
            return pull;
        }
    }
    return NULL;
}

// The prep's job for a pulled draw; 0 where the bridge cannot pull it.
static int pull_job_for(const u64 *pull, const u64 *draw, u64 out_off, struct pull_job *job)
{
    if (pull[1] > PULL_ARGS_MOST || pull[4] + 8 > pull[1] || pull[5] + 8 > pull[1] || !pull[6]) return 0;
    *job = (struct pull_job){
        .threads = (uint32_t)(pull[8] * pull[9] * pull[10]), .vertex_bytes = (uint32_t)pull[7], .out_off = (uint32_t)out_off,
    };
    if ((draw[0] & 0xffff) == K_DRAW_MESH) {
        if (draw[1] > 65535 || draw[2] != 1 || draw[3] != 1) return 0;
        job->groups = (uint32_t)draw[1];
        return 1;
    }
    // One record, no count buffer.
    if (!draw[2] || draw[5] != 1 || draw[6]) return 0;
    __unsafe_unretained id<MTLBuffer> records = OBJ(draw[2]);
    job->args_gpu = records.gpuAddress + draw[3];
    return 1;
}

// The compute form's root arguments with the addresses of the draw's record and of the ring in place.
static void pull_fill_args(uint8_t *to, const u64 *pull, uint64_t record, uint64_t ring)
{
    memcpy(to, (const void *)(uintptr_t)pull[0], (size_t)pull[1]);
    memcpy(to + pull[4], &record, sizeof(record));
    memcpy(to + pull[5], &ring, sizeof(ring));
}

// What was pulled, every ten seconds.
static void pull_report(void)
{
    static u64 last_ns, last_untaken;
    static struct pull_head last;
    u64 now = now_ns();
    if (!last_ns) last_ns = now;
    if (now - last_ns < 10000000000ull) return;
    struct pull_head h = *(const struct pull_head *)pull_head_buf.contents;
    fprintf(stderr, "winmac_metal: mesh pull: %.0f s: %u draws, %u groups, %u empty, %u over the ring, %llu not taken; "
                    "largest batch so far %u of %llu MiB\n",
            (now - last_ns) / 1e9, h.draws - last.draws, h.groups - last.groups, h.empty - last.empty,
            h.overflows - last.overflows, pull_untaken - last_untaken, h.batch_most >> 20,
            (u64)pull_ring_buf.length >> 20);
    last = h;
    last_untaken = pull_untaken;
    last_ns = now;
}

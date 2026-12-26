#!/bin/sh
# WINMAC_METAL_MESH_PULL's bridge side: pulled draws must draw the groups their arguments say, from what their own compute
# form wrote, in any mix with mesh and vertex draws. Streams go through the built bridge's own submit: shaders write
# random group counts, then passes add each draw's value to a pixel of its own once per group. The ring is 1 MiB, so it
# wraps between and inside submissions. Draws the bridge cannot pull, and draws the ring has no room for, must draw
# nothing. Ends with the GPU time of 1,000 small draws each way. Needs macOS 26 on Apple silicon; no title data.
set -eu

ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mesh-pull-test.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

MINGW_CC=${WINDOWS_CC:-$(command -v x86_64-w64-mingw32-gcc || true)}
if [ -z "$MINGW_CC" ]; then
    echo "mesh-pull.sh: x86_64-w64-mingw32-gcc not found" >&2
    exit 1
fi
sh "$ROOT/tools/macos/metal-bridge.sh" "$TMP/out" "$MINGW_CC"

{
    cat <<'HDR'
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef uint64_t u64;
HDR
    sed -n '/^#define ABI /p; /^struct init_args /p; /^struct submit_args /p; /^struct wait_args /p; /^struct new_buffer_args /p; /^struct texture_args /p' "$ROOT/tools/macos/metal-bridge.sh"
    cat <<'OBJC'
enum { K_DISPATCH = 1, K_BARRIER = 2, K_PASS = 5, K_END_PASS = 6, K_RENDER_PIPELINE = 7, K_ARGS = 13, K_DRAW = 14,
       K_DRAW_MESH = 16, K_DOWNLOAD = 18, K_INDIRECT = 21, K_PULL_ARGS = 36 };
enum { SIDE = 64, CELLS = SIDE * SIDE, GROUPS = 40, DRAWS = 200 };
static NSString *const SOURCE = @"#include <metal_stdlib>\n"
"using namespace metal;\n"
"static uint work(uint v, uint n) { for (uint i = 0; i < n; i++) { v ^= v << 13; v ^= v >> 17; v ^= v << 5; } return v; }\n"
"static float2 corner(uint cell, uint k) {\n"
"    float2 at = float2(cell % 64, cell / 64) + 0.5 + (k == 0 ? float2(-0.45, -0.45) : k == 1 ? float2(0.45, -0.45) : float2(0, 0.45));\n"
"    return float2(at.x / 32 - 1, 1 - at.y / 32);\n"
"}\n"
"struct Make { device uint *args; device uint *want; uint seed, slow, n00, pad; };\n"
"kernel void make(constant Make &a [[buffer(2)]]) {\n"
"    uint v = work(a.seed, a.slow) * 1664525u + 1013904223u, n = 1 + (v >> 8) % 40, kind = (v >> 24) % 8;\n"
"    a.args[0] = kind == 0 ? 0 : n; a.args[1] = a.args[2] = kind < 2 ? 0 : 1;\n"
"    *a.want = kind == 0 || (kind == 1 && !a.n00) ? 0 : n;\n"
"}\n"
"struct Pull { device const uint *record; device uchar *ring; uint cell; float value; uint slow, stride; };\n"
"kernel void pulled(constant Pull &a [[buffer(2)]], uint g [[threadgroup_position_in_grid]], uint t [[thread_index_in_threadgroup]]) {\n"
"    uint slot = g * 3 + t, first = a.record[2] + g * 3;\n"
"    device float *v = (device float *)(a.ring + a.record[0] + slot * a.stride);\n"
"    device uint *i = (device uint *)(a.ring + a.record[1] + slot * 12);\n"
"    float2 p = corner(a.cell, t);\n"
"    v[0] = p.x; v[1] = p.y; v[2] = work(slot + 1, a.slow) ? a.value : 0;\n"
"    i[0] = first; i[1] = first + (t == 0 ? 1 : 0); i[2] = first + (t == 0 ? 2 : 0);\n"
"}\n"
"struct V { float4 at [[position]]; float value [[flat]]; };\n"
"static V fetch(device const uchar *ring, uint i, uint stride) {\n"
"    device const float *v = (device const float *)(ring + i * stride);\n"
"    return { float4(v[0], v[1], 0, 1), v[2] };\n"
"}\n"
"struct Ring { device const uchar *ring; };\n"
"vertex V fetch16(constant Ring &a [[buffer(2)]], uint i [[vertex_id]]) { return fetch(a.ring, i, 16); }\n"
"vertex V fetch28(constant Ring &a [[buffer(2)]], uint i [[vertex_id]]) { return fetch(a.ring, i, 28); }\n"
"struct Plain { uint cell; float value; };\n"
"vertex V plain(constant Plain &a [[buffer(2)]], uint i [[vertex_id]]) { return { float4(corner(a.cell, i % 3), 0, 1), a.value }; }\n"
"[[mesh]] void meshed(mesh<V, void, 3, 1, topology::triangle> m, constant Plain &a [[buffer(2)]], uint t [[thread_index_in_threadgroup]]) {\n"
"    m.set_vertex(t, { float4(corner(a.cell, t), 0, 1), a.value });\n"
"    m.set_index(t, t);\n"
"    if (t == 0) m.set_primitive_count(1);\n"
"}\n"
"fragment float4 add(V v [[stage_in]]) { return float4(v.value); }\n";
struct make { u64 args, want; uint32_t seed, slow, n00, pad; };
struct pull { u64 record, ring; uint32_t cell; float value; uint32_t slow, stride; };
struct plain { uint32_t cell; float value; };

static uint32_t (**calls)(void *);
static u64 stream[1 << 18], words, random_state = 88172645463325252ull;
static uint8_t arguments[1 << 22];
static size_t used;
static u64 make_pipeline, pull_compute, pull_render[2], mesh_render, plain_render, target;
static struct new_buffer_args args, want, seen;

static uint32_t roll(uint32_t n)
{
    random_state ^= random_state << 13; random_state ^= random_state >> 7; random_state ^= random_state << 17;
    return (uint32_t)((random_state >> 11) % n);
}
static u64 keep(const void *bytes, size_t n)
{
    if (used + n + 16 > sizeof arguments) abort();
    memcpy(arguments + used, bytes, n);
    u64 at = (u64)(uintptr_t)(arguments + used);
    used += (n + 15) & ~15ull;
    return at;
}
static void put(u64 kind, const u64 *operands, u64 n)
{
    if (words + n + 1 > sizeof stream / 8) abort();
    stream[words++] = kind | (n + 1) << 16;
    for (u64 i = 0; i < n; i++) stream[words++] = operands[i];
}
static void barrier(void) { put(K_BARRIER, NULL, 0); }
static void begin(int clear)
{
    u64 o[52] = { target, 0, (u64)clear };
    o[48] = SIDE; o[49] = SIDE; o[50] = 1; o[51] = 1;
    put(K_PASS, o, 52);
}
static void end(void) { put(K_END_PASS, NULL, 0); }
static void run(void)
{
    struct submit_args s = { .stream = (u64)(uintptr_t)stream, .words = words };
    if (calls[7](&s) || !s.ok) { fprintf(stderr, "submit refused at word %llu\n", s.bad); exit(3); }
    struct wait_args w = { .serial = s.serial, .timeout_ms = 20000 };
    if (calls[8](&w) || w.done < s.serial) { fprintf(stderr, "the GPU did not finish\n"); exit(3); }
    words = 0;
    used = 0;
}
static void run_and_read(void)
{
    barrier();
    put(K_DOWNLOAD, (u64[]){ target, 0, 0, 0, 0, 0, SIDE, SIDE, 1, seen.handle, 0, SIDE * 4, CELLS * 4 }, 13);
    run();
}
static struct new_buffer_args buffer(u64 len)
{
    struct new_buffer_args b = { .len = len };
    if (calls[16](&b) || !b.ok) { fprintf(stderr, "no buffer\n"); exit(3); }
    return b;
}

enum kind { PULLED, PULLED_INDIRECT, MESH, MESH_INDIRECT, PLAIN, REFUSED, KINDS };
static const char *const NAMES[KINDS] = { "pulled", "pulled indirect", "mesh", "mesh indirect", "vertex", "refused" };
struct draw { enum kind kind; uint32_t groups, slow, wide; float value; };

static void draw(uint32_t cell, const struct draw *d)
{
    const int pulls = d->kind == PULLED || d->kind == PULLED_INDIRECT || d->kind == REFUSED;
    put(K_RENDER_PIPELINE, (u64[]){ pulls ? pull_render[d->wide] : d->kind == PLAIN ? plain_render : mesh_render, 0 }, 2);
    if (pulls) {
        struct pull a = { 0, 0, cell, d->value, d->slow, d->wide ? 28 : 16 };
        put(K_PULL_ARGS, (u64[]){ keep(&a, sizeof a), sizeof a, 0, 0, 0, 8, pull_compute, a.stride, 3, 1, 1 }, 11);
    } else {
        struct plain a = { cell, d->value };
        put(K_ARGS, (u64[]){ d->kind == PLAIN ? 0 : 2, keep(&a, sizeof a), sizeof a, 0, 0 }, 5);
    }
    if (d->kind == PLAIN) put(K_DRAW, (u64[]){ 3, 0, 3 * d->groups, 1, 0 }, 5);
    else if (d->kind == PULLED_INDIRECT || d->kind == MESH_INDIRECT)
        put(K_INDIRECT, (u64[]){ 3, args.handle, cell * 16, 12, 1, 0, 0, 65535, 3, 1, 1, 0, 0, 0, 0, 0 }, 16);
    else put(K_DRAW_MESH, (u64[]){ d->groups, d->kind == REFUSED ? 2 : 1, 1, 3, 1, 1 }, 6);
}

static u64 pipeline(id<MTLDevice> device, id<MTLLibrary> library, NSString *vertex, NSString *mesh)
{
    NSError *error = nil;
    id<MTLRenderPipelineState> made;
    MTLRenderPipelineColorAttachmentDescriptor *c;
    if (mesh) {
        MTLMeshRenderPipelineDescriptor *d = [MTLMeshRenderPipelineDescriptor new];
        d.meshFunction = [library newFunctionWithName:mesh];
        d.fragmentFunction = [library newFunctionWithName:@"add"];
        c = d.colorAttachments[0];
        c.pixelFormat = MTLPixelFormatR32Float; c.blendingEnabled = YES;
        c.sourceRGBBlendFactor = c.destinationRGBBlendFactor = MTLBlendFactorOne;
        made = [device newRenderPipelineStateWithMeshDescriptor:d options:MTLPipelineOptionNone reflection:nil error:&error];
    } else {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [library newFunctionWithName:vertex];
        d.fragmentFunction = [library newFunctionWithName:@"add"];
        c = d.colorAttachments[0];
        c.pixelFormat = MTLPixelFormatR32Float; c.blendingEnabled = YES;
        c.sourceRGBBlendFactor = c.destinationRGBBlendFactor = MTLBlendFactorOne;
        made = [device newRenderPipelineStateWithDescriptor:d error:&error];
    }
    if (!made) { NSLog(@"%@", error); exit(2); }
    return (u64)(uintptr_t)CFBridgingRetain(made);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        void *lib = argc == 2 ? dlopen(argv[1], RTLD_NOW | RTLD_LOCAL) : NULL;
        calls = lib ? dlsym(lib, "__wine_unix_call_funcs") : NULL;
        if (!calls) { fprintf(stderr, "no bridge: %s\n", dlerror()); return 2; }
        _Atomic u64 done = 0, errors = 0, gpu_ns = 0;
        struct init_args init = { .abi = ABI, .completion = (u64)(uintptr_t)&done, .errors = (u64)(uintptr_t)&errors, .gpu_ns = (u64)(uintptr_t)&gpu_ns, .flags = 1 };
        if (calls[0](&init) || !init.ok) { fprintf(stderr, "init: %s\n", init.err); return 2; }

        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        NSError *error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:SOURCE options:nil error:&error];
        if (!library) { NSLog(@"%@", error); return 2; }
        id<MTLComputePipelineState> c = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"make"] error:&error];
        id<MTLComputePipelineState> p = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"pulled"] error:&error];
        if (!c || !p) { NSLog(@"%@", error); return 2; }
        make_pipeline = (u64)(uintptr_t)CFBridgingRetain(c);
        pull_compute = (u64)(uintptr_t)CFBridgingRetain(p);
        pull_render[0] = pipeline(device, library, @"fetch16", nil);
        pull_render[1] = pipeline(device, library, @"fetch28", nil);
        plain_render = pipeline(device, library, @"plain", nil);
        mesh_render = pipeline(device, library, nil, @"meshed");
        struct texture_args t = { .type = MTLTextureType2D, .format = MTLPixelFormatR32Float, .width = SIDE, .height = SIDE, .depth = 1,
                                  .layers = 1, .levels = 1, .samples = 1, .usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead,
                                  .storage = MTLStorageModePrivate };
        if (calls[9](&t) || !t.ok) { fprintf(stderr, "no texture\n"); return 2; }
        target = t.handle;
        args = buffer(CELLS * 16); want = buffer(CELLS * 4); seen = buffer(CELLS * 4);
        const uint32_t *wanted = (const uint32_t *)(uintptr_t)want.cpu;
        const float *got = (const float *)(uintptr_t)seen.cpu;
        const char *n00 = getenv("WINMAC_METAL_MESH_N00");

        static struct draw draws[CELLS];
        u64 checked[KINDS] = {0}, wrong = 0;
        for (int round = 0; round < 300 && !wrong; round++) {
            const uint32_t most = round < 6 ? 4u << round : DRAWS;
            const int slow = round % 3;
            uint32_t n = 0;
            while (n < most) {
                // A run of passes: the arguments of all its draws are written first, so nothing keeps the passes apart.
                const uint32_t passes = 1 + roll(4), from = n;
                uint32_t ends[4];
                for (uint32_t k = 0; k < passes; k++) {
                    for (uint32_t batch = 1 + roll(12); batch && n < most; batch--, n++)
                        draws[n] = (struct draw){ roll(10) ? roll(REFUSED) : REFUSED, 1 + roll(GROUPS), slow ? roll(slow == 2 ? 4000 : 100) : 0, roll(2), 1 + roll(1000) };
                    ends[k] = n;
                }
                for (uint32_t i = from; i < n; i++) {
                    if (draws[i].kind != PULLED_INDIRECT && draws[i].kind != MESH_INDIRECT) continue;
                    struct make m = { args.gpu + i * 16, want.gpu + i * 4, roll(1u << 30) + 1, slow == 2 && !roll(4) ? roll(20000) : 0, n00 && atoi(n00), 0 };
                    put(K_DISPATCH, (u64[]){ make_pipeline, 0, 0, keep(&m, sizeof m), sizeof m, 1, 1, 1, 1, 1, 1 }, 11);
                }
                barrier();
                for (uint32_t k = 0, i = from; k < passes; k++) {
                    begin(i == 0 && k == 0);
                    for (; i < ends[k]; i++) draw(i, &draws[i]);
                    end();
                    if (!roll(3)) barrier();
                }
            }
            run_and_read();
            for (uint32_t i = 0; i < n; i++) {
                const struct draw *d = &draws[i];
                const uint32_t groups = d->kind == REFUSED ? 0 : d->kind == PULLED_INDIRECT || d->kind == MESH_INDIRECT ? wanted[i] : d->groups;
                checked[d->kind]++;
                if (got[i] != groups * d->value && wrong++ < 8)
                    fprintf(stderr, "round %d, draw %u of %u (%s): %g, not %u groups of %g\n", round, i, n, NAMES[d->kind], got[i], groups, d->value);
            }
        }
        if (wrong || atomic_load(&errors)) {
            fprintf(stderr, "%llu draws were wrong, %llu GPU errors\n", wrong, atomic_load(&errors));
            return 1;
        }

        // The second draw is larger than the ring: it and the one behind it draw nothing, and the next submission is whole.
        for (int round = 0; round < 2; round++) {
            begin(1);
            for (uint32_t i = 0; i < 3; i++) draw(i, &(struct draw){ PULLED, i == 1 && !round ? 65535 : 20, 0, 0, 3 });
            end();
            run_and_read();
            const float rest = round ? 60 : 0;
            if (got[0] != 60 || got[1] != rest || got[2] != rest) {
                fprintf(stderr, "over the ring, submission %d: %g %g %g, not 60 %g %g\n", round, got[0], got[1], got[2], rest, rest);
                return 1;
            }
        }

        double least[2] = { 1e9, 1e9 };
        for (int round = 0; round < 40; round++) {
            const int mesh = round & 1;
            begin(1);
            for (uint32_t i = 0; i < 1000; i++) draw(i, &(struct draw){ mesh ? MESH : PULLED, 10, 0, 0, 1 });
            end();
            const u64 before = atomic_load(&gpu_ns);
            run();
            for (int i = 0; i < 1000 && atomic_load(&gpu_ns) == before; i++) usleep(100);
            least[mesh] = fmin(least[mesh], (atomic_load(&gpu_ns) - before) / 1e6);
        }
        if (atomic_load(&errors)) { fprintf(stderr, "%llu GPU errors\n", atomic_load(&errors)); return 1; }
        printf("draws right:");
        for (int k = 0; k < KINDS; k++) printf(" %llu %s%s", checked[k], NAMES[k], k + 1 < KINDS ? "," : "");
        printf("; 1,000 draws of 10 groups take %.2f ms pulled, %.2f ms as mesh draws (%s)\n", least[0], least[1], init.name);
        return 0;
    }
}
OBJC
} > "$TMP/pull.m"
/usr/bin/clang -arch arm64 -mmacosx-version-min=15.0 -O2 -fobjc-arc -Wall -framework Foundation -framework Metal "$TMP/pull.m" -o "$TMP/pull"

for setting in WINMAC_MTL4_HOIST_DRAW_CLAMPS=1 WINMAC_MTL4_HOIST_DRAW_CLAMPS=0 WINMAC_METAL_MESH_N00=1; do
    env WINMAC_METAL4_CMD=1 WINMAC_METAL_SERIAL_COMPUTE=0 WINMAC_METAL_GPU_TIMES=1 WINMAC_METAL_NO_CACHE=1 \
        WINMAC_METAL_PULL_RING_MB=1 "$setting" \
        "$TMP/pull" "$TMP/out/arm64-unix/winmac_metal.dylib" > "$TMP/log" 2>&1 || {
        cat "$TMP/log"
        echo "mesh-pull.sh: failed with $setting" >&2
        exit 1
    }
    grep -q 'Metal 4 command path active' "$TMP/log"
    if grep -qE 'mtl4 .* failed|MTL4CommandQueueError' "$TMP/log"; then
        cat "$TMP/log"
        exit 1
    fi
    printf '%s: ' "$setting"
    grep 'draws right' "$TMP/log"
done

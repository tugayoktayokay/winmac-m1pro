// The MetalFX temporal scaler preparation, cache keys and output textures, moved verbatim out of
// tools/macos/metal-bridge.sh to keep it under the asset policy's 512 KiB limit. Included at the same point.

static int mfx_temporal_allowed(void)
{
    static _Atomic int known = -1;
    int v = atomic_load(&known);
    if (v < 0) {
        uint32_t flags = 0;
        int ok = csops(getpid(), 0, &flags, sizeof(flags)) == 0 && (flags & 0x1u) != 0;
        int expect = -1;
        if (atomic_compare_exchange_strong(&known, &expect, ok) && !ok)
            fprintf(stderr, "winmac_metal: MetalFX temporal upscaling is off and spatial is used: this process has no valid code signature, "
                            "so the Neural Engine refuses the temporal scaler and the GPU would time out. The title still jitters its frames for temporal, "
                            "so the image shimmers. Sign Wine's loader (codesign -f -s - target/wine-cx/lib/wine/x86_64-unix/wine), or set WINMAC_FIDELITYFX_METALFX=spatial for a steady image.\n");
        v = ok;
    }
    return v;
}

static MTLFXTemporalScalerDescriptor *mfx_descriptor(struct mfx_temporal_key key)
{
    MTLFXTemporalScalerDescriptor *desc = [MTLFXTemporalScalerDescriptor new];
    desc.colorTextureFormat = key.color_fmt;
    desc.depthTextureFormat = key.depth_fmt;
    desc.motionTextureFormat = key.motion_fmt;
    desc.outputTextureFormat = MTLPixelFormatRGBA16Float;
    desc.inputWidth = key.in_w;
    desc.inputHeight = key.in_h;
    desc.outputWidth = key.out_w;
    desc.outputHeight = key.out_h;
    desc.autoExposureEnabled = (key.cfg_flags & 1) != 0;
    desc.requiresSynchronousInitialization = YES;
    if (key.cfg_flags & 8) {
        desc.inputContentPropertiesEnabled = YES;
        float min_s = [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:device];
        float max_s = [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:device];
        desc.inputContentMinScale = min_s > 1.0f ? min_s : 1.0f;
        desc.inputContentMaxScale = max_s < 3.0f ? max_s : 3.0f;
    }
    if (key.cfg_flags & 16) {
        desc.reactiveMaskTextureEnabled = YES;
        desc.reactiveMaskTextureFormat = key.reactive_fmt;
    }
    if ((key.cfg_flags & 2) && [desc respondsToSelector:@selector(setOutputResolutionMotionVectorsEnabled:)])
        ((void (*)(id, SEL, BOOL))objc_msgSend)(desc, @selector(setOutputResolutionMotionVectorsEnabled:), YES);
    if ((key.cfg_flags & 4) && [desc respondsToSelector:@selector(setJitteredMotionVectorsEnabled:)])
        ((void (*)(id, SEL, BOOL))objc_msgSend)(desc, @selector(setJitteredMotionVectorsEnabled:), YES);
    return desc;
}

static int mfx_hint(const char *hint, struct mfx_temporal_key *key)
{
    unsigned width, height, out_width, out_height;
    char extra;
    if (!hint || hint[strspn(hint, "0123456789x,")] ||
        sscanf(hint, "%4ux%4u,%4ux%4u%c", &width, &height, &out_width, &out_height, &extra) != 4 ||
        !width || !height || width > out_width || height > out_height ||
        out_width > 4096 || out_height > 4096) return 0;
    *key = (struct mfx_temporal_key){
        .color_fmt = MTLPixelFormatRGBA16Float, .depth_fmt = MTLPixelFormatDepth32Float_Stencil8,
        .motion_fmt = MTLPixelFormatRG16Float, .in_w = width, .in_h = height,
        .out_w = out_width, .out_h = out_height
    };
    return 1;
}

static pthread_mutex_t prewarm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t prewarm_done = PTHREAD_COND_INITIALIZER;
static id<MTLFXTemporalScaler> prewarmed;
static struct mfx_temporal_key prewarm_key;
static id<MTLDevice> prewarm_device;
static int prewarm_consumed, prewarm_making;

// The temporal scaler the title's upscale last had made, kept beside the shader cache: the next start makes the same
// one in the background at its first present (the menus), so the first upscale in the world does not wait the
// 0.5 to 1 s its making takes with the submit lock held. A key that no longer fits (another output or render size)
// is simply not used, and the upscale makes its own as before.
static NSString *mfx_key_path(void)
{
    return archive_root ? [archive_root stringByAppendingPathComponent:@"temporal-scaler.key"] : nil;
}

static void mfx_remember(struct mfx_temporal_key key)
{
    NSString *path = mfx_key_path();
    if (!path) return;
    NSData *now = [NSData dataWithBytes:&key length:sizeof(key)];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        if (![[NSData dataWithContentsOfFile:path] isEqualToData:now]) [now writeToFile:path atomically:YES];
    });
}

static int mfx_remembered(struct mfx_temporal_key *key)
{
    NSString *path = mfx_key_path();
    NSData *kept = path ? [NSData dataWithContentsOfFile:path] : nil;
    if (kept.length != sizeof(*key)) return 0;
    memcpy(key, kept.bytes, sizeof(*key));
    return key->in_w && key->in_h && key->in_w <= key->out_w && key->in_h <= key->out_h
        && key->out_w <= 8192 && key->out_h <= 8192 && key->cfg_flags < 32;
}

// WINMAC_METALFX_PREWARM: a size pair makes that scaler; 0 makes none; unset (or anything else) makes the one
// remembered from the last start.
static void mfx_prepare(struct mfx_temporal_key key, int remembered)
{
    id<MTLDevice> selected = device;
    pthread_mutex_lock(&prewarm_lock);
    if (prewarm_making) {
        pthread_mutex_unlock(&prewarm_lock);
        return;
    }
    prewarm_consumed = 0;
    prewarm_making = 1;
    prewarm_key = key;
    pthread_mutex_unlock(&prewarm_lock);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            u64 began = now_ns();
            id<MTLFXTemporalScaler> ready = [mfx_descriptor(key) newTemporalScalerWithDevice:selected];
            pthread_mutex_lock(&prewarm_lock);
            if (ready && !prewarm_consumed) {
                prewarmed = ready;
                prewarm_device = selected;
            }
            prewarm_making = 0;
            pthread_cond_broadcast(&prewarm_done);
            pthread_mutex_unlock(&prewarm_lock);
            fprintf(stderr, "winmac_metal: MetalFX temporal scaler %lux%lu -> %lux%lu %s in the background in %.0f ms%s\n",
                    (unsigned long)key.in_w, (unsigned long)key.in_h, (unsigned long)key.out_w, (unsigned long)key.out_h,
                    ready ? "made" : "not made", (double)(now_ns() - began) / 1e6,
                    remembered ? " (the last start's)" : "");
        }
    });
}

static void mfx_prewarm(void)
{
    struct mfx_temporal_key key;
    const char *mode = getenv("WINMAC_FIDELITYFX_METALFX");
    const char *hint = getenv("WINMAC_METALFX_PREWARM");
    if (hint && !strcmp(hint, "0")) return;
    if (!mode || strcmp(mode, "temporal") || !mfx_temporal_allowed() ||
        ![MTLFXTemporalScalerDescriptor supportsDevice:device]) return;
    int remembered = 0;
    if (!mfx_hint(hint, &key)) {
        if (!mfx_remembered(&key)) return;
        remembered = 1;
    }
    mfx_prepare(key, remembered);
}

// Measured on M5 Pro only. Prepare the other balanced-path tier while
// gameplay continues.
static void mfx_next_size(struct mfx_temporal_key key)
{
    const char *budget = getenv("WINMAC_FRAME_BUDGET");
    const char *hint = getenv("WINMAC_METALFX_PREWARM");
    int adaptive = budget && !strcmp(budget, "adaptive") && key.out_w == 1920 && key.out_h == 1080;
    // Launch at balanced even if the previous session ended at half size.
    if (!adaptive || key.in_w != 960 || key.in_h != 544) mfx_remember(key);
    if (!adaptive || (hint && !strcmp(hint, "0"))) return;
    if (key.in_w == 1120 && key.in_h == 624) {
        key.in_w = 960;
        key.in_h = 544;
    } else if (key.in_w == 960 && key.in_h == 544) {
        key.in_w = 1120;
        key.in_h = 624;
    } else return;
    mfx_prepare(key, 0);
}

static id<MTLFXTemporalScaler> mfx_take_prewarmed(struct mfx_temporal_key want)
{
    pthread_mutex_lock(&prewarm_lock);
    // The one being made is the one wanted: the rest of its making is shorter than making a second beside it.
    while (prewarm_making && !prewarm_consumed && !memcmp(&prewarm_key, &want, sizeof(want)))
        pthread_cond_wait(&prewarm_done, &prewarm_lock);
    prewarm_consumed = 1;
    id<MTLFXTemporalScaler> ready = prewarmed;
    int match = ready && prewarm_device == device && !memcmp(&prewarm_key, &want, sizeof(want));
    prewarmed = nil;
    prewarm_device = nil;
    pthread_mutex_unlock(&prewarm_lock);
    if (match) fprintf(stderr, "winmac_metal: reusing prewarmed MetalFX temporal scaler\n");
    return match ? ready : nil;
}

static id<MTLTexture> ensure_mfx_out(NSUInteger w, NSUInteger h, MTLTextureUsage req_usage, NSMutableArray *cb_retain)
{
    MTLTextureUsage need = req_usage | MTLTextureUsageShaderRead;
    if (mfx_out && mfx_out_w == w && mfx_out_h == h && (mfx_out_usage & need) == need) return mfx_out;
    if (mfx_out) {
        [cb_retain addObject:mfx_out];
        defer_unresident(mfx_out);
        mfx_out = nil;
    }
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                 width:w height:h mipmapped:NO];
    d.storageMode = MTLStorageModePrivate;
    d.hazardTrackingMode = MTLHazardTrackingModeUntracked;
    d.usage = need;
    mfx_out = [device newTextureWithDescriptor:d];
    if (mfx_out) {
        make_resident(mfx_out);
        mfx_out_w = w;
        mfx_out_h = h;
        mfx_out_usage = need;
    }
    return mfx_out;
}

static id<MTLTexture> ensure_mfx_exp(void)
{
    if (mfx_exp) return mfx_exp;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR16Float
                                                                                 width:1 height:1 mipmapped:NO];
    d.storageMode = MTLStorageModePrivate;
    d.hazardTrackingMode = MTLHazardTrackingModeUntracked;
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    mfx_exp = [device newTextureWithDescriptor:d];
    if (mfx_exp) make_resident(mfx_exp);
    return mfx_exp;
}

// A 1x1 R16Float exposure texture holding 1.0h. MetalFX's autoExposureEnabled
// writes an all-zero black frame whenever the HDR color input contains any
// +Inf texel; passing a constant 1.0 exposure texture avoids that blackout.
// WINMAC_METALFX_EXPOSURE=<0.01..100> holds another value in its place: the scaler weighs bright against dark by it.
// At 1 a bright sign behind moving leaves loses most of its light and what is left swings from frame to frame, which
// the title's bloom turns into a pulsing halo; at 0.03 it keeps its light. Very bright edges get harder.
static float mfx_held_exposure(void)
{
    const char *e = getenv("WINMAC_METALFX_EXPOSURE");
    float v = e && e[0] ? strtof(e, NULL) : 1.0f;
    return v >= 0.01f && v <= 100.0f ? v : 1.0f;
}

static id<MTLTexture> ensure_mfx_unit_exp(void)
{
    if (mfx_unit_exp) return mfx_unit_exp;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR16Float
                                                                                 width:1 height:1 mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.hazardTrackingMode = MTLHazardTrackingModeUntracked;
    d.usage = MTLTextureUsageShaderRead;
    mfx_unit_exp = [device newTextureWithDescriptor:d];
    if (mfx_unit_exp) {
        float v = mfx_held_exposure();
        _Float16 h = (_Float16)v;
        [mfx_unit_exp replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&h bytesPerRow:2];
        make_resident(mfx_unit_exp);
        if (v != 1.0f) fprintf(stderr, "winmac_metal: MetalFX exposure held at %.3g (WINMAC_METALFX_EXPOSURE)\n", v);
    }
    return mfx_unit_exp;
}

struct clear_uav_args { uint32_t v[4]; uint32_t x0, y0, w, h, slices, channels; };


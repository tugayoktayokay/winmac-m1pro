// SPDX-License-Identifier: GPL-3.0-or-later
// SILVEX_PICTURE=<file.jpg>: now and then, one finished picture of the game (without counters or panels) for Silvex's
// Play page. It is copied after the GPU has shown it, on a queue of its own, and packed at low priority. The file never
// leaves the Mac. SILVEX_PICTURE_SECONDS=<n> changes the time between two (90; the first comes after 45).
static const char *silvex_picture_file(void)
{
    static const char *file = (const char *)1;
    if (file == (const char *)1) { file = getenv("SILVEX_PICTURE"); if (file && file[0] != '/') file = NULL; }
    return file;
}

// Under the submit lock, once per shown frame.
static int silvex_picture_due(void)
{
    static u64 next, every;
    if (!silvex_picture_file()) return 0;
    u64 now = now_ns();
    if (!next) {
        const char *e = getenv("SILVEX_PICTURE_SECONDS");
        int n = e ? atoi(e) : 0;
        every = (u64)(n >= 2 && n <= 3600 ? n : 90) * 1000000000ull;
        next = now + (n >= 2 ? every : 45ull * 1000000000ull);
        return 0;
    }
    if (now < next) return 0;
    next = now + every;
    static int told;
    if (!told++) fprintf(stderr, "winmac_metal: keeping a picture of the game in %s\n", silvex_picture_file());
    return 1;
}


static void silvex_picture_write(id<MTLBuffer> copy, MTLPixelFormat format, size_t w, size_t h, size_t row)
{
    @autoreleasepool {
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:(NSInteger)w pixelsHigh:(NSInteger)h
            bitsPerSample:8 samplesPerPixel:3 hasAlpha:NO isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:(NSInteger)(w * 3) bitsPerPixel:24];
        uint8_t *out = rep.bitmapData;
        if (!out) return;
        u64 light = 0;
        for (size_t y = 0; y < h; y++) {
            const uint8_t *in = (const uint8_t *)copy.contents + y * row;
            uint8_t *to = out + y * w * 3;
            for (size_t x = 0; x < w; x++, to += 3) {
                if (format == MTLPixelFormatRGB10A2Unorm || format == MTLPixelFormatBGR10A2Unorm) {
                    uint32_t v = ((const uint32_t *)in)[x];
                    uint8_t a = (uint8_t)((v & 1023) >> 2), c = (uint8_t)((v >> 20 & 1023) >> 2);
                    to[1] = (uint8_t)((v >> 10 & 1023) >> 2);
                    to[0] = format == MTLPixelFormatRGB10A2Unorm ? a : c;
                    to[2] = format == MTLPixelFormatRGB10A2Unorm ? c : a;
                } else {
                    int bgra = format == MTLPixelFormatBGRA8Unorm || format == MTLPixelFormatBGRA8Unorm_sRGB;
                    to[0] = in[x * 4 + (bgra ? 2 : 0)]; to[1] = in[x * 4 + 1]; to[2] = in[x * 4 + (bgra ? 0 : 2)];
                }
                light += to[1];
            }
        }
        // A loading screen that is nearly black says nothing: the picture from before stays.
        if (light < (u64)w * h * 10) return;
        // The black bars of a film scene are not part of the picture.
        size_t top = 0, bottom = h;
        #define DARK(y) ({ int dark = 1; for (size_t x = 0; x < w * 3 && dark; x += 9) dark = out[(y) * w * 3 + x] < 14; dark; })
        while (top < h / 4 && DARK(top)) top++;
        while (bottom > h - h / 4 && DARK(bottom - 1)) bottom--;
        #undef DARK
        if (top || bottom < h) {
            NSBitmapImageRep *cut = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:(NSInteger)w pixelsHigh:(NSInteger)(bottom - top)
                bitsPerSample:8 samplesPerPixel:3 hasAlpha:NO isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:(NSInteger)(w * 3) bitsPerPixel:24];
            if (cut.bitmapData) { memcpy(cut.bitmapData, out + top * w * 3, (bottom - top) * w * 3); rep = cut; }
        }
        NSData *data = [rep representationUsingType:NSBitmapImageFileTypeJPEG properties:@{NSImageCompressionFactor: @0.86}];
        NSError *error = nil;
        static int told;
        if (![data writeToFile:[NSString stringWithUTF8String:silvex_picture_file()] options:NSDataWritingAtomic error:&error] && !told++)
            fprintf(stderr, "winmac_metal: the picture could not be saved: %s\n", error.localizedDescription.UTF8String ?: "no data");
    }
}

// `picture` has just been shown. The title may draw into it again one or two frames later, and this copy takes well
// under a millisecond.
static void silvex_picture(id<MTLTexture> picture)
{
    static id<MTLCommandQueue> queue;
    static _Atomic int busy;
    MTLPixelFormat format = picture.pixelFormat;
    size_t w = picture.width, h = picture.height, row = (w * 4 + 255) & ~(size_t)255;
    if (format != MTLPixelFormatRGB10A2Unorm && format != MTLPixelFormatBGR10A2Unorm && format != MTLPixelFormatBGRA8Unorm &&
        format != MTLPixelFormatBGRA8Unorm_sRGB && format != MTLPixelFormatRGBA8Unorm && format != MTLPixelFormatRGBA8Unorm_sRGB) {
        static int said;
        if (!said++) fprintf(stderr, "winmac_metal: SILVEX_PICTURE: no picture from pixel format %lu\n", (unsigned long)format);
        return;
    }
    if (atomic_exchange(&busy, 1)) return;
    if (!queue) queue = [device newCommandQueue];
    id<MTLBuffer> copy = [device newBufferWithLength:row * h options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> commands = copy ? [queue commandBuffer] : nil;
    if (!commands) { atomic_store(&busy, 0); return; }
    id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
    [blit copyFromTexture:picture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                 toBuffer:copy destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row * h];
    [blit endEncoding];
    [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
        int good = done.status == MTLCommandBufferStatusCompleted;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_BACKGROUND, 0), ^{
            if (good) silvex_picture_write(copy, format, w, h, row);
            atomic_store(&busy, 0);
        });
    }];
    [commands commit];
}

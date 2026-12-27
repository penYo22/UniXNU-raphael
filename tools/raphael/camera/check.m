/* Query camera visibility and video inputs without opening a capture session. */
#include <dlfcn.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

@interface CameraCheckAPI
+ (id)stringWithUTF8String:(const char *)value;
+ (id)dictionaryWithContentsOfFile:(id)path;
- (BOOL)isKindOfClass:(Class)cls;
- (BOOL)isEqual:(id)value;
- (id)objectForKey:(id)key;
- (id)objectAtIndex:(unsigned long)index;
- (id)allValues;
- (unsigned long)count;
- (BOOL)containsObject:(id)obj;
- (BOOL)boolValue;
+ (id)applicationProxyForIdentifier:(id)identifier;
- (id)appTags;
- (id)bundleIdentifier;
- (BOOL)isInstalled;
- (BOOL)isRestricted;
+ (id)devicesWithMediaType:(id)type;
+ (id)defaultDeviceWithMediaType:(id)type;
- (long)position;
- (BOOL)isConnected;
@end

static id str(const char *value) { return [objc_getClass("NSString") stringWithUTF8String:value]; }
static int responds(id obj, SEL sel) { return obj && class_getInstanceMethod(object_getClass(obj), sel); }

static int contains_camera(id obj, unsigned level) {
    if (!obj || level > 12) return 0;
    if ([obj isKindOfClass:objc_getClass("NSString")]) return [obj isEqual:str("com.apple.camera")];
    if ([obj isKindOfClass:objc_getClass("NSDictionary")]) obj = [obj allValues];
    if ([obj isKindOfClass:objc_getClass("NSArray")]) {
        for (unsigned long i = 0; i < [obj count]; i++)
            if (contains_camera([obj objectAtIndex:i], level + 1)) return 1;
    }
    return 0;
}

static void visibility(void) {
    id state = [objc_getClass("NSDictionary") dictionaryWithContentsOfFile:
        str("/private/var/mobile/Library/SpringBoard/IconState.plist")];
    id pages = [state objectForKey:str("iconLists")];
    int page = -1;
    if ([pages isKindOfClass:objc_getClass("NSArray")]) {
        page = 0;
        for (unsigned long i = 0; i < [pages count]; i++) {
            if (contains_camera([pages objectAtIndex:i], 0)) { page = (int)i + 1; break; }
        }
    }
    printf("camera_icon_state=%d camera_page=%d\n", state ? contains_camera(state, 0) : -1, page);

    void *mg = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_NOW);
    id (*answer)(id) = mg ? dlsym(mg, "MGCopyAnswer") : NULL;
    const char *keys[] = {"still-camera", "video-camera", "front-facing-camera", "arm64"};
    for (size_t i = 0; i < sizeof(keys)/sizeof(*keys); i++) {
        id result = answer ? answer(str(keys[i])) : nil;
        printf("gestalt_%s=%d\n", keys[i], responds(result, @selector(boolValue)) ? [result boolValue] : -1);
    }
    dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
    Class proxy = objc_getClass("LSApplicationProxy");
    id bundle = str("com.apple.camera");
    id app = responds(proxy, @selector(applicationProxyForIdentifier:)) ? [proxy applicationProxyForIdentifier:bundle] : nil;
    id tags = responds(app, @selector(appTags)) ? [app appTags] : nil;
    printf("ls_camera=%d installed=%d restricted=%d ls_still_camera_tag=%d\n",
           responds(app, @selector(bundleIdentifier)) ? [[app bundleIdentifier] isEqual:bundle] : -1,
           responds(app, @selector(isInstalled)) ? [app isInstalled] : -1,
           responds(app, @selector(isRestricted)) ? [app isRestricted] : -1,
           responds(tags, @selector(containsObject:)) ? [tags containsObject:str("still-camera")] : -1);
}

static int inputs(void) {
    void *av = dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_NOW);
    id *video = av ? dlsym(av, "AVMediaTypeVideo") : NULL;
    Class device = objc_getClass("AVCaptureDevice");
    if (!video || !*video || !responds(device, @selector(devicesWithMediaType:)) ||
            !responds(device, @selector(defaultDeviceWithMediaType:))) return 3;
    puts("query=video");
    id devices = [device devicesWithMediaType:*video];
    if (!devices) return 4;
    unsigned long front = 0, back = 0, connected = 0;
    for (unsigned long i = 0; i < [devices count]; i++) {
        id d = [devices objectAtIndex:i];
        if (![d isConnected]) continue;
        connected++;
        back += [d position] == 1;
        front += [d position] == 2;
    }
    printf("video_inputs=%lu connected=%lu back=%lu front=%lu\n", [devices count], connected, back, front);
    id preferred = [device defaultDeviceWithMediaType:*video];
    printf("default_video=%d\n", preferred != nil);
    return connected ? 0 : 5;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    alarm(15);
    if (argc != 2 || !dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_NOW)) return 2;
    @autoreleasepool {
        if (!strcmp(argv[1], "visibility")) { visibility(); return 0; }
        if (!strcmp(argv[1], "inputs")) return inputs();
        return 2;
    }
}

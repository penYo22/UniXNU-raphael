/* Preserve every service; move configured Wi-Fi ahead of USB diagnostics. */
#include <stddef.h>
#include <stdbool.h>
typedef const void *Ref;
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int printf(const char *, ...);
extern int fflush(void *);
extern int strcmp(const char *, const char *);
extern unsigned alarm(unsigned);

#define LOAD(lib, name) do { name = dlsym(lib, #name); if (!name) { \
    printf("api_unavailable=%s\n", #name); return 2; } } while (0)

int main(int argc, char **argv) {
    if (argc != 1 && !(argc == 2 && !strcmp(argv[1], "--apply"))) return 2;
    alarm(15);
    Ref (*CFStringCreateWithCString)(Ref, const char *, unsigned);
    bool (*CFStringGetCString)(Ref, char *, long, unsigned);
    bool (*CFEqual)(Ref, Ref);
    void (*CFRelease)(Ref);
    long (*CFArrayGetCount)(Ref);
    Ref (*CFArrayGetValueAtIndex)(Ref, long);
    Ref (*CFArrayCreateMutable)(Ref, long, Ref);
    void (*CFArrayAppendValue)(Ref, Ref);
    Ref (*SCPreferencesCreate)(Ref, Ref, Ref);
    bool (*SCPreferencesLock)(Ref, bool);
    bool (*SCPreferencesUnlock)(Ref);
    bool (*SCPreferencesCommitChanges)(Ref);
    bool (*SCPreferencesApplyChanges)(Ref);
    Ref (*SCNetworkSetCopyCurrent)(Ref);
    Ref (*SCNetworkSetGetServiceOrder)(Ref);
    bool (*SCNetworkSetSetServiceOrder)(Ref, Ref);
    Ref (*SCNetworkServiceCopy)(Ref, Ref);
    Ref (*SCNetworkServiceGetInterface)(Ref);
    Ref (*SCNetworkInterfaceGetBSDName)(Ref);
    int (*SCError)(void);
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", 2);
    void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", 2);
    if (!cf || !sc) return 2;
    LOAD(cf, CFStringCreateWithCString); LOAD(cf, CFStringGetCString); LOAD(cf, CFEqual);
    LOAD(cf, CFRelease); LOAD(cf, CFArrayGetCount); LOAD(cf, CFArrayGetValueAtIndex);
    LOAD(cf, CFArrayCreateMutable); LOAD(cf, CFArrayAppendValue);
    LOAD(sc, SCPreferencesCreate); LOAD(sc, SCPreferencesLock); LOAD(sc, SCPreferencesUnlock);
    LOAD(sc, SCPreferencesCommitChanges); LOAD(sc, SCPreferencesApplyChanges);
    LOAD(sc, SCNetworkSetCopyCurrent); LOAD(sc, SCNetworkSetGetServiceOrder);
    LOAD(sc, SCNetworkSetSetServiceOrder); LOAD(sc, SCNetworkServiceCopy);
    LOAD(sc, SCNetworkServiceGetInterface); LOAD(sc, SCNetworkInterfaceGetBSDName); LOAD(sc, SCError);
    Ref label = CFStringCreateWithCString(NULL, "Raphael Wi-Fi routing repair", 0x08000100);
    Ref prefs = SCPreferencesCreate(NULL, label, NULL);
    CFRelease(label);
    if (!prefs || !SCPreferencesLock(prefs, false)) { printf("preferences_lock_error=%d\n", SCError()); return 3; }
    Ref set = SCNetworkSetCopyCurrent(prefs);
    Ref original = set ? SCNetworkSetGetServiceOrder(set) : NULL;
    Ref wifi = NULL;
    Ref en0 = CFStringCreateWithCString(NULL, "en0", 0x08000100);
    for (long i = 0; original && i < CFArrayGetCount(original); ++i) {
        Ref id = CFArrayGetValueAtIndex(original, i);
        Ref svc = SCNetworkServiceCopy(prefs, id);
        Ref iface = svc ? SCNetworkServiceGetInterface(svc) : NULL;
        Ref name = iface ? SCNetworkInterfaceGetBSDName(iface) : NULL;
        char service_id[128], bsd[32] = "unknown";
        if (name) CFStringGetCString(name, bsd, sizeof(bsd), 0x08000100);
        if (CFStringGetCString(id, service_id, sizeof(service_id), 0x08000100))
            printf("original_order[%ld]=%s interface=%s\n", i, service_id, bsd);
        if (name && CFEqual(name, en0)) {
            if (wifi) { printf("ambiguous_wifi_services=1\n"); SCPreferencesUnlock(prefs); return 4; }
            wifi = id;
        }
        if (svc) CFRelease(svc);
    }
    CFRelease(en0);
    fflush(NULL);
    int rc = 4;
    if (!wifi || !original) { printf("wifi_service_or_order_missing=1\n"); goto done; }
    if (CFEqual(CFArrayGetValueAtIndex(original, 0), wifi)) {
        printf("wifi_already_first=1\n"); rc = 0; goto done;
    }
    if (argc == 1) { printf("repair_needed=1 changes_applied=0\n"); rc = 0; goto done; }
    Ref callbacks = dlsym(cf, "kCFTypeArrayCallBacks");
    Ref order = callbacks ? CFArrayCreateMutable(NULL, 0, callbacks) : NULL;
    if (!order) goto done;
    CFArrayAppendValue(order, wifi);
    for (long i = 0; i < CFArrayGetCount(original); ++i) {
        Ref id = CFArrayGetValueAtIndex(original, i);
        if (!CFEqual(id, wifi)) CFArrayAppendValue(order, id);
    }
    if (SCNetworkSetSetServiceOrder(set, order) && SCPreferencesCommitChanges(prefs)) {
        printf("wifi_order_committed=1\n");
        if (SCPreferencesApplyChanges(prefs)) { printf("wifi_order_applied=1\n"); rc = 0; }
        else printf("apply_error=%d\n", SCError());
    } else printf("commit_error=%d\n", SCError());
    CFRelease(order);
done:
    SCPreferencesUnlock(prefs);
    if (set) CFRelease(set);
    CFRelease(prefs);
    return rc;
}

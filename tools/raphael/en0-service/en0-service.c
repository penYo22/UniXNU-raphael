/* Current-set DHCP repair for the Raphael port. Resolve SC APIs at runtime:
 * iOS builds differ in which configuration APIs they export. */
#include <stddef.h>
#include <stdbool.h>

typedef const void *Ref;
typedef unsigned char Boolean;
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int printf(const char *, ...);
extern int strcmp(const char *, const char *);
extern char *strrchr(const char *, int);
extern unsigned if_nametoindex(const char *);
extern unsigned sleep(unsigned);
extern int inet_pton(int, const char *, void *);

static Ref (*CFStringCreateWithCString)(Ref, const char *, unsigned);
static Boolean (*CFStringGetCString)(Ref, char *, long, unsigned);
static Boolean (*CFEqual)(Ref, Ref);
static void (*CFRelease)(Ref);
static long (*CFArrayGetCount)(Ref);
static Ref (*CFArrayGetValueAtIndex)(Ref, long);
static Ref (*CFDictionaryGetValue)(Ref, Ref);
static Ref (*CFDictionaryCreate)(Ref, const Ref *, const Ref *, long, Ref, Ref);
static Ref (*SCDynamicStoreCreate)(Ref, Ref, void *, void *);
static Ref (*SCDynamicStoreCopyKeyList)(Ref, Ref);
static Ref (*SCDynamicStoreCopyValue)(Ref, Ref);
static Ref (*SCPreferencesCreate)(Ref, Ref, Ref);
static Boolean (*SCPreferencesLock)(Ref, Boolean);
static Boolean (*SCPreferencesUnlock)(Ref);
static Boolean (*SCPreferencesCommitChanges)(Ref);
static Boolean (*SCPreferencesApplyChanges)(Ref);
static Ref (*SCNetworkSetCopyCurrent)(Ref);
static Ref (*SCNetworkServiceCopyAll)(Ref);
static Ref (*SCNetworkServiceGetInterface)(Ref);
static Ref (*SCNetworkInterfaceGetBSDName)(Ref);
static Ref (*SCNetworkInterfaceGetInterfaceType)(Ref);
static Ref (*SCNetworkInterfaceCopyAll)(void);
static Ref (*SCNetworkServiceCreate)(Ref, Ref);
static Boolean (*SCNetworkServiceSetName)(Ref, Ref);
static Boolean (*SCNetworkServiceAddProtocolType)(Ref, Ref);
static Ref (*SCNetworkServiceCopyProtocol)(Ref, Ref);
static Boolean (*SCNetworkProtocolSetConfiguration)(Ref, Ref);
static Boolean (*SCNetworkSetAddService)(Ref, Ref);
static Boolean (*SCNetworkServiceRemove)(Ref);
static int (*SCError)(void);
static Ref (*IPConfigurationServiceCreate)(Ref, Ref);
static Ref (*IPConfigurationServiceCopyInformation)(Ref);

#define LOAD(lib, name) do { name = dlsym(lib, #name); if (!name) { \
    printf("api_unavailable=%s\n", #name); return 2; } } while (0)

static Ref dict_keys, dict_values, en0, ipv4, dhcp, device, interface_name, label;
static Ref str(const char *s) { return CFStringCreateWithCString(NULL, s, 0x08000100); }
static bool same(Ref a, Ref b) { return a && b && CFEqual(a, b); }
static Ref dict1(Ref k, Ref v) {
    return k && v ? CFDictionaryCreate(NULL, &k, &v, 1, dict_keys, dict_values) : NULL;
}
static bool usable_v4(const char *buf) {
    unsigned char ip[4];
    return inet_pton(2, buf, ip) == 1 && ip[0] && ip[0] != 127 && ip[0] < 224 &&
           !(ip[0] == 169 && ip[1] == 254);
}

/* Check configd's live store, not just the on-disk NetworkServices plist. */
static int count_matching(Ref store, const char *pattern, Ref field) {
    Ref pat = str(pattern);
    Ref keys = SCDynamicStoreCopyKeyList(store, pat);
    CFRelease(pat);
    if (!keys) return -1;
    int n = 0;
    for (long i = 0; i < CFArrayGetCount(keys); ++i) {
        Ref val = SCDynamicStoreCopyValue(store, CFArrayGetValueAtIndex(keys, i));
        if (!val) { n = -1; break; }
        if (same(CFDictionaryGetValue(val, field), en0)) {
            ++n;
            if (field == device) {
                char path[192];
                if (CFStringGetCString(CFArrayGetValueAtIndex(keys, i), path, sizeof(path), 0x08000100)) {
                    char *suffix = strrchr(path, '/');
                    if (suffix && !strcmp(suffix, "/Interface")) {
                        __builtin_memcpy(suffix, "/IPv4", 6);
                        Ref key = str(path), v4 = SCDynamicStoreCopyValue(store, key);
                        Ref method = str("ConfigMethod");
                        printf("en0_setup_ipv4_entity=%d dhcp=%d\n", v4 != NULL,
                               v4 && same(CFDictionaryGetValue(v4, method), dhcp));
                        if (v4) CFRelease(v4);
                        CFRelease(method); CFRelease(key);
                    }
                }
            }
        }
        CFRelease(val);
    }
    CFRelease(keys);
    return n;
}

static int trial(Ref config) {
    void *ip = dlopen("/System/Library/PrivateFrameworks/IPConfiguration.framework/IPConfiguration", 2);
    if (!ip) { printf("IPConfiguration unavailable\n"); return 2; }
    LOAD(ip, IPConfigurationServiceCreate);
    LOAD(ip, IPConfigurationServiceCopyInformation);
    Ref *key = dlsym(ip, "kIPConfigurationServiceOptionIPv4Entity");
    Ref opts = key ? dict1(*key, config) : NULL;
    if (!opts) return 2; /* NULL options would request IPv6 instead. */
    Ref svc = IPConfigurationServiceCreate(en0, opts);
    CFRelease(opts);
    if (!svc) { printf("temporary_dhcp=refused\n"); return 3; }
    bool assigned = false;
    Ref addresses = str("Addresses");
    for (unsigned i = 0; i < 20 && !assigned; i++) {
        sleep(1);
        Ref info = IPConfigurationServiceCopyInformation(svc);
        if (info) {
            Ref entity = CFDictionaryGetValue(info, ipv4);
            Ref list = entity ? CFDictionaryGetValue(entity, addresses) : NULL;
            for (long j = 0; list && j < CFArrayGetCount(list); j++) {
                char buf[32];
                if (CFStringGetCString(CFArrayGetValueAtIndex(list, j), buf, sizeof(buf), 0x08000100) &&
                    usable_v4(buf)) { assigned = true; break; }
            }
            CFRelease(info);
        }
    }
    CFRelease(addresses);
    CFRelease(svc);
    printf("temporary_dhcp_usable_ipv4=%d temporary_service_released=1\n", assigned);
    return assigned ? 0 : 4;
}

int main(int argc, char **argv) {
    bool install = argc == 2 && !strcmp(argv[1], "--install");
    bool test = argc == 2 && !strcmp(argv[1], "--trial");
    if (argc != 1 && !install && !test) return 2;
    if (!if_nametoindex("en0")) { printf("en0 absent\n"); return 2; }
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", 2);
    void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", 2);
    if (!cf || !sc) return 2;
    LOAD(cf, CFStringCreateWithCString); LOAD(cf, CFEqual); LOAD(cf, CFRelease);
    LOAD(cf, CFStringGetCString);
    LOAD(cf, CFArrayGetCount); LOAD(cf, CFArrayGetValueAtIndex);
    LOAD(cf, CFDictionaryGetValue); LOAD(cf, CFDictionaryCreate);
    LOAD(sc, SCDynamicStoreCreate); LOAD(sc, SCDynamicStoreCopyKeyList); LOAD(sc, SCDynamicStoreCopyValue);
    dict_keys = dlsym(cf, "kCFTypeDictionaryKeyCallBacks");
    dict_values = dlsym(cf, "kCFTypeDictionaryValueCallBacks");
    if (!dict_keys || !dict_values) return 2;
    en0 = str("en0"); ipv4 = str("IPv4"); dhcp = str("DHCP"); device = str("DeviceName");
    interface_name = str("InterfaceName"); label = str("Raphael Wi-Fi");
    Ref store = SCDynamicStoreCreate(NULL, label, NULL, NULL);
    if (!store) { printf("configd store unavailable\n"); return 2; }
    int setup = count_matching(store, "Setup:/Network/Service/[^/]+/Interface", device);
    int state = count_matching(store, "State:/Network/Service/[^/]+/IPv4", interface_name);
    printf("en0_setup_interfaces=%d en0_state_ipv4_entities=%d\n", setup, state);
    if (setup < 0 || state < 0) return 2;
    if (!install && !test) return 0;
    if (setup || state) { printf("existing_en0_service_preserved\n"); return 0; }
    Ref method = str("ConfigMethod"), config = dict1(method, dhcp);
    if (!config) return 2;
    if (test) return trial(config);

    LOAD(sc, SCPreferencesCreate); LOAD(sc, SCPreferencesLock); LOAD(sc, SCPreferencesUnlock);
    LOAD(sc, SCPreferencesCommitChanges); LOAD(sc, SCPreferencesApplyChanges); LOAD(sc, SCError);
    LOAD(sc, SCNetworkSetCopyCurrent); LOAD(sc, SCNetworkServiceCopyAll);
    LOAD(sc, SCNetworkServiceGetInterface); LOAD(sc, SCNetworkInterfaceGetBSDName);
    LOAD(sc, SCNetworkInterfaceGetInterfaceType); LOAD(sc, SCNetworkInterfaceCopyAll);
    LOAD(sc, SCNetworkServiceCreate); LOAD(sc, SCNetworkServiceSetName); LOAD(sc, SCNetworkServiceRemove);
    LOAD(sc, SCNetworkServiceAddProtocolType); LOAD(sc, SCNetworkServiceCopyProtocol);
    LOAD(sc, SCNetworkProtocolSetConfiguration); LOAD(sc, SCNetworkSetAddService);
    Ref prefs = SCPreferencesCreate(NULL, label, NULL);
    if (!prefs || !SCPreferencesLock(prefs, false)) { printf("preferences_unavailable=%d\n", SCError()); return 3; }
    int result = 3;
    Ref set = SCNetworkSetCopyCurrent(prefs), saved = SCNetworkServiceCopyAll(prefs);
    Ref interfaces = SCNetworkInterfaceCopyAll(), iface = NULL, wireless = str("IEEE80211");
    if (!set || !saved || !interfaces) goto done;
    for (long i = 0; i < CFArrayGetCount(saved); i++) {
        Ref it = SCNetworkServiceGetInterface(CFArrayGetValueAtIndex(saved, i));
        if (it && same(SCNetworkInterfaceGetBSDName(it), en0)) {
            printf("existing_saved_service_preserved\n"); result = 0; goto done;
        }
    }
    for (long i = 0; i < CFArrayGetCount(interfaces); i++) {
        Ref it = CFArrayGetValueAtIndex(interfaces, i);
        if (same(SCNetworkInterfaceGetBSDName(it), en0) && same(SCNetworkInterfaceGetInterfaceType(it), wireless)) {
            if (iface) goto done;
            iface = it;
        }
    }
    if (!iface) { printf("configd_does_not_enumerate_en0_as_wifi\n"); goto done; }
    if (count_matching(store, "Setup:/Network/Service/[^/]+/Interface", device) != 0 ||
        count_matching(store, "State:/Network/Service/[^/]+/IPv4", interface_name) != 0) goto done;
    Ref svc = SCNetworkServiceCreate(prefs, iface);
    if (!svc || !SCNetworkServiceSetName(svc, label)) goto done;
    Ref proto = SCNetworkServiceCopyProtocol(svc, ipv4);
    if (!proto && SCNetworkServiceAddProtocolType(svc, ipv4)) proto = SCNetworkServiceCopyProtocol(svc, ipv4);
    if (!proto || !SCNetworkProtocolSetConfiguration(proto, config) || !SCNetworkSetAddService(set, svc)) goto done;
    if (!SCPreferencesCommitChanges(prefs)) goto done;
    if (!SCPreferencesApplyChanges(prefs)) {
        bool undone = SCNetworkServiceRemove(svc) && SCPreferencesCommitChanges(prefs) && SCPreferencesApplyChanges(prefs);
        printf("apply_failed rollback=%d\n", undone); goto done;
    }
    printf("en0_dhcp_service_applied=1 address_not_yet_verified=1\n");
    result = 0;
done:
    if (result) printf("SC_error=%d\n", SCError());
    SCPreferencesUnlock(prefs);
    return result;
}

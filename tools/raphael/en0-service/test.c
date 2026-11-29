#include <assert.h>
#include <string.h>
#include <stdio.h>
#define main phone_main
#include "en0-service.c"
#undef main

static const char one, two, v4dict, store_id, list_id;
static const char *paths[] = {"Setup:/Network/Service/USB/Interface", "Setup:/Network/Service/WLAN/Interface"};
static int scenario, reads;
static Ref string_ref(Ref a, const char *s, unsigned encoding) { (void)a; (void)encoding; return s; }
static Boolean eq(Ref a, Ref b) { return !strcmp(a, b); }
static void release(Ref r) { assert(r); }
static long count(Ref r) { assert(r == &list_id); return scenario == 1 ? 1 : 2; }
static Ref at(Ref r, long i) { assert(r == &list_id && i >= 0 && i < 2); return paths[i]; }
static Ref keys(Ref r, Ref p) { assert(r == &store_id && p); return scenario == 3 ? NULL : &list_id; }
static Boolean getstr(Ref r, char *buf, long len, unsigned enc) {
    (void)enc;
    return snprintf(buf, (size_t)len, "%s", (const char *)r) < len;
}
static Ref value(Ref s, Ref k) {
    assert(s == &store_id);
    if (!strcmp(k, paths[0])) return &one;
    if (!strcmp(k, paths[1])) return scenario == 2 ? NULL : &two;
    assert(!strcmp(k, "Setup:/Network/Service/WLAN/IPv4"));
    ++reads;
    return &v4dict;
}
static Ref field_of(Ref r, Ref k) {
    if (r == &v4dict) { assert(!strcmp(k, "ConfigMethod")); return "DHCP"; }
    assert(!strcmp(k, "DeviceName")); return r == &one ? "ue0" : "en0";
}
int main(void) {
    assert(usable_v4("192.168.5.9") && usable_v4("10.0.0.8"));
    assert(!usable_v4("0.0.0.0") && !usable_v4("169.254.4.9") && !usable_v4("127.1.2.3"));
    assert(!usable_v4("224.0.0.1") && !usable_v4("255.255.255.255") && !usable_v4("bad"));
    CFStringCreateWithCString = string_ref; CFEqual = eq; CFRelease = release;
    CFStringGetCString = getstr; CFArrayGetCount = count; CFArrayGetValueAtIndex = at;
    SCDynamicStoreCopyKeyList = keys; SCDynamicStoreCopyValue = value; CFDictionaryGetValue = field_of;
    en0 = "en0"; device = "DeviceName"; dhcp = "DHCP";
    assert(count_matching(&store_id, "pat", device) == 1 && reads == 1);
    scenario = 1; assert(count_matching(&store_id, "pat", device) == 0 && reads == 1);
    scenario = 2; assert(count_matching(&store_id, "pat", device) < 0);
    scenario = 3; assert(count_matching(&store_id, "pat", device) < 0);
    puts("PASS: en0 filtering, scoped DHCP lookup, missing-store failure, usable IPv4");
}

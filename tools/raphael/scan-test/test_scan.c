#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#define KERNEL 1
#include "hakios.sta.h"

typedef uintptr_t user_addr_t;
typedef int errno_t;
#define USER_ADDR_NULL 0
#define Z_WAITOK 1
#define Z_ZERO 2
#define kalloc_data(n, f) (((f) & Z_ZERO) ? calloc(1, n) : malloc(n))
#define kfree_data(p, n) free(p)
#define LCK_GRP_DECLARE(n, s) int n __attribute__((unused))
#define LCK_MTX_DECLARE(n, g) int n
#define lck_mtx_lock(p) do { assert(!*(p)); *(p) = 1; } while (0)
#define lck_mtx_unlock(p) do { assert(*(p)); *(p) = 0; } while (0)
#define memset_s(p, cap, val, n) memset(p, val, n)
#define strlcpy(d, s, n) snprintf(d, n, "%s", s)
#define proc_selfname(d, n) snprintf(d, n, "host-test")
#define __DECONST(t, p) ((t)(p))
static bool raphael = true;
#define hakios_is_raphael() raphael
#define KEV_VENDOR_APPLE 1
#define KEV_IEEE80211_CLASS 6
#ifndef EAUTH
#define EAUTH 80
#endif
struct kev_msg {
	unsigned vendor_code, kev_class, kev_subclass, event_code;
	struct { unsigned data_length; void *data_ptr; } dv[2];
};
static unsigned last_event, updates;
static uint64_t now_ns;
static uint64_t mach_absolute_time(void) { return now_ns; }
static void absolutetime_to_nanoseconds(uint64_t ticks, uint64_t *ns) { *ns = ticks; }
static void kev_post_msg(struct kev_msg *m);
static size_t copied_in, copied_out;
static int copy_error;
static void (*during_copy)(void);
static int copyin(user_addr_t p, void *out, size_t n) {
	if (!p) return EFAULT;
	memcpy(out, (void *)p, n);
	copied_in = n;
	return 0;
}
static int copyout(const void *in, user_addr_t p, size_t n) {
	if (!p) return EFAULT;
	if (during_copy) during_copy();
	if (copy_error) return copy_error;
	memcpy((void *)p, in, n);
	copied_out = n;
	return 0;
}

static unsigned scans;
static unsigned ap_count = 1;
static bool present = true;
static struct hakios_sta_scan submitted;
static struct hakios_sta_bss ap = {
	.bssid = {2, 0, 0, 0, 0, 1}, .ssid = "test", .ssid_length = 4,
	.frequency = 5180, .rssi = -53, .elements = {0, 4, 't', 'e', 's', 't'}, .elements_length = 6
};
bool hakios_sta_present(void) { return present; }
int hakios_sta_ask_scan(const struct hakios_sta_scan *s) { submitted = *s; scans++; return 0; }
bool hakios_sta_heard(unsigned index, struct hakios_sta_bss *b) {
	if (index >= ap_count) return false;
	*b = ap;
	b->bssid[5] += index;
	return true;
}
bool hakios_sta_powered(void) { return present; }
void hakios_sta_state(struct hakios_sta_state *s) { memset(s, 0, sizeof(*s)); }
unsigned hakios_sta_channels(struct hakios_sta_channel *c, unsigned n) { return 0; }
static struct hakios_sta_join submitted_join;
static unsigned joins;
int hakios_sta_ask_join(const struct hakios_sta_join *j) { joins++; submitted_join = *j; return 0; }
int hakios_sta_ask_leave(void) { return EOPNOTSUPP; }
int hakios_sta_ask_power(bool on) { return EOPNOTSUPP; }

#include "hakios.apple80211.c"

static void kev_post_msg(struct kev_msg *m)
{
	assert(!apple80211_lock);
	last_event = m->event_code;
	if (last_event == 15) {
		assert(m->kev_class == KEV_IEEE80211_CLASS && m->kev_subclass == 1);
		assert(m->dv[0].data_length == 16 && !strcmp(m->dv[0].data_ptr, "en0"));
		assert(!m->dv[1].data_length && !m->dv[1].data_ptr);
		updates++;
	}
}

static void put32(unsigned char *p, uint32_t n) { memcpy(p, &n, sizeof(n)); }
static void put16(unsigned char *p, uint16_t n) { memcpy(p, &n, sizeof(n)); }
static uint16_t read16(const unsigned char *p) { uint16_t n; memcpy(&n, p, sizeof(n)); return n; }

static void test_request(unsigned length)
{
	unsigned char data[5528] = {0};
	struct apple80211req req = {.req_type = 10, .req_data = (uintptr_t)data, .req_len = length};
	unsigned before = scans;
	memset(data + 0x1318, 0xa5, sizeof(data) - 0x1318);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &req) == 0);
	assert(scans == before + 1 && copied_in == 0x1318 && !submitted.frequency_count && !submitted.ssid_length);
	put32(data + 16, 4);
	memcpy(data + 20, "test", 4);
	put32(data + 52, 2);
	put16(data + 60, 30);
	put32(data + 68, 2);
	put32(data + 76, 6);
	put32(data + 88, 36);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &req) == 0);
	assert(scans == before + 2 && submitted.passive && submitted.dwell_ms == 30);
	assert(submitted.ssid_length == 4 && !memcmp(submitted.ssid, "test", 4));
	assert(submitted.frequency_count == 2 && submitted.frequencies[0] == 2437 && submitted.frequencies[1] == 5180);
	put32(data + 68, 1);
	put32(data + 80, 0x2000); /* 6 GHz only: unsupported on this radio */
	assert(hakios_apple80211_ioctl(SIOCSA80211, &req) == EINVAL && scans == before + 2);
	put32(data + 16, UINT32_MAX);
	put32(data + 68, UINT32_MAX);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &req) == 0 && scans == before + 3);
	assert(!submitted.frequency_count && !submitted.ssid_length);
	present = false;
	assert(hakios_apple80211_ioctl(SIOCSA80211, &req) == EBUSY && scans == before + 3);
	present = true;
	req.req_len--;
	assert(hakios_apple80211_ioctl(SIOCSA80211, &req) == EINVAL && scans == before + 3);
}

static void test_result(unsigned length, uint16_t room)
{
	unsigned char data[2264];
	struct apple80211req req = {.req_type = 11, .req_data = (uintptr_t)data, .req_len = length};
	memset(data, 0xa5, sizeof(data));
	put16(data + 138, room);
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	assert(last_event == 10);
	assert(hakios_apple80211_ioctl(SIOCGA80211, &req) == 0);
	assert(data[8] == 36 && !memcmp(data + 28, ap.bssid, 6));
	assert(data[96] == 4 && !memcmp(data + 97, "test", 4));
	assert(read16(data + 138) == (room >= ap.elements_length ? ap.elements_length : 0));
	assert(!memcmp(data + 140, ap.elements, read16(data + 138)));
	assert(copied_out == 1164);
	for (unsigned i = 1164; i < sizeof(data); i++) assert(data[i] == 0xa5);
	assert(hakios_apple80211_ioctl(SIOCGA80211, &req) == EIO); /* enumeration exhausted */
}

static void replace_scan(void)
{
	during_copy = NULL;
	ap.bssid[5] = 9;
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
}

static void test_scan_lifetime(void)
{
	struct apple80211_scan_result data = {0};
	struct apple80211req req = {.req_type = 11, .req_data = (uintptr_t)&data, .req_len = sizeof(data)};
	unsigned char ask[5528] = {0};
	struct apple80211req scan = {.req_type = 10, .req_data = (uintptr_t)ask, .req_len = sizeof(ask)};
	ap_count = 2;
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	copy_error = EFAULT;
	assert(get(&req) == EFAULT);
	copy_error = 0;
	assert(get(&req) == 0 && data.bssid[5] == 1);
	assert(get(&req) == 0 && data.bssid[5] == 2);
	assert(get(&req) == EIO && get(&req) == EIO);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &scan) == 0 && get(&req) == EIO);
	scan.req_type = 86;
	scan.req_len = sizeof(struct apple80211_scan_multiple_request);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &scan) == 0 && get(&req) == EIO);
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, ETIMEDOUT);
	assert(last_event == 10 && get(&req) == EIO);
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	during_copy = replace_scan;
	assert(get(&req) == 0 && data.bssid[5] == 1);
	assert(get(&req) == 0 && data.bssid[5] == 9);
	hakios_apple80211_event(HAKIOS_STA_POWER, 0);
	assert(get(&req) == EIO);
	ap.bssid[5] = 1;
	ap_count = 1;
	puts("PASS: failed copies retry, failed scans and power-off invalidate, new results start at the first AP");
}

static void test_scan_cache_update(void)
{
	struct apple80211_scan_result data = {0};
	struct apple80211req req = {.req_type = 11, .req_data = (uintptr_t)&data, .req_len = sizeof(data)};
	struct apple80211req clear = {.req_type = 90};
	unsigned before = updates;
	ap_count = 0;
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	assert(get(&req) == EIO && updates == before);
	ap_count = 2;
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	assert(get(&req) == 0 && last_event == 10);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &clear) == 0);
	assert(get(&req) == EIO && updates == before);
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, ETIMEDOUT);
	assert(get(&req) == EIO && updates == before);
	for (int round = 0; round < 3; ++round) {
		raphael = round != 1;
		hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
		assert(get(&req) == 0 && data.bssid[5] == 1);
		copy_error = EFAULT;
		assert(get(&req) == EFAULT && updates == before);
		copy_error = 0;
		assert(get(&req) == 0 && data.bssid[5] == 2 && updates == before);
		assert(get(&req) == EIO && get(&req) == EIO);
		if (raphael) before++;
		assert(updates == before && last_event == (raphael ? 15u : 10u));
	}
	ap_count = 1;
	puts("PASS: Raphael-only cache update exactly once after a nonempty scan, outside the lock");
}

static void test_result_age(void)
{
	struct apple80211_scan_result data = {0};
	struct apple80211req req = {.req_type = 11, .req_data = (uintptr_t)&data, .req_len = sizeof(data)};
	unsigned char ask[5528] = {0};
	struct apple80211req scan = {.req_type = 10, .req_data = (uintptr_t)ask, .req_len = sizeof(ask)};
	ap_count = 2;
	ap.age_ms = 21;
	now_ns = 14000000000ull;
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	assert(get(&req) == 0 && data.age_ms == 21);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &scan) == 0);
	now_ns += 5000900000ull;
	assert(get(&req) == 0 && data.bssid[5] == 2 && data.age_ms == 5021);
	assert(ap.age_ms == 21);
	hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
	assert(get(&req) == 0 && data.age_ms == 21);
	now_ns += (uint64_t)UINT32_MAX * 1000000;
	assert(get(&req) == 0 && data.age_ms == UINT32_MAX);
	ap.age_ms = 0;
	ap_count = 1;
	puts("PASS: queued scan preserves unread results; age follows elapsed time without wraparound");
}

static void test_join(unsigned length)
{
	unsigned char data[900] = {0};
	struct apple80211req r = {.req_data = (uintptr_t)data, .req_type = 20, .req_len = length};
	const unsigned off = length == 900 ? 4 : 0;
	const unsigned start = joins;
	const unsigned char bssid[] = {2, 0, 0, 0, 0, 1};
	if (off) {
		put32(data + 8, 1);
		put32(data + 12, 8);
	} else {
		put16(data + 6, 1);
		put16(data + 8, 8);
	}
	put32(data + 12 + off, 4);
	memcpy(data + 16 + off, "test", 4);
	memcpy(data + 48 + off, bssid, 6);
	put32(data + 56 + off, 1);
	put32(data + 60 + off, 8);
	put32(data + 64 + off, 10);
	memset(data + 72 + off, 'X', 8);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == 0 && joins == start + 1);
	assert(copied_in == 136 + off && auth_lower == 1 && auth_upper == 8);
	assert(submitted_join.ssid_length == 4 && !memcmp(submitted_join.ssid, "test", 4));
	assert(!memcmp(submitted_join.bssid, bssid, 6));
	assert(submitted_join.security == HAKIOS_STA_WPA2_PSK && submitted_join.passphrase_length == 8);
	assert(!memcmp(submitted_join.passphrase, data + 72 + off, 8));
	put32(data + 60 + off, 32);
	put32(data + 64 + off, 6);
	memset(data + 72 + off, 0x5a, 32);
	assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == 0 && joins == start + 2);
	assert(submitted_join.security == HAKIOS_STA_WPA2_PSK && !submitted_join.passphrase_length);
	assert(!memcmp(submitted_join.pmk, data + 72 + off, 32));
	if (off) {
		put32(data + 12, 0x1000);
		assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == EINVAL && joins == start + 2);
		put32(data + 64 + off, 10);
		assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == 0 && submitted_join.security == HAKIOS_STA_WPA3_SAE);
		put32(data + 60 + off, 0);
		assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == EINVAL && joins == start + 3);
		put32(data + 12, 1);
		put32(data + 64 + off, 0);
		assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == 0 && submitted_join.security == HAKIOS_STA_OPEN);
		put32(data + 12 + off, 33);
		assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == EINVAL && joins == start + 4);
		r.req_len = 899;
		assert(hakios_apple80211_ioctl(SIOCSA80211, &r) == EINVAL && joins == start + 4);
	}
}

static void test_auto_join_bounds(void)
{
	int32_t bounds[5] = {0, 0, 0, 0, 42};
	struct apple80211req req = {.req_type = 106, .req_data = (uintptr_t)bounds, .req_len = sizeof(bounds)};
	/* wifid queries the threshold before the station has joined. */
	assert(hakios_apple80211_ioctl(SIOCGA80211, &req) == 0);
	assert(copied_out == 16 && bounds[4] == 42 && bounds[0] == 1);
	assert(bounds[1] < bounds[3] && bounds[3] < bounds[2]);
	assert(ap.rssi >= bounds[3] && -90 < bounds[3]);
	req.req_len = 12;
	bounds[3] = 42;
	assert(hakios_apple80211_ioctl(SIOCGA80211, &req) == 0);
	assert(copied_out == 12 && bounds[3] == 42);
	puts("PASS: pre-association RSSI threshold and bounded reply");
}

int main(void)
{
	test_auto_join_bounds();
	test_request(5456);
	test_request(5528);
	test_result(1164, 1024);
	test_result(2264, 0);
	test_result(2264, 2048);
	test_scan_lifetime();
	test_scan_cache_update();
	test_result_age();
	ap.elements_length = 1024;
	test_result(2264, 1024);
	test_join(592);
	test_join(900);
	puts("PASS: association layout, authentication type and key bounds for both versions");
	puts("PASS: scan submission, completion, result enumeration and caller-owned tail");
	return 0;
}

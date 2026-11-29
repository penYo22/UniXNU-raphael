"""Run the port's join policy and CCMP key ownership functions against a mock radio."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'wifi/lx/src/lx_80211.c').read_text()
functions = []
for name in ('element', 'protection', 'eapol_start_due', 'key_set', 'key_forget', 'key_drop'):
    match = re.search(r'^static [^\n]+\n' + name + r'\([^;]*?\)\n\{.*?^\}', source, re.M | re.S)
    if not match:
        raise RuntimeError(name)
    functions.append(match[0])

prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#define LX_HAVE_SAE 1
enum {HAKIOS_STA_WPA2_PSK=1, HAKIOS_STA_WPA3_SAE, LX_WPA_NOTHING, LX_WPA_ANSWER, LX_WPA_KEYS};
enum {SET_KEY, DISABLE_KEY, WLAN_CIPHER_SUITE_CCMP, IEEE80211_KEY_FLAG_PAIRWISE};
struct lx_target {uint8_t elements[96]; unsigned elements_length, capability;};
struct ieee80211_key_conf {int cipher,keyidx,keylen,iv_len,icv_len,flags,link_id; uint8_t key[];};
struct ops {int (*set_key)(void *,int,void *,void *,struct ieee80211_key_conf *);};
struct lx_radio {struct {int mtx;} *wiphy; int hw; void *vif,*sta; struct ops *ops; uint8_t rsn_caps;};
static int result, enabled, disabled, allocs;
static void *zalloc(size_t n) {allocs++; return calloc(1,n);}
static void release(struct ieee80211_key_conf *p) {
    for (int i=0;i<16;i++) assert(!p->key[i]);
    allocs--; free(p);
}
static int keyop(void *hw,int op,void *vif,void *sta,struct ieee80211_key_conf *key) {
    if (op==SET_KEY) enabled++; else disabled++;
    return result;
}
static void lx_tell(const char *fmt,...) {}
#define kzalloc(n,g) zalloc(n)
#define kfree(p) release(p)
#define mutex_lock(p) (void)(p)
#define mutex_unlock(p) (void)(p)
'''
test = r'''
int main(void) {
    struct ops ops={.set_key=keyop};
    struct lx_radio radio={.ops=&ops};
    typeof(*radio.wiphy) wiphy={0}; radio.wiphy=&wiphy;
    struct lx_target ap={.elements={48,24,1,0,0,15,172,4,1,0,0,15,172,4,2,0,
        0,15,172,2,0,15,172,8,0x80,0,244,1,0x20}, .elements_length=29};
    bool sae,h2e; unsigned group;
    assert(!protection(&radio,&ap,HAKIOS_STA_WPA2_PSK,&group,&sae,&h2e) && !sae && !h2e);
    assert(!protection(&radio,&ap,HAKIOS_STA_WPA3_SAE,&group,&sae,&h2e) && sae && h2e);
    ap.elements[24]=0xc0;
    assert(protection(&radio,&ap,HAKIOS_STA_WPA2_PSK,&group,&sae,&h2e));
    ap.elements[24]=0x80; ap.elements[23]=2;
    assert(protection(&radio,&ap,HAKIOS_STA_WPA3_SAE,&group,&sae,&h2e));
    ap.elements[19]=ap.elements[23]=8;
    assert(protection(&radio,&ap,HAKIOS_STA_WPA2_PSK,&group,&sae,&h2e));
    assert(eapol_start_due(LX_WPA_NOTHING,0,1000000000ull));
    assert(!eapol_start_due(LX_WPA_NOTHING,1,1900000000ull));
    assert(!eapol_start_due(LX_WPA_NOTHING,3,8000000000ull));
    assert(!eapol_start_due(LX_WPA_ANSWER,0,2000000000ull));
    assert(!eapol_start_due(LX_WPA_KEYS,0,2000000000ull));
    uint8_t key[16]={0xa5}; int err;
    result=-ETIMEDOUT;
    struct ieee80211_key_conf *conf=key_set(&radio,key,0,true,&err);
    assert(!conf && allocs==0 && err==-ETIMEDOUT && enabled==1);
    assert(!key_drop(&radio,&conf,true) && !disabled);
    result=0; conf=key_set(&radio,key,1,false,&err);
    assert(conf && !err && allocs==1);
    result=-ETIMEDOUT; assert(key_drop(&radio,&conf,false)==-ETIMEDOUT && conf && allocs==1);
    result=0; assert(!key_drop(&radio,&conf,false) && !conf && !allocs);
}
'''
with tempfile.TemporaryDirectory() as temp:
    exe = Path(temp) / 'test'
    subprocess.run([os.environ.get('CC','cc'), '-std=gnu11', '-Wall','-Werror','-x','c','-','-o',exe],
                   input=prefix+'\n'.join(functions)+test, text=True,check=True)
    subprocess.run([exe],check=True)
print('PASS: selected AKM, required PMF, handshake start timing, CCMP install and removal failures')

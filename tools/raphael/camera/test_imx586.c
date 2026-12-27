/* Emulate the slave at each clock edge, not just the result of an ID read. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "raphael_imx586.h"

struct bus {
    unsigned active, up, down, failed_up, failed_down, ms, us, delay_due;
    unsigned starts, stops, clocks, stretch_at, nack, lost_at;
    bool sda, scl, stuck_data;
    uint8_t bytes[4];
    uint16_t id;
};

static int power(void *ctx, enum rc_resource resource, unsigned value) {
    struct bus *b = ctx;
    static const unsigned up[] = {7, 1, 6, 2, 3, 0, 8};
    static const unsigned down[] = {8, 0, 3, 2, 6, 1, 7};
    unsigned mask = 1u << resource;
    assert(!b->delay_due);
    if (value) {
        assert(!b->down && b->up < 7 && up[b->up] == (unsigned)resource && !(b->active & mask));
        assert(value == (resource == RC_MCLK ? 19200000u : 1u));
        if (++b->up == b->failed_up) return EIO;
        b->active |= mask;
        b->delay_due = resource == RC_CUSTOM2 ? 5 : resource == RC_MCLK ? 10 : resource == RC_RESET ? 2 : 0;
    } else {
        assert(b->sda && b->scl && (b->active & mask));
        while (b->down < 7 && !(b->active & (1u << down[b->down]))) ++b->down;
        assert(b->down < 7 && down[b->down] == (unsigned)resource);
        b->delay_due = resource == RC_RESET ? 2 : resource == RC_VANA ? 20 : 0;
        if (++b->down == b->failed_down) return EBUSY;
        b->active &= ~mask;
    }
    return 0;
}

static void wait_ms(void *ctx, unsigned ms) {
    struct bus *b = ctx;
    assert(b->delay_due == ms && ms);
    b->ms += ms;
    b->delay_due = 0;
}

static void wait_us(void *ctx, unsigned us) {
    struct bus *b = ctx;
    b->us += us;
    assert(b->us <= 1000 && (us == 1 || us == 5));
}

static void release(void *ctx, enum rc_line line, bool high) {
    struct bus *b = ctx;
    assert(!b->delay_due && b->ms == 17 && b->active == 0x1cf);
    if (line == RC_SDA) {
        if (b->scl && b->sda != high) {
            if (high) ++b->stops;
            else ++b->starts;
        }
        b->sda = high;
    } else {
        if (!b->scl && high) {
            ++b->clocks;
            unsigned clock = b->clocks;
            if (clock == 28) assert(b->sda || b->nack == 3);
            if (clock > 28) --clock; /* repeated START */
            unsigned byte = (clock-1)/9, bit = (clock-1)%9;
            if (clock <= 36 && bit < 8 && b->clocks != 28) {
                b->bytes[byte] = (uint8_t)((b->bytes[byte] << 1) | b->sda);
            }
            if (clock >= 37 && clock <= 54 && !b->nack) {
                assert(b->sda == (clock != 45)); /* ACK high byte; NACK low byte */
            }
        }
        b->scl = high;
    }
}

static bool high(void *ctx, enum rc_line line) {
    struct bus *b = ctx;
    if (line == RC_SCL) return b->scl && b->clocks != b->stretch_at;
    if (!b->sda || b->stuck_data || b->lost_at == b->clocks) return false;
    unsigned clock = b->clocks;
    if (clock == 28 || clock == 0) return true;
    if (clock > 28) --clock;
    if (clock <= 36 && clock % 9 == 0) return b->nack == clock/9;
    if (!b->nack && clock >= 37 && clock <= 53 && clock != 45) {
        unsigned shift = clock <= 44 ? 52-clock : 53-clock;
        return (b->id >> shift) & 1;
    }
    return true;
}

static struct bus fresh(void) {
    return (struct bus){.sda=true, .scl=true, .stretch_at=99, .lost_at=99, .id=0x0586};
}

static struct rc_probe_result probe(struct bus *b, int expected) {
    struct rc_sensor_ops ops = {b, power, wait_ms, wait_us, release, high};
    struct rc_probe_result result;
    int status = rc_identify_main(&ops, &result);
    if (status != expected) {
        fprintf(stderr, "clock=%u stretch=%u nack=%u lost=%u up=%u down=%u id=%04x status=%d expected=%d\n",
                b->clocks, b->stretch_at, b->nack, b->lost_at, b->up, b->down, result.chip_id, status, expected);
    }
    assert(status == expected);
    assert(result.outstanding == b->active && !b->delay_due && b->sda && b->scl);
    assert(!b->active || b->failed_down);
    if (!b->failed_up) assert(b->down == 7 && b->ms == 39);
    return result;
}

int main(void) {
    struct bus b = fresh();
    struct rc_probe_result result = probe(&b, 0);
    assert(result.id_read && result.chip_id == 0x0586);
    assert(b.starts == 2 && b.stops == 1 && b.clocks == 56);
    assert(!memcmp(b.bytes, (uint8_t[]){0x34, 0x00, 0x16, 0x35}, 4));
    b = fresh(); b.id = 0x8605;
    result = probe(&b, ENODEV);
    assert(result.id_read && result.chip_id == b.id);
    for (unsigned step = 1; step <= 7; ++step) {
        b = fresh(); b.failed_up = step;
        assert(!probe(&b, EIO).id_read && !b.starts && !b.us && b.up == step);
        b = fresh(); b.failed_down = step;
        result = probe(&b, EBUSY);
        assert(result.id_read && result.outstanding && result.release_error == EBUSY);
    }
    for (unsigned n = 1; n <= 4; ++n) {
        b = fresh(); b.nack = n;
        assert(!probe(&b, ENXIO).id_read && b.stops == 1);
    }
    for (unsigned clock = 0; clock <= 56; ++clock) {
        b = fresh(); b.stretch_at = clock;
        assert(!probe(&b, ETIMEDOUT).id_read);
    }
    b = fresh(); b.stuck_data = true;
    assert(!probe(&b, EBUSY).id_read && !b.starts && !b.stops);
    b = fresh(); b.lost_at = 3;
    assert(!probe(&b, EBUSY).id_read && !b.stops);
    b = fresh(); b.nack = 1; b.failed_down = 4;
    result = probe(&b, EBUSY);
    assert(result.detect_error == ENXIO && result.release_error == EBUSY && !result.id_read);
    puts("PASS: IMX586 bus, ID, clock timeouts, NACK, arbitration, power rollback");
    return 0;
}

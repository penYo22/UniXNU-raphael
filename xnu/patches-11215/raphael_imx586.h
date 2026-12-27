/* Raphael wide sensor only. No voltage selection, register table or external
 * control interface here. Callers must hold the board's shared power and bus
 * ownership for the whole transaction, including the final release. */
#ifndef RAPHAEL_IMX586_H
#define RAPHAEL_IMX586_H

#define RC_MAIN_ADDR 0x1au
#define RC_MAIN_ID_REG 0x0016u
#define RC_MAIN_ID 0x0586u
#define RC_MAIN_MCLK 19200000u

/* CamX powerSetting IDs, not PMIC addresses. */
enum rc_resource {
	RC_MCLK = 0, RC_VANA = 1, RC_VDIG = 2, RC_VIO = 3,
	RC_CUSTOM1 = 6, RC_CUSTOM2 = 7, RC_RESET = 8
};

struct rc_step {
	enum rc_resource resource;
	unsigned value, delay_ms;
};

static const struct rc_step rc_main_up[] = {
	{ RC_CUSTOM2, 1, 5 }, { RC_VANA, 1, 0 }, { RC_CUSTOM1, 1, 0 },
	{ RC_VDIG, 1, 0 }, { RC_VIO, 1, 0 }, { RC_MCLK, RC_MAIN_MCLK, 10 },
	{ RC_RESET, 1, 2 }
};

static const struct rc_step rc_main_down[] = {
	{ RC_RESET, 0, 2 }, { RC_MCLK, 0, 0 }, { RC_VIO, 0, 0 },
	{ RC_VDIG, 0, 0 }, { RC_CUSTOM1, 0, 0 }, { RC_VANA, 0, 20 },
	{ RC_CUSTOM2, 0, 0 }
};

/* A low level may be driven; a high level is always an input, never a
 * driven high. The backend must bound every access and restore the mux. */
enum rc_line { RC_SDA, RC_SCL };
struct rc_sensor_ops {
	void *ctx;
	/* Each acquire must either succeed or fully roll itself back. Release
	 * drops our vote only; it must not switch off another owner's supply. */
	int (*power)(void *, enum rc_resource, unsigned);
	void (*wait_ms)(void *, unsigned);
	void (*wait_us)(void *, unsigned);
	void (*release)(void *, enum rc_line, bool);
	bool (*high)(void *, enum rc_line);
};

static inline int
rc_scl_high(const struct rc_sensor_ops *op)
{
	op->release(op->ctx, RC_SCL, true);
	for (unsigned i = 0; i < 100; ++i) {
		if (op->high(op->ctx, RC_SCL)) {
			op->wait_us(op->ctx, 5);
			return 0;
		}
		op->wait_us(op->ctx, 1);
	}
	return ETIMEDOUT;
}

static inline int
rc_start(const struct rc_sensor_ops *op)
{
	op->release(op->ctx, RC_SDA, true);
	op->wait_us(op->ctx, 5);
	int err = rc_scl_high(op);
	if (err || !op->high(op->ctx, RC_SDA)) {
		return err ? err : EBUSY;
	}
	op->release(op->ctx, RC_SDA, false);
	op->wait_us(op->ctx, 5);
	op->release(op->ctx, RC_SCL, false);
	return 0;
}

static inline int
rc_clock_bit(const struct rc_sensor_ops *op, bool release, bool *sample)
{
	op->release(op->ctx, RC_SDA, release);
	op->wait_us(op->ctx, 5);
	int err = rc_scl_high(op);
	if (err) {
		return err;
	}
	bool level = op->high(op->ctx, RC_SDA);
	if (sample) {
		*sample = level;
	} else if (release && !level) {
		return EBUSY; /* Lost arbitration: leave both lines released. */
	}
	op->release(op->ctx, RC_SCL, false);
	return 0;
}

static inline int
rc_send_byte(const struct rc_sensor_ops *op, uint8_t byte)
{
	for (unsigned mask = 0x80; mask; mask >>= 1) {
		int err = rc_clock_bit(op, (byte & mask) != 0, NULL);
		if (err) {
			return err;
		}
	}
	bool nack = true;
	int err = rc_clock_bit(op, true, &nack);
	return err ? err : nack ? ENXIO : 0;
}

/* The only outgoing payload is the 16-bit chip-ID register pointer. */
static inline int
rc_read_main_id(const struct rc_sensor_ops *op, uint16_t *id)
{
	uint16_t value = 0;
	int err = rc_start(op);
	if (!err) err = rc_send_byte(op, RC_MAIN_ADDR << 1);
	if (!err) err = rc_send_byte(op, RC_MAIN_ID_REG >> 8);
	if (!err) err = rc_send_byte(op, RC_MAIN_ID_REG & 0xff);
	if (!err) err = rc_start(op);
	if (!err) err = rc_send_byte(op, (RC_MAIN_ADDR << 1) | 1);
	for (unsigned byte = 0; !err && byte < 2; ++byte) {
		for (unsigned i = 0; !err && i < 8; ++i) {
			bool bit = false;
			err = rc_clock_bit(op, true, &bit);
			value = (uint16_t)((value << 1) | bit);
		}
		if (!err) err = rc_clock_bit(op, byte != 0, NULL); /* ACK, then NACK */
	}
	if (!err || err == ENXIO) {
		op->release(op->ctx, RC_SDA, false);
		op->wait_us(op->ctx, 5);
		int stop = rc_scl_high(op);
		op->release(op->ctx, RC_SDA, true);
		op->wait_us(op->ctx, 5);
		if (stop || !op->high(op->ctx, RC_SDA)) {
			err = stop ? stop : EBUSY;
		}
	} else {
		op->release(op->ctx, RC_SDA, true);
		op->release(op->ctx, RC_SCL, true);
	}
	if (!err) *id = value;
	return err;
}

struct rc_probe_result {
	unsigned outstanding;
	uint16_t chip_id;
	bool id_read;
	int detect_error, release_error;
};

static inline int
rc_identify_main(const struct rc_sensor_ops *op, struct rc_probe_result *result)
{
	*result = (struct rc_probe_result){ 0 };
	for (unsigned i = 0; i < sizeof(rc_main_up) / sizeof(rc_main_up[0]); ++i) {
		const struct rc_step *s = &rc_main_up[i];
		result->detect_error = op->power(op->ctx, s->resource, s->value);
		if (result->detect_error) break;
		result->outstanding |= 1u << s->resource;
		if (s->delay_ms) op->wait_ms(op->ctx, s->delay_ms);
	}
	if (!result->detect_error) {
		result->detect_error = rc_read_main_id(op, &result->chip_id);
		result->id_read = result->detect_error == 0;
		if (result->id_read && result->chip_id != RC_MAIN_ID) result->detect_error = ENODEV;
	}
	for (unsigned i = 0; i < sizeof(rc_main_down) / sizeof(rc_main_down[0]); ++i) {
		const struct rc_step *s = &rc_main_down[i];
		unsigned bit = 1u << s->resource;
		if (!(result->outstanding & bit)) continue;
		int err = op->power(op->ctx, s->resource, s->value);
		if (!err) result->outstanding &= ~bit;
		else if (!result->release_error) result->release_error = err;
		if (s->delay_ms) op->wait_ms(op->ctx, s->delay_ms);
	}
	return result->release_error ? result->release_error : result->detect_error;
}

#endif

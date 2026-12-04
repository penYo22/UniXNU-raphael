/*
 * SWEET software fallback for non-HINT ARMv8.3 pointer-auth instructions.
 * This CPU has no PAuth. This file stays dependency-free for host testing.
 */
#ifndef _ARM64_SWEET_PACEMU_H_
#define _ARM64_SWEET_PACEMU_H_

#include <stdbool.h>
#include <stdint.h>

enum sweet_pac_op {
	SWEET_PAC_NONE = 0,
	SWEET_PAC_RET,
	SWEET_PAC_BR,
	SWEET_PAC_BLR,
	SWEET_PAC_LDR,
	SWEET_PAC_NOP,
	SWEET_PAC_PACGA,
};

enum sweet_pac_class {
	SWEET_PACC_RETA = 0,
	SWEET_PACC_BRA,
	SWEET_PACC_BLRA,
	SWEET_PACC_LDRA,
	SWEET_PACC_PAC,
	SWEET_PACC_AUT,
	SWEET_PACC_XPAC,
	SWEET_PACC_PACGA,
	SWEET_PACC_COUNT,
};

struct sweet_pac_insn {
	uint8_t op;
	uint8_t cls;
	uint8_t rd;
	uint8_t rn;
	uint8_t rm;
	bool writeback;
	int32_t imm;
};

static inline bool
sweet_pac_decode(uint32_t w, struct sweet_pac_insn *out)
{
	const uint8_t rd = (uint8_t)(w & 31);
	const uint8_t rn = (uint8_t)((w >> 5) & 31);
	const uint8_t rm = rd;

	*out = (struct sweet_pac_insn){ .op = SWEET_PAC_NONE };

	/* RETAA / RETAB */
	if ((w & 0xFFFFFBFFu) == 0xD65F0BFFu) {
		*out = (struct sweet_pac_insn){ .op = SWEET_PAC_RET, .cls = SWEET_PACC_RETA, .rn = 30 };
		return true;
	}

	/* BRAA/BRAAZ/BRAB/BRABZ and their BLR forms. */
	if ((w & 0xFEDFF800u) == 0xD61F0800u) {
		const bool z_form = ((w >> 24) & 1) == 0;
		if (z_form && rm != 31) {
			return false;
		}
		const bool link = ((w >> 21) & 1) != 0;
		*out = (struct sweet_pac_insn){
			.op = link ? SWEET_PAC_BLR : SWEET_PAC_BR,
			.cls = link ? SWEET_PACC_BLRA : SWEET_PACC_BRA,
			.rn = rn,
		};
		return true;
	}

	/* XPACI / XPACD overlap the PAC-class mask, so decode them first. */
	if ((w & 0xFFFFFBE0u) == 0xDAC143E0u) {
		*out = (struct sweet_pac_insn){ .op = SWEET_PAC_NOP, .cls = SWEET_PACC_XPAC, .rd = rd };
		return true;
	}

	/* PACxx/AUTxx Xd, Xn|SP; Z forms require Rn=31. */
	if ((w & 0xFFFFC000u) == 0xDAC10000u) {
		const bool z_form = ((w >> 13) & 1) != 0;
		if (z_form && rn != 31) {
			return false;
		}
		const bool aut = ((w >> 12) & 1) != 0;
		*out = (struct sweet_pac_insn){
			.op = SWEET_PAC_NOP,
			.cls = aut ? SWEET_PACC_AUT : SWEET_PACC_PAC,
			.rd = rd,
			.rn = rn,
		};
		return true;
	}

	/* PACGA Xd, Xn, Xm|SP. */
	if ((w & 0xFFE0FC00u) == 0x9AC03000u) {
		*out = (struct sweet_pac_insn){
			.op = SWEET_PAC_PACGA,
			.cls = SWEET_PACC_PACGA,
			.rd = rd,
			.rn = rn,
			.rm = (uint8_t)((w >> 16) & 31),
		};
		return true;
	}

	/* LDRAA/LDRAB Xt, [Xn|SP, #simm10*8]{!}. */
	if ((w & 0xFF200400u) == 0xF8200400u) {
		const uint32_t s10 = (((w >> 22) & 1) << 9) | ((w >> 12) & 0x1FF);
		const int32_t off = ((int32_t)(s10 << 22) >> 22) * 8;
		*out = (struct sweet_pac_insn){
			.op = SWEET_PAC_LDR,
			.cls = SWEET_PACC_LDRA,
			.rd = rd,
			.rn = rn,
			.writeback = ((w >> 11) & 1) != 0,
			.imm = off,
		};
		return true;
	}

	return false;
}

static inline uint64_t
sweet_pacga(uint64_t xn, uint64_t xm, unsigned rm)
{
	if (rm == 31) {
		return xn;
	}
	return xn ^ ((xm >> 13) | (xm << (64 - 13)));
}

struct sweet_pac_cpu {
	uint64_t x[31];
	uint64_t sp;
	uint64_t pc;
	uint32_t written;
};

enum sweet_pac_result {
	SWEET_PAC_DONE = 0,
	SWEET_PAC_FAULT,
	SWEET_PAC_UNHANDLED,
};

typedef int (*sweet_pac_load64_t)(void *ctx, uint64_t addr, uint64_t *value);

static inline uint64_t
sweet_pac_xzr(const struct sweet_pac_cpu *cpu, unsigned r)
{
	return r == 31 ? 0 : cpu->x[r];
}

static inline void
sweet_pac_set_xzr(struct sweet_pac_cpu *cpu, unsigned r, uint64_t value)
{
	if (r != 31) {
		cpu->x[r] = value;
		cpu->written |= 1u << r;
	}
}

static inline enum sweet_pac_result
sweet_pac_execute(uint32_t instr, struct sweet_pac_cpu *cpu, sweet_pac_load64_t load, void *ctx,
    uint64_t *fault_addr)
{
	struct sweet_pac_insn in;

	if (!sweet_pac_decode(instr, &in)) {
		return SWEET_PAC_UNHANDLED;
	}

	cpu->written = 0;
	switch (in.op) {
	case SWEET_PAC_RET:
		cpu->pc = cpu->x[30];
		break;
	case SWEET_PAC_BR:
		cpu->pc = sweet_pac_xzr(cpu, in.rn);
		break;
	case SWEET_PAC_BLR: {
		const uint64_t target = sweet_pac_xzr(cpu, in.rn);
		sweet_pac_set_xzr(cpu, 30, cpu->pc + 4);
		cpu->pc = target;
		break;
	}
	case SWEET_PAC_NOP:
		cpu->pc += 4;
		break;
	case SWEET_PAC_PACGA:
		sweet_pac_set_xzr(cpu, in.rd, sweet_pacga(sweet_pac_xzr(cpu, in.rn),
		    in.rm == 31 ? cpu->sp : cpu->x[in.rm], in.rm));
		cpu->pc += 4;
		break;
	case SWEET_PAC_LDR: {
		const uint64_t base = in.rn == 31 ? cpu->sp : cpu->x[in.rn];
		const uint64_t addr = base + (uint64_t)(int64_t)in.imm;
		uint64_t value = 0;

		if (load == NULL || load(ctx, addr, &value) != 0) {
			*fault_addr = addr;
			return SWEET_PAC_FAULT;
		}
		if (in.writeback) {
			if (in.rn == 31) {
				cpu->sp = addr;
				cpu->written |= 1u << 31;
			} else {
				sweet_pac_set_xzr(cpu, in.rn, addr);
			}
		}
		sweet_pac_set_xzr(cpu, in.rd, value);
		cpu->pc += 4;
		break;
	}
	default:
		return SWEET_PAC_UNHANDLED;
	}
	return SWEET_PAC_DONE;
}

static inline const char *
sweet_pac_class_name(unsigned cls)
{
	static const char *const names[SWEET_PACC_COUNT] = {
		"RETA*", "BRA*", "BLRA*", "LDRA*", "PAC*", "AUT*", "XPAC*", "PACGA",
	};
	return cls < SWEET_PACC_COUNT ? names[cls] : "?";
}

#endif /* _ARM64_SWEET_PACEMU_H_ */

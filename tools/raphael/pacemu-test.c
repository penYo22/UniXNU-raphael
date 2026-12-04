#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../xnu/patches-11215/sweet_pacemu.h"

#define CHECK(expr) do { \
	if (!(expr)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
		return 1; \
	} \
	checks++; \
} while (0)

struct load_fixture {
	uint64_t addr;
	uint64_t value;
	int fail;
};

static int
load64(void *ctx, uint64_t addr, uint64_t *value)
{
	struct load_fixture *fixture = ctx;
	if (fixture->fail || addr != fixture->addr) {
		return -1;
	}
	*value = fixture->value;
	return 0;
}

int
main(void)
{
	unsigned checks = 0;
	struct sweet_pac_insn decoded;
	struct sweet_pac_cpu cpu;
	uint64_t fault_addr = 0;

	CHECK(sweet_pac_decode(0xD65F0BFFu, &decoded));
	CHECK(decoded.op == SWEET_PAC_RET && decoded.cls == SWEET_PACC_RETA);
	CHECK(sweet_pac_decode(0xD65F0FFFu, &decoded));
	CHECK(decoded.op == SWEET_PAC_RET && decoded.cls == SWEET_PACC_RETA);
	CHECK(!sweet_pac_decode(0xD65F03C0u, &decoded));
	CHECK(!sweet_pac_decode(0xFFFFFFFFu, &decoded));

	CHECK(sweet_pac_decode(0xD71F0801u, &decoded)); /* BRAA X0, X1 */
	CHECK(decoded.op == SWEET_PAC_BR && decoded.cls == SWEET_PACC_BRA && decoded.rn == 0);
	CHECK(sweet_pac_decode(0xD61F081Fu, &decoded)); /* BRAAZ X0 */
	CHECK(decoded.op == SWEET_PAC_BR && decoded.rn == 0);
	CHECK(!sweet_pac_decode(0xD61F081Eu, &decoded)); /* malformed zero form */
	CHECK(sweet_pac_decode(0xD73F0801u, &decoded)); /* BLRAA X0, X1 */
	CHECK(decoded.op == SWEET_PAC_BLR && decoded.cls == SWEET_PACC_BLRA);

	CHECK(sweet_pac_decode(0xDAC10020u, &decoded)); /* PACIA X0, X1 */
	CHECK(decoded.op == SWEET_PAC_NOP && decoded.cls == SWEET_PACC_PAC);
	CHECK(sweet_pac_decode(0xDAC11020u, &decoded)); /* AUTIA X0, X1 */
	CHECK(decoded.op == SWEET_PAC_NOP && decoded.cls == SWEET_PACC_AUT);
	CHECK(sweet_pac_decode(0xDAC143E0u, &decoded)); /* XPACI X0 */
	CHECK(decoded.op == SWEET_PAC_NOP && decoded.cls == SWEET_PACC_XPAC);
	CHECK(sweet_pac_decode(0x9AC23020u, &decoded)); /* PACGA X0, X1, X2 */
	CHECK(decoded.op == SWEET_PAC_PACGA && decoded.cls == SWEET_PACC_PACGA);

	/*
	 * Saved WebKit crash: outputs/device-diagnostics/
	 * com.apple.WebKit.WebContent-2026-11-30-120627.ips reports
	 * EXC_BAD_INSTRUCTION at 0xD65F0FFF, PC 0x157E078040C4,
	 * LR 0x19CB07390. RETAB must behave as RET on this CPU.
	 */
	memset(&cpu, 0, sizeof(cpu));
	cpu.pc = 0x157E078040C4ULL;
	cpu.x[30] = 0x19CB07390ULL;
	CHECK(sweet_pac_execute(0xD65F0FFFu, &cpu, NULL, NULL, &fault_addr) == SWEET_PAC_DONE);
	CHECK(cpu.pc == 0x19CB07390ULL && cpu.written == 0);

	memset(&cpu, 0, sizeof(cpu));
	cpu.pc = 0x3000;
	cpu.x[0] = 0x4000;
	CHECK(sweet_pac_execute(0xD71F0801u, &cpu, NULL, NULL, &fault_addr) == SWEET_PAC_DONE);
	CHECK(cpu.pc == 0x4000 && cpu.written == 0);

	memset(&cpu, 0, sizeof(cpu));
	cpu.pc = 0x5000;
	cpu.x[0] = 0x6000;
	cpu.x[30] = 0x7777;
	CHECK(sweet_pac_execute(0xD73F0801u, &cpu, NULL, NULL, &fault_addr) == SWEET_PAC_DONE);
	CHECK(cpu.pc == 0x6000 && cpu.x[30] == 0x5004 && cpu.written == (1u << 30));

	memset(&cpu, 0, sizeof(cpu));
	cpu.pc = 0x7000;
	cpu.x[1] = 0x0123456789ABCDEFULL;
	cpu.x[2] = 0xFEDCBA9876543210ULL;
	CHECK(sweet_pac_execute(0x9AC23020u, &cpu, NULL, NULL, &fault_addr) == SWEET_PAC_DONE);
	CHECK(cpu.x[0] == sweet_pacga(0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL, 2));
	CHECK(cpu.pc == 0x7004 && cpu.written == 1u);

	{
		struct load_fixture fixture = { .addr = 0x8008, .value = 0xAABBCCDDEEFF0011ULL };
		memset(&cpu, 0, sizeof(cpu));
		cpu.pc = 0x8000;
		cpu.x[1] = 0x8000;
		CHECK(sweet_pac_decode(0xF8201C20u, &decoded)); /* LDRAA X0, [X1, #8]! */
		CHECK(decoded.op == SWEET_PAC_LDR && decoded.writeback && decoded.imm == 8);
		CHECK(sweet_pac_execute(0xF8201C20u, &cpu, load64, &fixture, &fault_addr) == SWEET_PAC_DONE);
		CHECK(cpu.x[0] == fixture.value && cpu.x[1] == 0x8008 && cpu.pc == 0x8004);
		CHECK(cpu.written == ((1u << 0) | (1u << 1)));
	}

	{
		struct load_fixture fixture = { .addr = 0x9000, .value = 0, .fail = 1 };
		memset(&cpu, 0, sizeof(cpu));
		cpu.pc = 0x9000;
		cpu.x[1] = 0x9000;
		CHECK(sweet_pac_execute(0xF8200420u, &cpu, load64, &fixture, &fault_addr) == SWEET_PAC_FAULT);
		CHECK(fault_addr == 0x9000 && cpu.pc == 0x9000 && cpu.x[1] == 0x9000);
	}

	memset(&cpu, 0, sizeof(cpu));
	cpu.pc = 0xA000;
	CHECK(sweet_pac_execute(0xD65F03C0u, &cpu, NULL, NULL, &fault_addr) == SWEET_PAC_UNHANDLED);
	CHECK(cpu.pc == 0xA000);

	printf("PASS pacemu: %u checks\n", checks);
	return 0;
}

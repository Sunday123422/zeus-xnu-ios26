#!/usr/bin/env python3
"""SMP timebase alignment for NEGRONI (Gunyah per-vCPU CNTVOFF skew).

- osfmk/arm64/cpu.c: boot/secondary handshake helpers; keep the synced per-CPU
  base in cpu_timebase_init(FALSE).
- osfmk/arm/arm_init.c: secondary calls the handshake at the top of arm_init_cpu.
- iokit/Kernel/arm/NegroniCPU.cpp: startAll runs the boot half per secondary.
- osfmk/arm64/machine_routines.c: with cpus>1 EL0 CNTVCT is not a valid shared
  clock, so report USER_TIMEBASE_NONE (libsystem uses the mach traps, which
  return kernel mach_absolute_time(), now aligned per CPU).
"""
import pathlib, shutil, sys

ROOT = pathlib.Path("/Users/qw/zeus-build/zeus-xnu-ios26/out/kernel/local-ios26/dxb/xnu")

def edit(rel, old, new, count=1):
    p = ROOT / rel
    s = p.read_text()
    n = s.count(old)
    if n != count:
        raise SystemExit(f"{rel}: anchor count {n} != {count}: {old[:80]!r}")
    s = s.replace(old, new, count)
    p.write_text(s)
    print(f"patched {rel} ({len(old)} -> {len(new)})")

HELPERS = r'''
#if defined(NEGRONI)
/*
 * SMP timebase alignment.  Under Gunyah each vCPU reads a virtual counter
 * (CNTVCT_EL0) with a different CNTVOFF: a boot measured them 0.214 s apart
 * and constant over 300 s.  mach_absolute_time() is ml_get_hwclock() +
 * getCpuDatap()->cpu_base_timebase, so the scheduler's absolute deadlines
 * from one CPU look in the past on another and the timer/IPI storm starts
 * as soon as a secondary runs.  The boot CPU brackets the secondary's read
 * (c_before / c_after) at bring-up and publishes the secondary's
 * cpu_base_timebase so both clocks report the same global time.
 */
struct negroni_tb_sync_slot {
	uint32_t ready;
	uint32_t go;
	uint32_t done;
	uint32_t result_ready;
	uint64_t c_sec;
	uint64_t c_before;
	uint64_t c_after;
	uint64_t sec_base;
};
static struct negroni_tb_sync_slot negroni_tb_sync[MAX_CPUS];

#define NEGRONI_TB_TIMEOUT_TICKS ((uint64_t)19200000 * 5)

uint64_t
negroni_timebase_sync_secondary(void)
{
	unsigned int cpu = getCpuDatap()->cpu_number;
	struct negroni_tb_sync_slot *s;
	uint64_t start, now;

	if (cpu == 0 || cpu >= MAX_CPUS) {
		panic("NEGRONI timebase: unexpected secondary cpu=%u", cpu);
	}
	s = &negroni_tb_sync[cpu];
	__atomic_store_n(&s->ready, 1u, __ATOMIC_RELEASE);
	start = ml_get_hwclock();
	while (__atomic_load_n(&s->go, __ATOMIC_ACQUIRE) == 0) {
		now = ml_get_hwclock();
		if (now - start > NEGRONI_TB_TIMEOUT_TICKS) {
			panic("NEGRONI timebase: cpu=%u no go from boot CPU", cpu);
		}
	}
	__atomic_store_n(&s->c_sec, ml_get_hwclock(), __ATOMIC_RELAXED);
	__atomic_store_n(&s->done, 1u, __ATOMIC_RELEASE);
	start = ml_get_hwclock();
	while (__atomic_load_n(&s->result_ready, __ATOMIC_ACQUIRE) == 0) {
		now = ml_get_hwclock();
		if (now - start > NEGRONI_TB_TIMEOUT_TICKS) {
			panic("NEGRONI timebase: cpu=%u no result from boot CPU", cpu);
		}
	}
	return __atomic_load_n(&s->sec_base, __ATOMIC_RELAXED);
}

uint64_t
negroni_timebase_sync_boot(unsigned int cpu)
{
	struct negroni_tb_sync_slot *s;
	uint64_t start, now, c0, c2, mid, boot_base, base;

	if (cpu == 0 || cpu >= MAX_CPUS) {
		panic("NEGRONI timebase: bad sync cpu=%u", cpu);
	}
	s = &negroni_tb_sync[cpu];
	start = ml_get_hwclock();
	while (__atomic_load_n(&s->ready, __ATOMIC_ACQUIRE) == 0) {
		now = ml_get_hwclock();
		if (now - start > NEGRONI_TB_TIMEOUT_TICKS) {
			panic("NEGRONI timebase: cpu=%u not ready for sync", cpu);
		}
	}
	c0 = ml_get_hwclock();
	__atomic_store_n(&s->c_before, c0, __ATOMIC_RELAXED);
	__atomic_store_n(&s->go, 1u, __ATOMIC_RELEASE);
	start = ml_get_hwclock();
	while (__atomic_load_n(&s->done, __ATOMIC_ACQUIRE) == 0) {
		now = ml_get_hwclock();
		if (now - start > NEGRONI_TB_TIMEOUT_TICKS) {
			panic("NEGRONI timebase: cpu=%u no reply", cpu);
		}
	}
	c2 = ml_get_hwclock();
	__atomic_store_n(&s->c_after, c2, __ATOMIC_RELAXED);
	mid = c0 + ((c2 - c0) >> 1);
	boot_base = getCpuDatap()->cpu_base_timebase;
	base = mid + boot_base - __atomic_load_n(&s->c_sec, __ATOMIC_RELAXED);
	__atomic_store_n(&s->sec_base, base, __ATOMIC_RELAXED);
	__atomic_store_n(&s->result_ready, 1u, __ATOMIC_RELEASE);
	return base;
}
#endif


void
cpu_timebase_init(boolean_t from_boot)
'''

edit("osfmk/arm64/cpu.c",
     "\n\nvoid\ncpu_timebase_init(boolean_t from_boot)\n",
     HELPERS)

edit("osfmk/arm64/cpu.c",
     "\tcdp->cpu_decrementer = 0x7FFFFFFFUL;\n"
     "\tcdp->cpu_timebase = timebase_offset;\n"
     "\tcdp->cpu_base_timebase = rtclock_base_abstime;\n",
     "\tcdp->cpu_decrementer = 0x7FFFFFFFUL;\n"
     "\tcdp->cpu_timebase = timebase_offset;\n"
     "#if defined(NEGRONI)\n"
     "\t/* A cold-brought-up secondary already has the Gunyah-aligned base from\n"
     "\t * negroni_timebase_sync_secondary() in arm_init_cpu(). */\n"
     "\tif (from_boot || cdp == &BootCpuData || ml_is_quiescing()) {\n"
     "\t\tcdp->cpu_base_timebase = rtclock_base_abstime;\n"
     "\t}\n"
     "#else\n"
     "\tcdp->cpu_base_timebase = rtclock_base_abstime;\n"
     "#endif\n")

edit("osfmk/arm/arm_init.c",
     "\tos_atomic_andnot(&cpu_data_ptr->cpu_flags, SleepState, relaxed);\n"
     "\n"
     "\n"
     "\tmachine_set_current_thread(cpu_data_ptr->cpu_active_thread);\n",
     "\tos_atomic_andnot(&cpu_data_ptr->cpu_flags, SleepState, relaxed);\n"
     "\n"
     "\n"
     "\tmachine_set_current_thread(cpu_data_ptr->cpu_active_thread);\n"
     "#if defined(NEGRONI)\n"
     "\t/* Gunyah CNTVOFF differs per vCPU: align this CPU's counter with the boot CPU\n"
     "\t * before anything reads mach_absolute_time() (cpu_timebase_init keeps it). */\n"
     "\tif (cpu_data_ptr != &BootCpuData) {\n"
     "\t\textern uint64_t negroni_timebase_sync_secondary(void);\n"
     "\t\tcpu_data_ptr->cpu_base_timebase = negroni_timebase_sync_secondary();\n"
     "\t}\n"
     "#endif\n")

edit("iokit/Kernel/arm/NegroniCPU.cpp",
     'extern "C" void negroni_top_start(void);        /* osfmk/kern/negroni_top.c (0382) */\n',
     'extern "C" void negroni_top_start(void);        /* osfmk/kern/negroni_top.c (0382) */\n'
     'extern "C" uint64_t negroni_timebase_sync_boot(unsigned int cpu); /* osfmk/arm64/cpu.c (SMP timebase) */\n')

edit("iokit/Kernel/arm/NegroniCPU.cpp",
     "\tfor (unsigned int i = 0; i < ncpu; i++) {\n"
     "\t\tNegroniCPU *cpu = __atomic_load_n(&negroni_cpus[i], __ATOMIC_ACQUIRE);\n"
     "\t\t/* xnu-12377 boots every CPU inside ml_processor_register; the\n",
     "\tfor (unsigned int i = 0; i < ncpu; i++) {\n"
     "\t\tNegroniCPU *cpu = __atomic_load_n(&negroni_cpus[i], __ATOMIC_ACQUIRE);\n"
     "\t\tif (i != 0) {\n"
     "\t\t\tuint64_t tbbase = negroni_timebase_sync_boot(i);\n"
     "\t\t\tIOLog(\"NEGRONI CPU: cpu=%u timebase synced base=0x%llx\\n\",\n"
     "\t\t\t    i, (unsigned long long)tbbase);\n"
     "\t\t}\n"
     "\t\t/* xnu-12377 boots every CPU inside ml_processor_register; the\n")

edit("osfmk/arm64/machine_routines.c",
     "uint8_t\nuser_timebase_type(void)\n{\n#if HAS_ACNTVCT\n",
     "uint8_t\nuser_timebase_type(void)\n{\n"
     "#if defined(NEGRONI)\n"
     "\tuint32_t negroni_cpus = 1;\n"
     "\tif (PE_parse_boot_argn(\"cpus\", &negroni_cpus, sizeof(negroni_cpus)) &&\n"
     "\t    negroni_cpus > 1) {\n"
     "\t\t/* Gunyah CNTVOFF differs per vCPU; EL0 CNTVCT reads would disagree\n"
     "\t\t * between CPUs.  With USER_TIMEBASE_NONE libsystem uses the mach traps,\n"
     "\t\t * which return the kernel's per-CPU aligned mach_absolute_time(). */\n"
     "\t\treturn USER_TIMEBASE_NONE;\n"
     "\t}\n"
     "#endif\n"
     "#if HAS_ACNTVCT\n")

print("SMP_PATCH_OK")

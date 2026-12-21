/* HakiosGPU C ABI dispatch backed by the SM8750 Adreno 830 driver. */
#include "adreno8_private.h"
#include "adreno8_bo_private.h"
#include "adreno8_context_private.h"
#include "adreno8_hwsched_private.h"
#include "../board.h"
#include <sys/board/input.h>

extern bool HakiosGPUStartChecked(void);
extern uint32_t gpu_log;
static const struct hakios_gpu_backend adreno8_gpu_backend;

bool
adreno8_step_service(void)
{
	if (!hakios_board_has(HAKIOS_HAS_GPU_A830) || !adreno8_gpu8_keep || adreno8_gpu8_return) {
		adreno8_say("adreno8: HakiosGPU requires the gpu-a830 board feature, keep=1 and return=0\n");
		return false;
	}
	if (!adreno8_bo_enable()) {
		adreno8_say("adreno8: HakiosGPU external BO enable was refused\n");
		return false;
	}
	adreno8_hfi_irq_attach();
	PE_parse_boot_argn("gpu_log", &gpu_log, sizeof(gpu_log));
	hakios_gpu_register_backend(&adreno8_gpu_backend);
	if (!HakiosGPUStartChecked()) {
		hakios_gpu_register_backend(NULL);
		adreno8_say("adreno8: HakiosGPU service registration failed\n");
		adreno8_bo_stop();
		return false;
	}
	adreno8_dvfs_enable();
	adreno8_say("adreno8: HakiosGPU registered with A830 BOs and standard HWSCHED submission\n");
	return true;
}

static bool
a8_dispatch_active(void)
{
	return hakios_board_has(HAKIOS_HAS_GPU_A830) && adreno8_bo_ready();
}

static bool
a8_dispatch_parameter(uint32_t which, uint64_t *value)
{
	if (!a8_dispatch_active() || value == NULL) {
		return false;
	}
	switch (which) {
	case 0x01: *value = 830; break;                 /* GPU_ID */
	case 0x02: *value = 0xc00000; break;            /* GMEM_SIZE: vendor gen8_0_1 */
	case 0x03: *value = 0x44050001; break;          /* CHIP_ID: Adreno 830 */
	case 0x04: *value = adreno8_gx_hz[adreno8_gx_count - 1]; break; /* MAX_FREQ */
	case 0x06: *value = 0x04000000; break;          /* GMEM_BASE */
	case 0x07: *value = 1; break;                   /* PRIORITIES: RB0 only */
	case 0x08:                                      /* PP_PGTABLE */
	case 0x09:                                      /* FAULTS: unhealthy state is rejected above */
	case 0x0a:                                      /* SUSPENDS: no suspend transition */
	case 0x11: *value = 0; break;                   /* RAYTRACING: unavailable */
	case 0x10: *value = 16; break;                  /* HIGHEST_BANK_BIT: vendor gen8_0_1 */
	case 0x14: *value = 0x1fffffffff000ULL; break;  /* UCHE_TRAP_BASE */
	default: return false;
	}
	return true;
}

static uint64_t
a8_dispatch_address(uint64_t size)
{
	return a8_dispatch_active() ? adreno8_bo_reserve(size) : 0;
}

static void
a8_dispatch_address_free(uint64_t address, uint64_t size)
{
	if (hakios_board_has(HAKIOS_HAS_GPU_A830)) {
		(void)adreno8_bo_release(address, size);
	}
}

static void
a8_dispatch_space(uint64_t *used, uint32_t *live, uint64_t *largest, unsigned *holes,
    unsigned *most, uint64_t *lost, uint32_t *refused)
{
	*used = *largest = *lost = 0;
	*live = *holes = *most = *refused = 0;
}

static bool
a8_dispatch_map(uint64_t address, uint64_t phys, bool read_only)
{
	return a8_dispatch_active() && adreno8_bo_map(address, phys, read_only);
}

static bool
a8_dispatch_mapped(void)
{
	return a8_dispatch_active() && adreno8_bo_commit();
}

static bool
a8_dispatch_unmap(uint64_t address, uint64_t size)
{
	return a8_dispatch_active() && adreno8_bo_unmap(address, size);
}

static void
a8_dispatch_to_memory(void *start, uint64_t size)
{
	if (hakios_board_has(HAKIOS_HAS_GPU_A830)) {
		adreno8_to_memory((vm_offset_t)start, size);
	}
}

static uint32_t
a8_dispatch_submit(const uint64_t *addresses, const uint32_t *words, uint32_t count)
{
	uint32_t fence;

	if (!a8_dispatch_active()) {
		return 0;
	}
	adreno8_dvfs_lock();
	adreno8_speed_tick();
	fence = adreno8_context_submit(addresses, words, count);
	adreno8_dvfs_unlock();
	return fence;
}

static bool
a8_dispatch_done(uint32_t fence)
{
	return a8_dispatch_active() && adreno8_context_done(fence);
}

static uint32_t
a8_dispatch_irqs(void)
{
	return a8_dispatch_active() ? adreno8_hfi_irq_count() : 0;
}

static void
a8_dispatch_pause(uint32_t seen, uint32_t poll_us, uint32_t longest_us)
{
	if (a8_dispatch_active()) {
		adreno8_hfi_irq_pause(seen, poll_us, longest_us);
	} else {
		delay_for_interval(poll_us, NSEC_PER_USEC);
	}
}

static uint32_t
a8_dispatch_last(void)
{
	return a8_dispatch_active() ? adreno8_context_last() : 0;
}

static uint32_t
a8_dispatch_retired(void)
{
	return a8_dispatch_active() ? adreno8_context_retired() : 0;
}

static uint32_t
a8_dispatch_context_depth(void)
{
	return a8_dispatch_active() ? adreno8_context_depth() : 0;
}

static void
a8_dispatch_speed(uint32_t *mhz, uint32_t *changes)
{
	*mhz = *changes = 0;
	if (hakios_board_has(HAKIOS_HAS_GPU_A830)) {
		adreno8_speed_state(mhz, changes);
	}
}

static void
a8_dispatch_worked(uint64_t *microseconds, uint32_t *submissions, uint32_t by[7])
{
	if (!hakios_board_has(HAKIOS_HAS_GPU_A830)) {
		*microseconds = 0;
		*submissions = 0;
		for (unsigned i = 0; i < 7; i++) {
			by[i] = 0;
		}
		return;
	}
	adreno8_hfi_worked(microseconds, submissions, by);
}

static void
a8_dispatch_report(const char *why)
{
	if (!hakios_board_has(HAKIOS_HAS_GPU_A830)) {
		return;
	}
	adreno8_dvfs_lock();
	adreno8_say("adreno8: HakiosGPU %s; last timestamp %u, retired %u; SMMU fault %u\n",
	    why, adreno8_context_last(), adreno8_context_retired(), adreno8_gpu_faulted());
	for (unsigned i = 0; i < 30 && adreno8_hfi_poll(); i++) {
		if (adreno8_gpu_faulted() == 0 &&
		    (int32_t)(adreno8_context_retired() - adreno8_context_last()) >= 0) {
			break;
		}
		adreno8_sleep_us(100000);
	}
	if (adreno8_gpu_faulted() == 0 &&
	    (int32_t)(adreno8_context_retired() - adreno8_context_last()) >= 0) {
		adreno8_say("adreno8: HakiosGPU completed late (retired %u, last %u, fault 0); continuing without stopping GPU\n",
		    adreno8_context_retired(), adreno8_context_last());
		adreno8_dvfs_unlock();
		return;
	}
	adreno8_gpu_hang_dump();
	adreno8_bo_stop();
	adreno8_dvfs_unlock();
}

static bool
a8_dispatch_recover(void)
{
	return false;
}

static void
a8_dispatch_stop(void)
{
	if (!hakios_board_has(HAKIOS_HAS_GPU_A830)) {
		return;
	}
	adreno8_speed_quiesce();
	adreno8_dvfs_lock();
	if (adreno8_bo_ready()) {
		(void)adreno8_context_close();
	}
	adreno8_bo_stop();
	adreno8_dvfs_unlock();
}

static const struct hakios_gpu_backend adreno8_gpu_backend = {
	.ready = a8_dispatch_active,
	.parameter = a8_dispatch_parameter,
	.address = a8_dispatch_address,
	.address_free = a8_dispatch_address_free,
	.space = a8_dispatch_space,
	.map = a8_dispatch_map,
	.mapped = a8_dispatch_mapped,
	.unmap = a8_dispatch_unmap,
	.to_memory = a8_dispatch_to_memory,
	.submit = a8_dispatch_submit,
	.done = a8_dispatch_done,
	.irqs = a8_dispatch_irqs,
	.pause = a8_dispatch_pause,
	.last = a8_dispatch_last,
	.retired = a8_dispatch_retired,
	.context_depth = a8_dispatch_context_depth,
	.speed = a8_dispatch_speed,
	.worked = a8_dispatch_worked,
	.report = a8_dispatch_report,
	.recover = a8_dispatch_recover,
	.stop = a8_dispatch_stop,
};

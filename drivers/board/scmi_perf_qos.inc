/*
 * Lock-free XNU QoS state_update policy for scmi_perf=3, included by scmi_perf.c
 * before scmi_perf_gov.inc.
 *
 *   - Registers SCHED_PERFCONTROL_CALLBACKS_VERSION_7 only when scmi_perf=3 starts
 *     (work_interval_notify is NULL because 0004-mach.patch rejects non-CoreAudio WI ops).
 *   - STRICT SCHEDULER SAFETY: state_update executes in XNU scheduler context; it uses
 *     pure __atomic_* operations ONLY (no locks, no thread_wakeup(), no kprintf/logging)
 *     and short-circuits when gov_stopping is set.
 */

#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <pexpert/arm64/board_config.h>
#if defined(GENERIC_PSCI_SMP)
extern void psci_smp_idle_inhibit_until(uint64_t deadline); /* osfmk/arm64/psci_smp.c */
#endif

#define QOS_MAX_CPUS            16
#define QOS_UI_ACTIVE_MS        100
#define QOS_C4_INHIBIT_MS       50

static bool qos_registered;
static uint32_t qos_cpu_domain[QOS_MAX_CPUS];
static uint64_t qos_ui_expiry_at[SCMI_DOMAINS_MAX];
static uint32_t qos_ui_quanta[SCMI_DOMAINS_MAX];
static uint64_t qos_ui_active_abs;
static uint64_t qos_c4_inhibit_abs;

static inline void
qos_max_u64(uint64_t *slot, uint64_t val)
{
	uint64_t cur = __atomic_load_n(slot, __ATOMIC_RELAXED);

	while (cur < val &&
	    !__atomic_compare_exchange_n(slot, &cur, val, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}

static void
qos_state_update(perfcontrol_event event, uint32_t cpu_id, uint64_t timestamp,
    __unused uint32_t flags, struct perfcontrol_thread_data *thr_data,
    __unused uint64_t *timeout_ticks)
{
	uint32_t d;

	if (__atomic_load_n(&gov_stopping, __ATOMIC_ACQUIRE)) {
		return;
	}
	if (event != QUANTUM_EXPIRY || thr_data == NULL ||
	    thr_data->perfctl_class < PERFCONTROL_CLASS_USER_INITIATED ||
	    cpu_id >= QOS_MAX_CPUS) {
		return;
	}
#if defined(GENERIC_PSCI_SMP)
	if (qos_c4_inhibit_abs != 0) {
		psci_smp_idle_inhibit_until(timestamp + qos_c4_inhibit_abs);
	}
#endif
	d = __atomic_load_n(&qos_cpu_domain[cpu_id], __ATOMIC_RELAXED);
	if (d >= scmi_domains) {
		return;
	}
	qos_max_u64(&qos_ui_expiry_at[d], timestamp);
	__atomic_fetch_add(&qos_ui_quanta[d], 1, __ATOMIC_RELAXED);
}

static struct sched_perfcontrol_callbacks qos_cbs = {
	.version = SCHED_PERFCONTROL_CALLBACKS_VERSION_7,
	.work_interval_notify = NULL,
	.state_update = qos_state_update,
};

static void
qos_register(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();

	if (qos_registered) {
		return;
	}
	nanoseconds_to_absolutetime((uint64_t)QOS_UI_ACTIVE_MS * NSEC_PER_MSEC, &qos_ui_active_abs);
#if defined(GENERIC_PSCI_SMP)
	nanoseconds_to_absolutetime((uint64_t)QOS_C4_INHIBIT_MS * NSEC_PER_MSEC, &qos_c4_inhibit_abs);
#endif
	for (unsigned i = 0; i < QOS_MAX_CPUS; i++) {
		qos_cpu_domain[i] = SCMI_DOMAINS_MAX;
	}
	for (unsigned i = 0; i < topology->num_cpus && i < QOS_MAX_CPUS; i++) {
		uint32_t d = (topology->cpus[i].phys_id >> 16) & 0xff;

		if (d < scmi_domains) {
			__atomic_store_n(&qos_cpu_domain[i], d, __ATOMIC_RELAXED);
		}
	}
	sched_perfcontrol_register_callbacks(&qos_cbs, 0);
	qos_registered = true;
	hakios_say("scmi-qos: registered v7 state_update (ui %u ms)\n", QOS_UI_ACTIVE_MS);
}

static inline bool
qos_ui_expiry_recent(unsigned d, uint64_t now)
{
	uint64_t exp = __atomic_load_n(&qos_ui_expiry_at[d], __ATOMIC_RELAXED);

	return exp != 0 && now >= exp && now - exp <= qos_ui_active_abs;
}

static inline uint32_t
qos_take_ui_quanta(unsigned d)
{
	return __atomic_exchange_n(&qos_ui_quanta[d], 0, __ATOMIC_RELAXED);
}

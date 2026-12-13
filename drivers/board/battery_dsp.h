#ifndef HAKIOS_BATTERY_DSP_H
#define HAKIOS_BATTERY_DSP_H

#include <stdbool.h>
#include <stdint.h>
#include <mach/mach_types.h>
#include <sys/board/audio.h>

uint32_t batt_dsp_ipcc_take(vm_offset_t base, uint32_t client);
void batt_dsp_gpr_tap(void (*tap)(const uint8_t *data, uint32_t length));
void batt_dsp_gpr_events(hakios_apr_events_t handler);
int batt_dsp_qrtr_data(const void *data, uint32_t length, uint32_t from_port, uint32_t to_node, uint32_t to_port);
int batt_dsp_gpr_send(const void *packet, uint32_t length);
bool batt_dsp_gpr_send_wait(uint32_t src_port, uint32_t dst_port, uint32_t token, uint32_t opcode,
    const void *payload, uint32_t length, uint32_t wait_ms, struct hakios_apr_answer *answer);
bool batt_dsp_audio_up(void);
bool batt_dsp_alive(void);
uint64_t batt_dsp_smem_phys(void);
const uint8_t *batt_dsp_fw_file(const char *name, uint64_t *size);
void batt_dsp_fw_free(const uint8_t *data, uint64_t size);
int batt_dsp_mailbox_send(const char *text);
bool batt_dsp_up(void);
void hakios_battery_adsp_init(void);
void hakios_battery_adsp_stop(void);
void hakios_battery_adsp_quiesce(void);

#endif /* HAKIOS_BATTERY_DSP_H */

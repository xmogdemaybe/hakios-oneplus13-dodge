#ifndef HAKIOS_BATTERY_DSP_H
#define HAKIOS_BATTERY_DSP_H

#include <stdbool.h>
#include <stdint.h>
#include <mach/mach_types.h>

uint32_t batt_dsp_ipcc_take(vm_offset_t base, uint32_t client);
void batt_dsp_gpr_tap(void (*tap)(const uint8_t *data, uint32_t length));
int batt_dsp_qrtr_data(const void *data, uint32_t length, uint32_t from_port, uint32_t to_node, uint32_t to_port);
int batt_dsp_gpr_send(const void *packet, uint32_t length);
bool batt_dsp_audio_up(void);
int batt_dsp_mailbox_send(const char *text);
bool batt_dsp_up(void);
void hakios_battery_adsp_init(void);
void hakios_battery_adsp_stop(void);
void hakios_battery_adsp_quiesce(void);

#endif /* HAKIOS_BATTERY_DSP_H */

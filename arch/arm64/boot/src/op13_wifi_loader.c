/* Part of the loader (included by loader.c after usb.c): WCN7850 PCIe + MHI bring-up and DMA lease handoff. */

static uint64_t
uefi_page_translation(uint64_t address)
{
	uint64_t par;
	__asm__ volatile ("at s1e1r, %1\nisb\nmrs %0, par_el1" : "=r" (par) : "r" (address) : "memory");
	return par;
}

static int op13_wifi_boot_ready;
static int op13_wifi_auto_mode;
static unsigned op13_wifi_wmi_mailbox_size;
static uint8_t op13_wifi_wmi_mailbox[6300];
static int download_to_wmi;

static void
op13_wifi_fb_reply(const char *code, const char *text)
{
	if (!op13_wifi_auto_mode) {
		fb_reply(code, text);
	}
}
#define fb_reply op13_wifi_fb_reply

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wformat"

#define OP13_MHI_RDDM_PREARM 1

#include "op13_wifi/mhi_uefi_compat.c"
#include "op13_wifi/mhi_host.c"
#include "op13_wifi/op13_slider_rpmh.h"
#include "op13_wifi/op13_wifi_clocks.inc"
#include "op13_wifi/op13_wifi_mapping.inc"
#include "op13_wifi/op13_wifi_cesta_probe.inc"
#include "op13_wifi/op13_wifi_phy_probe.inc"
#include "op13_wifi/op13_wifi_aop_pdc.inc"
#include "op13_wifi/op13_wifi_link_probe.inc"
#include "op13_wifi/op13_wifi_files.h"
#include "op13_wifi/op13_wifi_mhi_survey.inc"
#include "op13_wifi/op13_wifi_smmu_globals.inc"
#include "op13_wifi/op13_wifi_dma_map.inc"
#include "op13_wifi/op13_wifi_dma_clocks.inc"
#include "op13_wifi/op13_wifi_bhi.inc"
#include "op13_wifi/op13_wifi_mhi_runtime.inc"
#include "op13_wifi/op13_wifi_ce_rings.inc"
#include "op13_wifi/op13_wifi_radio.inc"
#include "op13_wifi/op13_wifi_handoff.inc"
#include "op13_wifi/op13_wifi_rails.inc"

#pragma clang diagnostic pop

/* 32 KiB buffer so rounding up to a 16 KiB boundary leaves a full 16 KiB lease page (PE/COFF max align is 8 KiB). */
static uint8_t op13_wifi_lease_storage[0x8000] __attribute__((aligned(4096)));

static uint64_t
op13_wifi_lease_page(void)
{
	return ((uint64_t)(uintptr_t)op13_wifi_lease_storage + 0x3fffULL) & ~0x3fffULL;
}

static int
op13_wifi_publish_transfer(void)
{
	if (!op13_wifi_boot_ready) {
		return 0;
	}
	uint64_t pa = op13_wifi_lease_page();
	if (!pa || (pa & 0x3fff) || op13_wifi_handoff_snapshot.flags != OP13_MHI_TRANSFER) {
		return -1;
	}
	struct mhi_host checked;
	if (op13_mhi_adopt(&checked, &op13_wifi_handoff_snapshot,
	    (void *)(uintptr_t)op13_wifi_dma_pool,
	    op13_wifi_mhi_host.ops, op13_wifi_mhi_host.context, 0)) {
		return -2;
	}
	memcpy((void *)(uintptr_t)(pa + 256), &op13_wifi_handoff_snapshot, sizeof(op13_wifi_handoff_snapshot));
	clean_dcache(pa, pa + 0x4000);
	print("op13-wifi-handoff: immutable transfer published at lease %x; MHI owner quiesced\n", pa);
	return 0;
}

static const char *
op13_wifi_clocks_on(void)
{
	volatile uint32_t *g = (volatile uint32_t *)0x00100000;

	g[0x52010 / 4] |= (1u << 20) | (1u << 21);
	g[0x5214c / 4] &= ~7u;
	g[0x6b004 / 4] &= ~1u;
	g[0x6c000 / 4] &= ~1u;

	int core_ok = 0, phy_ok = 0;
	for (int i = 0; i < 200; i++) {
		if (!core_ok && (g[0x6b008 / 4] & (1u << 16))) core_ok = 1;
		if (!phy_ok && (g[0x6c004 / 4] & (1u << 16))) phy_ok = 1;
		if (core_ok && phy_ok) break;
		BS->stall(1000);
	}
	print("wifi-clocks: GDSC core=%d phy=%d\n", (uint64_t)core_ok, (uint64_t)phy_ok);
	if (!core_ok || !phy_ok) {
		return "GDSC timeout";
	}

	for (int r = 0; r < 2; r++) {
		uint32_t cmd_off = r == 0 ? 0x6b084 : 0x6b068;
		uint32_t cfg = r == 0 ? 0x001 : 0x605;
		g[cmd_off / 4] |= (1u << 1);
		int ok = 0;
		for (int i = 0; i < 200; i++) {
			if (!(g[cmd_off / 4] & (1u << 31))) { ok = 1; break; }
			BS->stall(1000);
		}
		if (!ok) return "RCG root";
		g[(cmd_off + 4) / 4] = cfg;
		g[cmd_off / 4] |= 1u;
		ok = 0;
		for (int i = 0; i < 200; i++) {
			if (!(g[cmd_off / 4] & 1u)) { ok = 1; break; }
			BS->stall(1000);
		}
		if (!ok) return "RCG update";
	}

	*(volatile uint32_t *)0x0f204008 |= 1;
	BS->stall(1000);

	g[0x52008 / 4] |= 0x6f;
	g[0x52000 / 4] |= (1u << 12) | (1u << 19) | (1u << 22);
	static const uint32_t br[] = { 0x6b020, 0x6b040, 0x6b044, 0x6b01c, 0x6b064, 0x10058 };
	for (int i = 0; i < 6; i++) {
		int ok = 0;
		for (int j = 0; j < 300; j++) {
			if (!(g[br[i] / 4] & (1u << 31))) { ok = 1; break; }
			BS->stall(1000);
		}
		if (!ok) {
			print("wifi-clocks: branch %d at %x stays off\n", (uint64_t)i, (uint64_t)br[i]);
			return "branch";
		}
	}
	print("wifi-clocks: all clocks on\n");
	return NULL;
}

static int
op13_wifi_smmu_step(int step)
{
	if (step == 7) {
		volatile uint8_t *img = (volatile uint8_t *)(uintptr_t)(op13_wifi_fw_base ? op13_wifi_fw_base : (uint64_t)PAYLOAD_BASE);
		print("wifi-step 7: fw at %x: %x %x %x %x\n", (uint64_t)(uintptr_t)img,
		    (uint64_t)img[0], (uint64_t)img[1], (uint64_t)img[2], (uint64_t)img[3]);
		uint32_t link = *(volatile uint32_t *)0x40000080;
		print("wifi-step 7: link_status=%x\n", (uint64_t)link);
		if (link & (1u << 29)) {
			uint32_t bhioff = *(volatile uint32_t *)(0x40400000ULL + 0x28);
			uint32_t r128 = *(volatile uint32_t *)(0x40400000ULL + 0x128);
			uint32_t r130 = *(volatile uint32_t *)(0x40400000ULL + 0x130);
			uint32_t ep_cmd = *(volatile uint32_t *)0x40100004;
			uint32_t rp_cmd = *(volatile uint32_t *)0x40000004;
			print("wifi-step 7: BHIOFF=%x r128=%x r130=%x ep=%x rp=%x\n",
			    (uint64_t)bhioff, (uint64_t)r128, (uint64_t)r130, (uint64_t)ep_cmd, (uint64_t)rp_cmd);
		} else {
			print("wifi-step 7: LINK DOWN -- BHI not readable\n");
		}
	}
	switch (step) {
	case 0: return op13_wifi_qmi_files();
	case 1: return op13_wifi_qmi_memory();
	case 2: return op13_wifi_qmi_init();
	case 3: return op13_wifi_qmi_cap();
	case 4: return op13_wifi_mhi_poll();
	case 5: return op13_wifi_rddm_stage();
	case 6: return op13_wifi_dma_clocks();
	case 7: return op13_wifi_mhi_runtime();
	case 8: return op13_wifi_dma_map();
	case 9: return op13_wifi_smmu_survey((unsigned)step);
	default: return -1;
	}
}

static int
op13_wifi_auto_bringup(uint64_t fw_base, uint32_t fw_size)
{
	static const int steps[] = { 9, 8, 6, 7, 2, 1, 3, 0 };
	const char *err;
	int rc;

	print("op13-wifi: auto bring-up start (fw=%x bytes=%x)\n", fw_base, (uint64_t)fw_size);
	op13_wifi_fw_base = fw_base;
	op13_wifi_auto_mode = 1;
	if ((rc = op13_wifi_rails_vote()) != 0) {
		print("op13-wifi: auto rails failed rc=%d\n", (uint64_t)(int64_t)rc);
		goto out;
	}
	if ((err = op13_wifi_clocks_on()) != NULL) {
		print("op13-wifi: auto clocks failed (%s)\n", err);
		rc = -1;
		goto out;
	}
	op13_wifi_mhi_survey();
	if (!op13_wifi_mhi_ready) {
		print("op13-wifi: auto survey failed\n");
		rc = -2;
		goto out;
	}
	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		rc = op13_wifi_smmu_step(steps[i]);
		if (rc != 0) {
			print("op13-wifi: auto smmu step %d failed rc=%d\n", (uint64_t)steps[i], (uint64_t)(int64_t)rc);
			goto out;
		}
	}
	rc = op13_wifi_transfer_prepare();
	if (rc != 0) {
		print("op13-wifi: auto transfer-prepare failed rc=%d\n", (uint64_t)(int64_t)rc);
		goto out;
	}
	download_to_wmi = 0;
	op13_wifi_boot_ready = 1;
	print("op13-wifi: auto bring-up complete\n");
out:
	op13_wifi_auto_mode = 0;
	return rc;
}

#undef fb_reply

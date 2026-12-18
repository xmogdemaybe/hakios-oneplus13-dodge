/*
 * Pure WCN7850 Qualcomm EDL/NVM/H4 helpers shared by drivers/board/bt_wcn7850.c and
 * workbench/bt_wcn7850_test.c (host-testable, no XNU headers).
 */
#ifndef _BOARD_BT_WCN7850_QCA_H
#define _BOARD_BT_WCN7850_QCA_H

#include <stdbool.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif
#include <string.h>

#define BT_WCN7850_H4_CMD       0x01u
#define BT_WCN7850_H4_ACL       0x02u
#define BT_WCN7850_H4_SCO       0x03u
#define BT_WCN7850_H4_EVT       0x04u
#define BT_WCN7850_H4_ISO       0x05u
#define BT_WCN7850_H4_PERI_CMD  0x31u
#define BT_WCN7850_H4_PERI_EVT  0x34u

#define BT_WCN7850_IBS_WAKE_ACK 0xfcu
#define BT_WCN7850_IBS_WAKE_IND 0xfdu
#define BT_WCN7850_IBS_SLEEP    0xfeu

#define BT_WCN7850_EV_CC        0x0eu
#define BT_WCN7850_EV_CS        0x0fu

#define BT_WCN7850_OP_EDL       0xfc00u
#define BT_WCN7850_OP_LOG       0xfc17u
#define BT_WCN7850_OP_BAUD      0xfc48u
#define BT_WCN7850_OP_RESET     0x0c03u
#define BT_WCN7850_OP_READ_VER  0x1001u

#define BT_WCN7850_EDL_VERSION  0x19u
#define BT_WCN7850_EDL_TLV      0x1eu
#define BT_WCN7850_EDL_BUILD    0x20u
#define BT_WCN7850_EDL_BOARD_ID 0x23u
#define BT_WCN7850_EDL_CFG      0x28u
#define BT_WCN7850_EDL_SEG_MAX  243u

#define BT_WCN7850_BAUD_115200  0x00u
#define BT_WCN7850_BAUD_3000000 0x0eu
#define BT_WCN7850_BAUD_3200000 0x11u
#define BT_WCN7850_BAUD_8000000 0x15u

#define BT_WCN7850_NVM_BD_ADDR  2u
#define BT_WCN7850_NVM_HCI      17u
#define BT_WCN7850_NVM_SLEEP    27u

#define BT_WCN7850_PROD_BRAHMA  0x21u

struct bt_wcn7850_ver {
	uint32_t product;
	uint32_t soc;
	uint16_t patch;
	uint16_t rom;
	uint8_t rom_ver;
};

static inline uint32_t
bt_wcn7850_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint16_t
bt_wcn7850_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Parse EDL_VERSION Command Complete (ev[0]=0x04, ev[1]=0x0e, op=0xfc00, ev[6]=0, ev[7]=0x19, 12B at ev+9). */
static inline bool
bt_wcn7850_parse_version(const uint8_t *ev, unsigned len, struct bt_wcn7850_ver *out)
{
	uint32_t soc_ver;

	if (ev == NULL || out == NULL || len < 21u || ev[0] != BT_WCN7850_H4_EVT ||
	    ev[1] != BT_WCN7850_EV_CC || bt_wcn7850_le16(ev + 4) != BT_WCN7850_OP_EDL ||
	    ev[6] != 0 || ev[7] != BT_WCN7850_EDL_VERSION) {
		return false;
	}
	out->product = bt_wcn7850_le32(ev + 9);
	out->patch = bt_wcn7850_le16(ev + 13);
	out->rom = bt_wcn7850_le16(ev + 15);
	out->soc = bt_wcn7850_le32(ev + 17);
	soc_ver = (out->soc << 16) | out->rom;
	out->rom_ver = (uint8_t)(((soc_ver & 0xf00u) >> 4) | (soc_ver & 0xfu));
	return out->soc != 0 && out->rom != 0;
}

/* Parse EDL_BOARD_ID Command Complete (big-endian 16-bit board ID at ev[9..10]). */
static inline bool
bt_wcn7850_parse_board_id(const uint8_t *ev, unsigned len, uint16_t *board_id)
{
	if (ev == NULL || board_id == NULL || len < 11u || ev[0] != BT_WCN7850_H4_EVT ||
	    ev[1] != BT_WCN7850_EV_CC || bt_wcn7850_le16(ev + 4) != BT_WCN7850_OP_EDL ||
	    ev[6] != 0 || ev[7] != BT_WCN7850_EDL_BOARD_ID) {
		return false;
	}
	*board_id = (uint16_t)(((uint16_t)ev[9] << 8) | ev[10]);
	return true;
}

/* Build rampatch filename for the detected product (Brahma 0x21 uses brhbtfw*, Hamilton uses hmtbtfw*). */
static inline void
bt_wcn7850_patch_name(uint32_t product, uint8_t rom_ver, char *out, size_t cap)
{
	const char *pfx = (product == BT_WCN7850_PROD_BRAHMA) ? "brhbtfw" : "hmtbtfw";

	if (out == NULL || cap == 0) {
		return;
	}
	snprintf(out, cap, "%s%02x.tlv", pfx, rom_ver);
}

/* Build candidate NVM filenames in lookup order (board-specific 2/3-digit, 4-digit, generic .bin). */
static inline unsigned
bt_wcn7850_nvm_names(uint32_t product, uint8_t rom_ver, uint16_t board_id, char out[3][32])
{
	const char *pfx = (product == BT_WCN7850_PROD_BRAHMA) ? "brhbtnv" : "hmtnv";
	unsigned count = 0;

	if (board_id != 0) {
		snprintf(out[count++], 32, (board_id & 0xff00u) ? "%s%02x.b%x" : "%s%02x.b%02x",
		    pfx, rom_ver, board_id);
		snprintf(out[count], 32, "%s%02x.b%04x", pfx, rom_ver, board_id);
		if (strcmp(out[count], out[0]) != 0) {
			count++;
		}
	}
	snprintf(out[count++], 32, "%s%02x.bin", pfx, rom_ver);
	return count;
}

/*
 * Patch a WCN7850 NVM TLV image in-place for the host UART:
 * - tag 17 (HCI transport): IBS off (bit 7 = 0), baud code set for 115200/3000000/3200000/8000000 (required)
 * - tag 27 (deep sleep): disabled (data[1] bit 0 on Brahma 0x21, data[0] bit 0 otherwise)
 * - tag 2  (BD_ADDR): set to bd_addr in reversed byte order when has_bd_addr is true
 */
static inline bool
bt_wcn7850_nvm_patch(uint8_t *buf, unsigned len, uint32_t product, uint32_t baud, const uint8_t bd_addr[6],
    bool has_bd_addr)
{
	uint32_t at = 0, tl, tlv_len, i = 0;
	uint8_t baud_code;
	bool found_hci = false;

	if (buf == NULL || len < 8u) {
		return false;
	}
	if (baud == 115200u) {
		baud_code = BT_WCN7850_BAUD_115200;
	} else if (baud == 3000000u) {
		baud_code = BT_WCN7850_BAUD_3000000;
	} else if (baud == 3200000u) {
		baud_code = BT_WCN7850_BAUD_3200000;
	} else if (baud == 8000000u) {
		baud_code = BT_WCN7850_BAUD_8000000;
	} else {
		return false;
	}
	tl = bt_wcn7850_le32(buf);
	if ((tl & 0xffu) == 4u && len > 8u) {
		at = 4u;
		tl = bt_wcn7850_le32(buf + 4);
	}
	tlv_len = tl >> 8;
	if ((tl & 0xffu) != 2u || at + 4u + tlv_len > len) {
		return false;
	}
	at += 4u;
	while (i + 12u <= tlv_len) {
		uint16_t id = bt_wcn7850_le16(buf + at + i);
		uint16_t dlen = bt_wcn7850_le16(buf + at + i + 2);
		uint32_t d = at + i + 12u;

		if (i + 12u + dlen > tlv_len) {
			break;
		}
		if (id == BT_WCN7850_NVM_HCI && dlen >= 2u) {
			buf[d] &= 0x7fu;
			buf[d + 1] = baud_code;
			found_hci = true;
		} else if (id == BT_WCN7850_NVM_SLEEP) {
			if (product == BT_WCN7850_PROD_BRAHMA) {
				if (dlen >= 2u) {
					buf[d + 1] &= 0xfeu;
				}
			} else if (dlen >= 1u) {
				buf[d] &= 0xfeu;
			}
		} else if (id == BT_WCN7850_NVM_BD_ADDR && dlen == 6u && has_bd_addr && bd_addr != NULL) {
			for (unsigned b = 0; b < 6u; b++) {
				buf[d + b] = bd_addr[5u - b];
			}
		}
		i += 12u + dlen;
	}
	return found_hci;
}

/*
 * Truncate a WCN7850 NVM TLV image on a clean tag boundary <= max_len and update
 * the Type-2 (and optional outer Type-4) TLV length header in-place so the controller
 * sees a complete TLV container and commits all preceding tags (e.g. tag 17 / tag 27).
 * Returns the new byte length, or 0 if the TLV header is invalid.
 */
static inline unsigned
bt_wcn7850_nvm_truncate(uint8_t *buf, unsigned len, unsigned max_len)
{
	uint32_t at = 0, tl, tlv_len, i = 0, kept = 0;

	if (buf == NULL || len < 8u) {
		return 0;
	}
	tl = bt_wcn7850_le32(buf);
	if ((tl & 0xffu) == 4u && len > 8u) {
		at = 4u;
		tl = bt_wcn7850_le32(buf + 4);
	}
	tlv_len = tl >> 8;
	if ((tl & 0xffu) != 2u || at + 4u + tlv_len > len) {
		return 0;
	}
	if (max_len >= at + 4u + tlv_len) {
		return at + 4u + tlv_len;
	}
	while (i + 12u <= tlv_len) {
		uint16_t dlen = bt_wcn7850_le16(buf + at + 4u + i + 2u);
		uint32_t next = i + 12u + dlen;

		if (next > tlv_len || at + 4u + next > max_len) {
			break;
		}
		kept = next;
		i = next;
	}
	buf[at + 0u] = 2u;
	buf[at + 1u] = (uint8_t)(kept & 0xffu);
	buf[at + 2u] = (uint8_t)((kept >> 8) & 0xffu);
	buf[at + 3u] = (uint8_t)((kept >> 16) & 0xffu);
	if (at == 4u) {
		uint32_t outer = kept + 4u;

		buf[0] = 4u;
		buf[1] = (uint8_t)(outer & 0xffu);
		buf[2] = (uint8_t)((outer >> 8) & 0xffu);
		buf[3] = (uint8_t)((outer >> 16) & 0xffu);
	}
	return at + 4u + kept;
}

/*
 * Classify the front of an H4 RX stream (bounded by max_pkt to avoid stalling on corrupt length fields):
 *   return  1: complete unit of *pkt_len bytes ready (*is_drop = true for IBS or 0x0edc controller logs)
 *   return  0: need more bytes
 *   return -1: unknown framing byte or impossible length > max_pkt (*pkt_len = 1, *is_drop = true)
 */
static inline int
bt_wcn7850_h4_classify(const uint8_t *buf, unsigned have, unsigned max_pkt, unsigned *pkt_len, bool *is_drop,
    bool *need_wake_ack)
{
	uint8_t type;
	unsigned total = 0;

	if (buf == NULL || have == 0 || pkt_len == NULL || is_drop == NULL || need_wake_ack == NULL) {
		return 0;
	}
	*pkt_len = 0;
	*is_drop = false;
	*need_wake_ack = false;
	type = buf[0];
	if (type == BT_WCN7850_IBS_WAKE_IND) {
		*pkt_len = 1u;
		*is_drop = true;
		*need_wake_ack = true;
		return 1;
	}
	if (type == BT_WCN7850_IBS_WAKE_ACK || type == BT_WCN7850_IBS_SLEEP) {
		*pkt_len = 1u;
		*is_drop = true;
		return 1;
	}
	if (type == BT_WCN7850_H4_EVT) {
		if (have < 3u) {
			return 0;
		}
		total = 3u + buf[2];
		if (total > max_pkt) {
			*pkt_len = 1u;
			*is_drop = true;
			return -1;
		}
		if (have < total) {
			return 0;
		}
		*pkt_len = total;
		return 1;
	}
	if (type == BT_WCN7850_H4_ACL) {
		uint16_t handle;

		if (have < 5u) {
			return 0;
		}
		total = 5u + bt_wcn7850_le16(buf + 3);
		if (total > max_pkt) {
			*pkt_len = 1u;
			*is_drop = true;
			return -1;
		}
		if (have < total) {
			return 0;
		}
		handle = bt_wcn7850_le16(buf + 1);
		*pkt_len = total;
		*is_drop = ((handle & 0x0fffu) == 0x0edcu);
		return 1;
	}
	if (type == BT_WCN7850_H4_SCO) {
		if (have < 4u) {
			return 0;
		}
		total = 4u + buf[3];
		if (total > max_pkt) {
			*pkt_len = 1u;
			*is_drop = true;
			return -1;
		}
		if (have < total) {
			return 0;
		}
		*pkt_len = total;
		return 1;
	}
	if (type == BT_WCN7850_H4_ISO) {
		if (have < 5u) {
			return 0;
		}
		total = 5u + (bt_wcn7850_le16(buf + 3) & 0x3fffu);
		if (total > max_pkt) {
			*pkt_len = 1u;
			*is_drop = true;
			return -1;
		}
		if (have < total) {
			return 0;
		}
		*pkt_len = total;
		return 1;
	}
	if (type == BT_WCN7850_H4_PERI_EVT) {
		if (have < 4u) {
			return 0;
		}
		if (buf[1] != 0x00u) {
			*pkt_len = 1u;
			*is_drop = true;
			return -1;
		}
		total = 4u + (unsigned)buf[3];
		if (total > max_pkt) {
			*pkt_len = 1u;
			*is_drop = true;
			return -1;
		}
		if (have < total) {
			return 0;
		}
		*pkt_len = total;
		return 1;
	}
	*pkt_len = 1u;
	*is_drop = true;
	return -1;
}

#endif /* _BOARD_BT_WCN7850_QCA_H */

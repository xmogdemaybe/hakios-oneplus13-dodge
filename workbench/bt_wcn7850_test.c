#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "bt_wcn7850_qca.h"

static void
test_version_rom20(void)
{
	/* H4 EVT(04), CC(0e), len=18, num=1, op=fc00, status=0, edl=19, pad=0, product, patch, rom=0x0200, soc=0x40170200 */
	const uint8_t ev[21] = {
		0x04, 0x0e, 0x12, 0x01, 0x00, 0xfc, 0x00, 0x19, 0x00,
		0x17, 0x00, 0x00, 0x00,
		0x01, 0x00,
		0x00, 0x02,
		0x00, 0x02, 0x17, 0x40,
	};
	struct bt_wcn7850_ver v;
	uint8_t bad[21];

	assert(bt_wcn7850_parse_version(ev, sizeof(ev), &v));
	assert(v.product == 0x17u);
	assert(v.patch == 1u);
	assert(v.rom == 0x0200u);
	assert(v.soc == 0x40170200u);
	assert(v.rom_ver == 0x20u);

	/* non-zero status rejected */
	memcpy(bad, ev, sizeof(bad));
	bad[6] = 1;
	assert(!bt_wcn7850_parse_version(bad, sizeof(bad), &v));

	/* wrong opcode rejected */
	memcpy(bad, ev, sizeof(bad));
	bad[4] = 0x03; bad[5] = 0x0c;
	assert(!bt_wcn7850_parse_version(bad, sizeof(bad), &v));

	/* zero rom/soc rejected */
	memcpy(bad, ev, sizeof(bad));
	bad[15] = 0; bad[16] = 0;
	assert(!bt_wcn7850_parse_version(bad, sizeof(bad), &v));
}

static void
test_board_id_and_nvm_names(void)
{
	const uint8_t ev[11] = { 0x04, 0x0e, 0x08, 0x01, 0x00, 0xfc, 0x00, 0x23, 0x00, 0x02, 0x02 };
	uint16_t bid = 0;
	char patch[32], names[3][32];
	unsigned n;

	assert(bt_wcn7850_parse_board_id(ev, sizeof(ev), &bid));
	assert(bid == 0x0202u);

	bt_wcn7850_patch_name(0x19u, 0x20u, patch, sizeof(patch));
	assert(strcmp(patch, "hmtbtfw20.tlv") == 0);
	bt_wcn7850_patch_name(BT_WCN7850_PROD_BRAHMA, 0x20u, patch, sizeof(patch));
	assert(strcmp(patch, "brhbtfw20.tlv") == 0);

	n = bt_wcn7850_nvm_names(0x19u, 0x20u, bid, names);
	assert(n == 3u);
	assert(strcmp(names[0], "hmtnv20.b202") == 0);
	assert(strcmp(names[1], "hmtnv20.b0202") == 0);
	assert(strcmp(names[2], "hmtnv20.bin") == 0);

	n = bt_wcn7850_nvm_names(0x19u, 0x20u, 0x000cu, names);
	assert(n == 3u);
	assert(strcmp(names[0], "hmtnv20.b0c") == 0);
	assert(strcmp(names[1], "hmtnv20.b000c") == 0);
	assert(strcmp(names[2], "hmtnv20.bin") == 0);

	n = bt_wcn7850_nvm_names(0x19u, 0x20u, 0, names);
	assert(n == 1u);
	assert(strcmp(names[0], "hmtnv20.bin") == 0);

	n = bt_wcn7850_nvm_names(BT_WCN7850_PROD_BRAHMA, 0x20u, 0x002eu, names);
	assert(n == 3u);
	assert(strcmp(names[0], "brhbtnv20.b2e") == 0);
	assert(strcmp(names[1], "brhbtnv20.b002e") == 0);
	assert(strcmp(names[2], "brhbtnv20.bin") == 0);

	n = bt_wcn7850_nvm_names(BT_WCN7850_PROD_BRAHMA, 0x20u, 0, names);
	assert(n == 1u);
	assert(strcmp(names[0], "brhbtnv20.bin") == 0);
}

static void
test_nvm_patch_tags(void)
{
	/* Type-4 wrapper (4B) + Type-2 header (4B, len=46) + tag 17 (14B) + tag 27 (14B) + tag 2 (18B) = 54B */
	uint8_t buf[54];
	const uint8_t mac[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
	memset(buf, 0, sizeof(buf));
	buf[0] = 0x04; /* outer type 4 */
	buf[4] = 0x02; /* inner type 2 */
	buf[5] = 46;   /* payload length = 46 */

	/* tag 17 at offset 8: id=17, len=2, data at 20 */
	buf[8] = 17; buf[10] = 2;
	buf[20] = 0x85; buf[21] = 0x0f;

	/* tag 27 at offset 22: id=27, len=2, data at 34 */
	buf[22] = 27; buf[24] = 2;
	buf[34] = 0x03; buf[35] = 0x01;

	/* tag 2 at offset 36: id=2, len=6, data at 48 */
	buf[36] = 2; buf[38] = 6;

	assert(bt_wcn7850_nvm_patch(buf, sizeof(buf), 0x19u, 115200u, mac, true));
	assert(buf[20] == 0x05u && buf[21] == 0x00u);
	assert(buf[34] == 0x02u && buf[35] == 0x01u);
	assert(buf[48] == 0xff && buf[49] == 0xee && buf[50] == 0xdd &&
	       buf[51] == 0xcc && buf[52] == 0xbb && buf[53] == 0xaa);

	/* Direct Type-2 NVM (no Type-4 wrapper, as on dodge hmtnv20.*) */
	uint8_t direct[50];
	memcpy(direct, buf + 4, sizeof(direct));
	direct[16] = 0x81; direct[17] = 0x0f;
	assert(bt_wcn7850_nvm_patch(direct, sizeof(direct), 0x19u, 3000000u, mac, false));
	assert(direct[16] == 0x01u && direct[17] == 0x0eu);
	assert(bt_wcn7850_nvm_patch(direct, sizeof(direct), 0x19u, 3200000u, mac, false));
	assert(direct[16] == 0x01u && direct[17] == 0x11u);
	assert(bt_wcn7850_nvm_patch(direct, sizeof(direct), 0x19u, 8000000u, mac, false));
	assert(direct[16] == 0x01u && direct[17] == 0x15u);

	/* Unsupported baud rejected */
	assert(!bt_wcn7850_nvm_patch(buf, sizeof(buf), 0x19u, 921600u, mac, false));

	/* Truncation on tag boundary updates tlv_len and drops partial/excess tail tags */
	{
		uint8_t tr[50];
		memcpy(tr, direct, sizeof(tr));
		/* direct = 4B hdr + tag17(14B, ends 18) + tag27(14B, ends 32) + tag2(18B, ends 50) */
		assert(bt_wcn7850_nvm_truncate(tr, sizeof(tr), 50u) == 50u);
		assert((bt_wcn7850_le32(tr) >> 8) == 46u);
		/* Cap at 40 drops tag 2 cleanly, keeping tag17 + tag27 -> 32 B, tlv_len = 28 */
		assert(bt_wcn7850_nvm_truncate(tr, sizeof(tr), 40u) == 32u);
		assert((bt_wcn7850_le32(tr) & 0xffu) == 2u);
		assert((bt_wcn7850_le32(tr) >> 8) == 28u);
		assert(bt_wcn7850_nvm_patch(tr, 32u, 0x19u, 3200000u, mac, false));
		assert(tr[16] == 0x01u && tr[17] == 0x11u);
	}

	/* 14-byte tag 27 (Brahma brhbtnv20.bin): clear only bit 0 of d[1], keep d[0] and d[2]..d[13] intact */
	{
		uint8_t brh[4 + 18 + 26];
		const uint8_t tag27[14] = {
			0x01, 0x01, 0x0a, 0x28, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x01, 0xe8, 0x03,
		};
		memset(brh, 0, sizeof(brh));
		brh[0] = 0x02;
		brh[1] = 44;
		/* tag 17 at offset 4: id=17, dlen=6, data at 16 */
		brh[4] = 17; brh[6] = 6;
		brh[16] = 0x15; brh[17] = 0x11;
		/* tag 27 at offset 22: id=27, dlen=14, data at 34 */
		brh[22] = 27; brh[24] = 14;
		memcpy(brh + 34, tag27, sizeof(tag27));

		assert(bt_wcn7850_nvm_patch(brh, sizeof(brh), BT_WCN7850_PROD_BRAHMA, 3200000u, mac, false));
		assert(brh[16] == 0x15u && brh[17] == 0x11u);
		assert(brh[34] == 0x01u && brh[35] == 0x00u);
		assert(memcmp(brh + 36, tag27 + 2, sizeof(tag27) - 2u) == 0);
	}

	/* Missing tag 17 rejected */
	buf[8] = 99;
	assert(!bt_wcn7850_nvm_patch(buf, sizeof(buf), 0x19u, 115200u, mac, false));
}

static void
test_h4_ibs_and_packets(void)
{
	const unsigned max_pkt = 16392u;
	unsigned plen = 0;
	bool drop = false, ack = false;

	/* IBS WAKE_IND -> drop + wake_ack */
	const uint8_t wake = 0xfd;
	assert(bt_wcn7850_h4_classify(&wake, 1, max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 1 && drop && ack);

	/* IBS WAKE_ACK & SLEEP -> drop, no ack */
	const uint8_t wack = 0xfc, slp = 0xfe;
	assert(bt_wcn7850_h4_classify(&wack, 1, max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 1 && drop && !ack);
	assert(bt_wcn7850_h4_classify(&slp, 1, max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 1 && drop && !ack);

	/* Controller log ACL handle 0x2edc and PB-flagged 0x1edc -> drop whole packet */
	const uint8_t acl_log[7] = { 0x02, 0xdc, 0x2e, 0x02, 0x00, 0xaa, 0xbb };
	assert(bt_wcn7850_h4_classify(acl_log, 4, max_pkt, &plen, &drop, &ack) == 0);
	assert(bt_wcn7850_h4_classify(acl_log, sizeof(acl_log), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 7 && drop && !ack);

	const uint8_t acl_log2[7] = { 0x02, 0xdc, 0x1e, 0x02, 0x00, 0xaa, 0xbb };
	assert(bt_wcn7850_h4_classify(acl_log2, sizeof(acl_log2), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 7 && drop && !ack);

	/* Corrupt oversized ACL (> max_pkt) -> -1 resync instead of hanging */
	const uint8_t acl_huge[5] = { 0x02, 0x01, 0x00, 0xff, 0xff };
	assert(bt_wcn7850_h4_classify(acl_huge, sizeof(acl_huge), max_pkt, &plen, &drop, &ack) == -1);
	assert(plen == 1 && drop);

	/* Normal ACL, SCO, ISO, Event */
	const uint8_t acl_ok[7] = { 0x02, 0x01, 0x20, 0x02, 0x00, 0x11, 0x22 };
	assert(bt_wcn7850_h4_classify(acl_ok, sizeof(acl_ok), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 7 && !drop && !ack);

	const uint8_t sco_ok[6] = { 0x03, 0x01, 0x00, 0x02, 0xaa, 0xbb };
	assert(bt_wcn7850_h4_classify(sco_ok, 3, max_pkt, &plen, &drop, &ack) == 0);
	assert(bt_wcn7850_h4_classify(sco_ok, sizeof(sco_ok), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 6 && !drop && !ack);

	const uint8_t iso_ok[7] = { 0x05, 0x01, 0x00, 0x02, 0xc0, 0x11, 0x22 };
	assert(bt_wcn7850_h4_classify(iso_ok, 4, max_pkt, &plen, &drop, &ack) == 0);
	assert(bt_wcn7850_h4_classify(iso_ok, sizeof(iso_ok), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 7 && !drop && !ack);

	const uint8_t evt[7] = { 0x04, 0x0e, 0x04, 0x01, 0x03, 0x0c, 0x00 };
	assert(bt_wcn7850_h4_classify(evt, 2, max_pkt, &plen, &drop, &ack) == 0);
	assert(bt_wcn7850_h4_classify(evt, sizeof(evt), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 7 && !drop && !ack);

	/* Peri Event 0x34: incomplete header/body -> 0, complete -> 1, bad host_id or oversized -> -1 resync */
	const uint8_t peri_evt[11] = { 0x34, 0x00, 0xff, 0x07, 0x00, 0x01, 0x00, 0xf1, 0xff, 0x01, 0x02 };
	assert(bt_wcn7850_h4_classify(peri_evt, 3, max_pkt, &plen, &drop, &ack) == 0);
	assert(bt_wcn7850_h4_classify(peri_evt, 10, max_pkt, &plen, &drop, &ack) == 0);
	assert(bt_wcn7850_h4_classify(peri_evt, sizeof(peri_evt), max_pkt, &plen, &drop, &ack) == 1);
	assert(plen == 11 && !drop && !ack);

	const uint8_t peri_bad_host[4] = { 0x34, 0x01, 0xff, 0x07 };
	assert(bt_wcn7850_h4_classify(peri_bad_host, sizeof(peri_bad_host), max_pkt, &plen, &drop, &ack) == -1);
	assert(plen == 1 && drop && !ack);

	assert(bt_wcn7850_h4_classify(peri_evt, sizeof(peri_evt), 8u, &plen, &drop, &ack) == -1);
	assert(plen == 1 && drop && !ack);

	/* Stray garbage byte -> -1 resync */
	const uint8_t junk = 0x00;
	assert(bt_wcn7850_h4_classify(&junk, 1, max_pkt, &plen, &drop, &ack) == -1);
	assert(plen == 1 && drop && !ack);
}

int
main(void)
{
	test_version_rom20();
	test_board_id_and_nvm_names();
	test_nvm_patch_tags();
	test_h4_ibs_and_packets();
	printf("bt_wcn7850_test: all tests passed\n");
	return 0;
}

/* Local file metadata only. Preferred Android firmware remains private. */
#ifndef OP13_WIFI_FILES_H
#define OP13_WIFI_FILES_H
/*
 * An OnePlus 13 carries one of two revisions of the WCN7850, and each takes its own firmware. The first
 * (Android's qca_cld3_peach; fw-wifi/peach/): amss.bin, tmel_peach_10.elf, the ODM's bdwlang.elf and the "10"
 * microcodes; the second (qca_cld3_peach_v2; fw-wifi/peach_v2/): amss20.bin, tmel_peach_20.elf, bdwlan.elf and
 * the "20" microcodes. One staged image holds both sets back to back (devices/dodge/tools/compose_combined.py
 * makes it, and holds this table to what it composed): which set is the phone's is read off the chip itself,
 * before anything is downloaded -- op13_wifi_mhi_survey.inc sets op13_wifi_set by the chip's second aperture.
 * A set is its MHI image (image_bytes from its base) and six files, each at its own offset past 0x800000.
 */
struct op13_wifi_file {uint32_t offset,size;uint64_t fnv;};
struct op13_wifi_set {const char *name;uint32_t base;uint32_t image_bytes;uint64_t image_fnv;struct op13_wifi_file files[6];};
/* files, by the index the loader sends them at: 0 TME lite, 1 the regulatory database, 2 the board file,
 * 3 the PHY ucode, 4 the AUX ucode, 5 the QDSS configuration */
static const struct op13_wifi_set op13_wifi_sets[]={
 /* the first revision: the set the stock's qca_cld3_peach gives the chip */
 {"peach",0x890000,0x6a0040,0x489e61c9265a507aULL,{
  {0x800000,0xf678,0x09d9e92756fe4a7eULL}, /* tmel_peach_10.elf */
  {0x810000,0x5ed6,0x29ea702baa663f4bULL}, /* regdb.bin */
  {0x818000,0x1e990,0x63eb583d85b21215ULL}, /* bdwlang.elf */
  {0x837000,0x47000,0x6ad5559ff3b915b3ULL}, /* phy_ucode.elf */
  {0x87e000,0xf000,0x3eb77d4fa2798ff1ULL}, /* aux_ucode.elf */
  {0x88d000,0x17e3,0xe153077a3b9c39e7ULL} /* qdss_trace_config_v1.cfg */
 }},
 /* the second revision: what the port was made on; at the image's start, where the image of one set began */
 {"peach_v2",0x0,0x686040,0x23266c0280baa80fULL,{
  {0x800000,0xd7a4,0xa8ce60f4c4473602ULL}, /* tmel_peach_20.elf */
  {0x80e000,0x5ed6,0x29ea702baa663f4bULL}, /* regdb.bin */
  {0x814000,0x1e990,0x0018b507fa89db11ULL}, /* bdwlan.elf */
  {0x833000,0x47000,0xf0ad29b147a1e7b1ULL}, /* phy_ucode20.elf */
  {0x87a000,0xf000,0x8a9a6485c402114dULL}, /* aux_ucode20.elf */
  {0x889000,0x1861,0xd51e00b6b794c0deULL} /* qdss_trace_config_v2.cfg */
 }},
};
#define OP13_WIFI_SETS ((int)(sizeof(op13_wifi_sets)/sizeof(op13_wifi_sets[0])))
enum { OP13_WIFI_PEACH, OP13_WIFI_PEACH_V2 }; /* into op13_wifi_sets[] */
static int op13_wifi_set=-1; /* the radio's set, once the survey has read the chip's revision; -1 until then */
/* the staged set's files */
#define op13_wifi_files (op13_wifi_sets[op13_wifi_set].files)
/* where the set's own bytes begin in the staged image (the image's start until the revision is known: nothing
 * is taken from it then), and where a file of the set begins */
static uint64_t op13_wifi_fw_base;

static const uint8_t *op13_wifi_image(void)
{
 return (const uint8_t *)(uintptr_t)((op13_wifi_fw_base ? op13_wifi_fw_base : (uint64_t)PAYLOAD_BASE) +
     (op13_wifi_set >= 0 ? op13_wifi_sets[op13_wifi_set].base : 0u));
}
#define OP13_WIFI_FILE_AT(f) ((uintptr_t)(op13_wifi_image()+(f)->offset))
#endif

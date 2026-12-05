/* SPDX-License-Identifier: BSD-2-Clause
 * CPU-only Peach BAR/MHI survey. No DMA, firmware transfer or interrupt setup.
 * MHI offsets: Linux drivers/bus/mhi/common.h, preserved in diagnostics.
 * iATU layout: pinned OnePlus pci-msm.c. BAR bases: captured Android resources.
 */
static int op13_wifi_mhi_ready,op13_wifi_mhi_fault;
static uint32_t op13_wifi_mhi_bhi;
static int op13_wifi_mhi_address(uint32_t a,int write)
{
 if(a&3)return 0;
 if(a==0x40100004||a==0x40100010||a==0x40100014||a==0x40100018||a==0x4010001c||a==0x40000020)return 1;
 if(a>=0x40001200&&a<=0x40001218)return 1; /* outbound region1 only */
 if(write)return 0;
 if(a==0x40100000||a==0x40000004)return 1;
 const uint32_t offsets[]={0,8,0x10,0x18,0x20,0x28,0x2c,0x38,0x48};
 for(unsigned i=0;i<sizeof(offsets)/sizeof(*offsets);i++)if(a==0x40400000+offsets[i])return 1;
 if(op13_wifi_mhi_bhi>=0x80&&op13_wifi_mhi_bhi<=0x1fff00&&!(op13_wifi_mhi_bhi&3)){
  const uint32_t bhi_offsets[]={0,4,0x28,0x2c,0x30};
  for(unsigned i=0;i<sizeof(bhi_offsets)/sizeof(*bhi_offsets);i++)
   if(a==0x40400000+op13_wifi_mhi_bhi+bhi_offsets[i])return 1;
 }
 return 0;
}
static uint32_t op13_wifi_mhi_read(uint32_t a)
{
 uint64_t par=uefi_page_translation(a);
 if(op13_wifi_mhi_fault||!op13_wifi_mhi_address(a,0)||(par&1)||((par&0x000ffffffffff000ULL)!=(a&~0xfffULL))){
  op13_wifi_mhi_fault=1;print("op13-wifi-mhi: refused read=%x\n",(uint64_t)a);return ~0u;
 }
 uint32_t value=*(volatile uint32_t *)(uintptr_t)a;
 __asm__ volatile("dsb sy":::"memory");return value;
}
static void op13_wifi_mhi_write(uint32_t a,uint32_t v)
{
 uint64_t par=uefi_page_translation(a);
 if(op13_wifi_mhi_fault||!op13_wifi_mhi_address(a,1)||(par&1)||((par&0x000ffffffffff000ULL)!=(a&~0xfffULL))||
    (a==0x40100004&&v!=0&&v!=2)){
  op13_wifi_mhi_fault=1;print("op13-wifi-mhi: refused write=%x\n",(uint64_t)a);return;
 }
 *(volatile uint32_t *)(uintptr_t)a=v;__asm__ volatile("dsb sy":::"memory");
}
static uint64_t op13_wifi_mhi_bar_size(uint32_t low,uint32_t high)
{
 if((low&0xf)!=4)return 0;
 uint64_t mask=((uint64_t)high<<32)|(low&~15u),size=~mask+1;
 if(!size||(size&(size-1)))return 0;
 return size;
}
static int op13_wifi_mhi_assign_bar(uint32_t cfg,uint32_t base,uint64_t expected)
{
 uint32_t lo=op13_wifi_mhi_read(cfg),hi=op13_wifi_mhi_read(cfg+4);
 if(op13_wifi_mhi_fault||(lo&0xf)!=4)return -1;
 /* Decode and bus mastering are both disabled for sizing/restoration. */
 if(op13_wifi_mhi_read(0x40100004)&7)return -1;
 op13_wifi_mhi_write(cfg,~0u);op13_wifi_mhi_write(cfg+4,~0u);
 uint32_t ml=op13_wifi_mhi_read(cfg),mh=op13_wifi_mhi_read(cfg+4);
 op13_wifi_mhi_write(cfg+4,hi);op13_wifi_mhi_write(cfg,lo);
 uint64_t size=op13_wifi_mhi_bar_size(ml,mh);
 print("op13-wifi-mhi: BAR config=%x mask=%x:%x size=%x expected=%x\n",(uint64_t)cfg,(uint64_t)mh,(uint64_t)ml,size,expected);
 if(op13_wifi_mhi_fault||size!=expected||(base&(size-1)))return -2;
 op13_wifi_mhi_write(cfg+4,0);op13_wifi_mhi_write(cfg,base|4);
 return op13_wifi_mhi_read(cfg)==(base|4)&&op13_wifi_mhi_read(cfg+4)==0&&!op13_wifi_mhi_fault?0:-3;
}
/* The size of the 64-bit BAR at CFG (with decode off), or 0; the BAR is left as it was. */
static uint64_t op13_wifi_mhi_size_bar(uint32_t cfg)
{
 uint32_t lo=op13_wifi_mhi_read(cfg),hi=op13_wifi_mhi_read(cfg+4);
 if(op13_wifi_mhi_fault||(lo&0xf)!=4)return 0;
 if(op13_wifi_mhi_read(0x40100004)&7)return 0;
 op13_wifi_mhi_write(cfg,~0u);op13_wifi_mhi_write(cfg+4,~0u);
 uint32_t ml=op13_wifi_mhi_read(cfg),mh=op13_wifi_mhi_read(cfg+4);
 op13_wifi_mhi_write(cfg+4,hi);op13_wifi_mhi_write(cfg,lo);
 return op13_wifi_mhi_bar_size(ml,mh);
}
static void op13_wifi_mhi_survey(void)
{
 if(op13_wifi_mhi_ready&&!op13_wifi_mhi_fault){
  /* asked again of a link that is up (a launcher that comes back to the step): the probe would reset the
   * endpoint and train it anew, for nothing */
  print("op13-wifi-mhi: surveyed already; the link is up and the BARs are where they were put\n");return;
 }
 op13_wifi_mhi_ready=op13_wifi_mhi_fault=0;op13_wifi_mhi_bhi=0;op13_wifi_set=-1;
 op13_wifi_link_probe();if(!op13_wifi_link_ready)return;
 if(op13_wifi_mhi_read(0x40100000)!=0x110e17cb||(op13_wifi_mhi_read(0x40100004)&4))return;
 op13_wifi_mhi_write(0x40100004,0);
 /* The chip's second aperture (the BAR at 18: Linux's BAR 2): 32 KiB on its second revision, peach_v2, and
  * 2 MiB on its first, peach. Sized AFTER BAR 0 is placed, then placed where it overlaps nothing: below BAR0
  * for the small one; at 40600000 for the large, where Android puts it (dmesg: "BAR 2: assigned
  * [mem 0x40600000-0x407fffff]"). Nothing is read through it -- MHI's registers are BAR0's -- but the bridge
  * window has to hold it.
  *
  * The order is not cosmetic: measured on a peach phone (2026-11-26), the endpoint reports 32 KiB for the
  * second aperture until the first is assigned, and 2 MiB after -- so sizing it first said "small" and the
  * placement then refused the 2 MiB it found (survey failed, no Wi-Fi). BAR 0's own size is the same either
  * way. The revision read so is what decides which set's firmware the staged image is taken for
  * (op13_wifi_files.h): the chip is asked, not Android. */
 if(op13_wifi_mhi_assign_bar(0x40100010,0x40400000,0x200000))return;
 uint64_t second=op13_wifi_mhi_size_bar(0x40100018);
 print("op13-wifi-mhi: the second aperture sizes %x\n",second);
 int wide=second==0x200000;
 if(op13_wifi_mhi_assign_bar(0x40100018,wide?0x40600000:0x40300000,wide?0x200000:0x8000))return;
 op13_wifi_set=wide?OP13_WIFI_PEACH:OP13_WIFI_PEACH_V2;
 print("op13-wifi-mhi: THE RADIO IS OF THE WCN7850'S %s REVISION: the %s set's firmware is this one's\n",
  wide?"FIRST":"SECOND",op13_wifi_sets[op13_wifi_set].name);
 /* Outbound region 1 (an identity window, CPU address = PCI address) and the bridge's memory base/limit,
  * 1 MiB granularity: 40300000..405fffff with the small aperture, 40400000..407fffff with the large. */
 uint32_t window_lo=wide?0x40400000:0x40300000,window_hi=wide?0x407fffff:0x405fffff,bridge=wide?0x40704040:0x40504030;
 op13_wifi_mhi_write(0x40000020,bridge);
 op13_wifi_mhi_write(0x40001204,0);op13_wifi_mhi_write(0x40001200,0);
 op13_wifi_mhi_write(0x40001208,window_lo);op13_wifi_mhi_write(0x4000120c,0);
 op13_wifi_mhi_write(0x40001210,window_hi);op13_wifi_mhi_write(0x40001214,window_lo);
 op13_wifi_mhi_write(0x40001218,0);op13_wifi_mhi_write(0x40001204,0x80000000);
 BS->stall(1000);
 if(op13_wifi_mhi_fault||!(op13_wifi_mhi_read(0x40001204)&0x80000000)||
    op13_wifi_mhi_read(0x40000020)!=bridge)return;
 print("op13-wifi-mhi: window %x..%x over BAR0 and the %s aperture\n",(uint64_t)window_lo,(uint64_t)window_hi,
  wide?"2 MiB":"32 KiB");
 op13_wifi_mhi_write(0x40100004,2);
 if((op13_wifi_mhi_read(0x40100004)&7)!=2||(op13_wifi_mhi_read(0x40000004)&7)!=2)return;
 print("op13-wifi-mhi: BAR windows enabled; CPU access only, bus mastering OFF\n");
 const uint32_t offsets[]={0,8,0x10,0x18,0x20,0x28,0x2c,0x38,0x48};
 uint32_t reglen=op13_wifi_mhi_read(0x40400000);
 print("op13-wifi-mhi: MHIREGLEN=%x\n",(uint64_t)reglen);
 if(op13_wifi_mhi_fault||reglen<0xa8||reglen>0x200000)return;
 for(unsigned i=1;i<sizeof(offsets)/sizeof(*offsets);i++)
  print("op13-wifi-mhi: register offset=%x value=%x\n",(uint64_t)offsets[i],(uint64_t)op13_wifi_mhi_read(0x40400000+offsets[i]));
 uint32_t bhi=op13_wifi_mhi_read(0x40400028);
 if(op13_wifi_mhi_fault||bhi<0x80||bhi>0x1fff00||(bhi&3))return;
 op13_wifi_mhi_bhi=bhi;
 const uint32_t bhi_offsets[]={0,4,0x28,0x2c,0x30};
 for(unsigned i=0;i<sizeof(bhi_offsets)/sizeof(*bhi_offsets);i++)
  print("op13-wifi-mhi: BHI offset=%x value=%x\n",(uint64_t)bhi_offsets[i],(uint64_t)op13_wifi_mhi_read(0x40400000+bhi+bhi_offsets[i]));
 if(!op13_wifi_mhi_fault)op13_wifi_mhi_ready=1;
 print("op13-wifi-mhi: survey-ready=%d; no firmware, DMA, scan or connection\n",(uint64_t)op13_wifi_mhi_ready);
}

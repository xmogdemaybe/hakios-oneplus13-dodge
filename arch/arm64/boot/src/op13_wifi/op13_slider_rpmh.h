/* RPMh protocol wrappers from the ios-dodge's slider code (needed by WiFi) */
struct op13_slider_cmd_db {
 uint64_t revision; void *query;
 efi_status (*address)(void *,const char *,uint32_t *);
};
struct op13_slider_rpmh {
 uint64_t revision; void *init;
 efi_status (*valid)(uint32_t,uint8_t *);
 efi_status (*count)(uint32_t,uint32_t *);
 void *create_internal,*create_explicit;
 efi_status (*create)(uint32_t,const char *,void **);
 void *invalidate,*callback,*destroy,*find,*churn_all,*churn_single,*finish,*finish_sw,*issue_set,*invalidate_sleep,*invalidate_wake,*read;
 efi_status (*issue)(void *,uint32_t,uint8_t,uint32_t,uint32_t,uint32_t *);
};
_Static_assert(__builtin_offsetof(struct op13_slider_rpmh,create)==0x30,"RPMh create ABI");
_Static_assert(__builtin_offsetof(struct op13_slider_rpmh,issue)==0x98,"RPMh issue ABI");
static void *op13_slider_rail_client;

/* ios-dodge's slider supply: pm_humu_l1 / RPMh ldob1, CmdDb address 0x40700, 1800mV,
 * HPM 7, enable 1 -- voted the way op13_wifi_rails.inc votes (EFI RPMh protocol) */
/* The amplifiers' supplies (the device tree's own: aw882xx_smartpa@34/@35 ride
 * pm_humu_bob1/bob2, Android's resource names "bobb1"/"bobb2"). These are level-class
 * rails: the vote is an index into the resource's own level table in the command
 * database (the ADSP rails' way), not millivolts -- millivolts were refused. */
int op13_amp_rails_vote(void)
{
	const efi_guid cg={0x1c34f691,0xd33d,0x4e14,{0xb8,0xf8,0x32,0xc6,0xc0,0x29,0xe9,0x5b}};
	const efi_guid rg={0xe1d0b573,0xf29f,0x495d,{0x93,0x52,0xca,0x0d,0xd4,0x2a,0x0a,0x74}};
	struct cmd_db_lite {
		uint32_t version; uint8_t magic[4];
		struct { uint16_t id, header_offset, data_offset, count, version, reserved[3]; } slave[8];
		uint32_t checksum, reserved; uint8_t data[];
	};
	struct entry_lite { char id[8]; uint32_t priority[2]; uint32_t address; uint16_t length, offset; };
	struct op13_slider_cmd_db *cdb=0; struct op13_slider_rpmh *p=0;
	volatile struct cmd_db_lite *db=(volatile struct cmd_db_lite *)0x81c60000UL;
	static const char *const names[2]={"bobb1","bobb2"};
	uint32_t address[2]={0,0}, value[2]={0,0};

	if(EFI_ERROR(BS->locate_protocol(&cg,0,(void**)&cdb))||EFI_ERROR(BS->locate_protocol(&rg,0,(void**)&p))||
	   !cdb||!p||cdb->revision!=0x10000||p->revision!=0x10001||!p->create||!p->issue)return -2;
	if(db->magic[0]!=0xdb||db->magic[1]!=0x30||db->magic[2]!=0x03||db->magic[3]!=0x0c)return -3;
	for(unsigned n=0;n<2;n++){
		char id[8]={0};
		for(unsigned s=0;s<8&&address[n]==0;s++){
			if(db->slave[s].id==0||db->slave[s].count>512)continue;
			for(unsigned i=0;i<db->slave[s].count;i++){
				const volatile struct entry_lite *e=(const volatile struct entry_lite *)
				    (db->data+db->slave[s].header_offset+i*sizeof(struct entry_lite));
				const volatile uint8_t *table;
				for(unsigned c=0;c<8;c++)id[c]=names[n][c]?names[n][c]:0;
				if(memcmp((const void*)e->id,id,8)!=0)continue;
				table=db->data+db->slave[s].data_offset+e->offset;
				print("op13-amp-rail: %s addr=%x len=%d table:",(uint64_t)(uintptr_t)names[n],
				    (uint64_t)e->address,(uint64_t)e->length);
				{   /* the levels it offers, said once -- the highest is voted */
					uint32_t best=0;
					for(unsigned l=0;l<e->length/2u&&l<16;l++){
						uint32_t v=(uint32_t)(table[2*l]|table[2*l+1]<<8);
						print(" %d",(uint64_t)v);
						if(v>best)best=v;
					}
					print("\n");
					if(best!=0){address[n]=e->address;value[n]=best;}
				}
				break;
			}
		}
		if(address[n]==0)return -5;
	}
	/* no vote from the loader at all: every form tried -- millivolts, the raw table
	 * code, the index -- either refused or WEDGED the EFI call (and the kernel never
	 * launched). The tables above are said; the answer lies elsewhere */
	(void)address; (void)value;
	print("op13-amp-rail: the tables said, no vote from here\n");
	return 0;
}

int op13_slider_rail_vote(void)
{
 const efi_guid cg={0x1c34f691,0xd33d,0x4e14,{0xb8,0xf8,0x32,0xc6,0xc0,0x29,0xe9,0x5b}};
 const efi_guid rg={0xe1d0b573,0xf29f,0x495d,{0x93,0x52,0xca,0x0d,0xd4,0x2a,0x0a,0x74}};
 struct op13_slider_cmd_db *c=0;struct op13_slider_rpmh *p=0;
 if(op13_slider_rail_client)return 0;
 if(EFI_ERROR(BS->locate_protocol(&cg,0,(void**)&c))||EFI_ERROR(BS->locate_protocol(&rg,0,(void**)&p))||
    !c||!p||c->revision!=0x10000||p->revision!=0x10001||!c->address||!p->create||!p->issue)return -2;
 uint32_t address=0;
 efi_status cs=c->address(c,"pm_humu_l1",&address);
 print("op13-slider-rail: pm_humu_l1 address=%x status=%x\n",(uint64_t)address,cs);
 if(address==0)address=0x40700;  /* ios-dodge's CmdDb address for ldob1, the name is not in this phone's table */
 efi_status rs=p->create(2,"hakios-slider-rail",&op13_slider_rail_client);
 if(EFI_ERROR(rs)||!op13_slider_rail_client)return -4;
 uint32_t request=0;
 rs=p->issue(op13_slider_rail_client,0,0,address,1800,&request);
 print("op13-slider-rail: 1800mV status=%x request=%d\n",rs,(uint64_t)request);
 if(EFI_ERROR(rs))return -5;
 request=0;
 rs=p->issue(op13_slider_rail_client,0,0,address+8,7,&request);
 print("op13-slider-rail: HPM7 status=%x request=%d\n",rs,(uint64_t)request);
 request=0;
 rs=p->issue(op13_slider_rail_client,0,0,address+4,1,&request);
 print("op13-slider-rail: enable status=%x request=%d\n",rs,(uint64_t)request);
 if(EFI_ERROR(rs))return -6;
 BS->stall(10000);
 print("op13-slider-rail: the sensor's supply is on\n");return 0;
}

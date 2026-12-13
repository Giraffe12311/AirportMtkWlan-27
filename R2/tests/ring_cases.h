static uint8_t small_storage[SMALL_DMA_SIZE] __attribute__((aligned(4096)));
static uint8_t wa_storage[DMA_BLOCKS][DMA_BLOCK_SIZE] __attribute__((aligned(4096)));
static uint8_t rx_storage[DMA_BLOCKS][DMA_BLOCK_SIZE] __attribute__((aligned(4096)));
static uint8_t tx_storage[DMA_BLOCKS][DMA_BLOCK_SIZE] __attribute__((aligned(4096)));
static uint8_t big_storage[DMA_BLOCKS][DMA_BLOCK_SIZE] __attribute__((aligned(4096)));
#define RX_DONE44 0x802c0000u

static void reset_mock_allocator(void){
  allocated=0;dma_release_errors=0;
  mock_next_handle=mock_alloc_calls=mock_map_calls=mock_free_calls=mock_unmap_calls=0;
  mock_map_fail_ticket=mock_unmap_fail_handle=mock_free_fail_handle=mock_alloc_fail_ticket=-1;
  for(unsigned i=0;i<MOCK_HANDLES;i++){
    mock_phys[i]=0x50000000u+(uint64_t)i*0x100000u;
    mock_map_size[i]=MOCK_BLOCK_SIZE;
  }
}

static void init_split(struct dma_split*r,uint8_t storage[DMA_BLOCKS][DMA_BLOCK_SIZE],
                       const uint64_t phys[DMA_BLOCKS],unsigned mask){
  memset(r,0,sizeof *r);r->bytes=(uint64_t)DMA_BLOCKS*DMA_BLOCK_SIZE;r->present=mask;
  for(unsigned i=0;i<DMA_BLOCKS;i++)if(mask&(1u<<i)){
    r->block[i].handle=100+i;r->block[i].phys=phys[i];r->block[i].va=storage[i];
  }
}

static uint8_t*ring_slot_va(const struct dma_split*r,unsigned slot,uint64_t*phys){
  uint8_t*va=NULL;
  if(dma_split_range(r,(uint64_t)slot*DMA_SLOT_SIZE,DMA_SLOT_SIZE,phys,&va))return NULL;
  return va;
}

static int init_fixture(void){
  static const uint64_t wa_phys[DMA_BLOCKS]={0x10000000u,0x12000000u,0x14000000u,0x16000000u};
  static const uint64_t rx_phys[DMA_BLOCKS]={0x20000000u,0x23000000u,0x26000000u,0x29000000u};
  static const uint64_t tx_phys[DMA_BLOCKS]={0x30000000u,0x32000000u,0x35000000u,0x38000000u};
  static const uint64_t big_phys[DMA_BLOCKS]={0x40000000u,0,0,0x48000000u};
  memset(mem,0,sizeof mem);memset(small_storage,0,sizeof small_storage);
  memset(wa_storage,0,sizeof wa_storage);memset(rx_storage,0,sizeof rx_storage);
  memset(tx_storage,0,sizeof tx_storage);memset(big_storage,0,sizeof big_storage);
  SMALLP=0x08000000u;SMALLV=small_storage;
  D17=(volatile uint32_t*)(SMALLV+SMALL_D17_OFF);
  D16=(volatile uint32_t*)(SMALLV+SMALL_D16_OFF);
  DRX=(volatile uint32_t*)(SMALLV+SMALL_DRX_OFF);
  DRX2=(volatile uint32_t*)(SMALLV+SMALL_DRX2_OFF);
  DDATA=(volatile uint32_t*)(SMALLV+SMALL_DDATA_OFF);
  DTX=(volatile uint32_t*)(SMALLV+SMALL_DTX_OFF);TXWIV=SMALLV+SMALL_TXWI_OFF;
  P17=SMALLP+SMALL_D17_OFF;P16=SMALLP+SMALL_D16_OFF;PRX=SMALLP+SMALL_DRX_OFF;
  P2=SMALLP+SMALL_DRX2_OFF;PTX=SMALLP+SMALL_DTX_OFF;PTXWI=SMALLP+SMALL_TXWI_OFF;
  init_split(&g_wa,wa_storage,wa_phys,0xfu);
  init_split(&g_rxdata,rx_storage,rx_phys,0xfu);
  init_split(&g_txpayload,tx_storage,tx_phys,0xfu);
  init_split(&g_big,big_storage,big_phys,BIG_BLOCK_MASK);
  g_wa_n=256;cursor[0]=cursor[1]=cursor[2]=0;complete_after_rx=0;
  io_error=reply=scanning=listening=seen=event_trace=0;
  p17=p16=cons16=last16=txprod=0;g_txstatus=0;g_qidx=3;g_rate=0;
  tx_waits=tx_polls=tx_peak=0;
  if(dma_fill_rx_descriptors(DRX2,&g_wa,256) ||
     dma_fill_rx_descriptors(DDATA,&g_rxdata,256))return 1;
  for(unsigned i=0;i<8;i++){
    uint64_t phys=0;uint8_t*va=NULL;
    if(dma_split_range(&g_big,RXOFF+(uint64_t)i*DMA_SLOT_SIZE,DMA_SLOT_SIZE,&phys,&va))return 1;
    DRX[i*4]=(uint32_t)phys;DRX[i*4+1]=((DMA_SLOT_SIZE&0x3fff)<<16)|(1u<<30);
    DRX[i*4+2]=DRX[i*4+3]=0;
  }
  return 0;
}

static int test_dma_lifecycle(void){
  struct dma_split work={0};
  reset_mock_allocator();
  mock_alloc_fail_ticket=3;
  if(!dma_alloc_split(&work,"partial-alloc",0xfu) || allocated!=3)return 1;
  if(dma_release_all() || allocated || mock_free_calls!=3 || mock_unmap_calls!=3)return 2;
  puts("PASS DMA partial allocation failure rolls back three mapped handles");

  reset_mock_allocator();mock_map_fail_ticket=2;
  if(!dma_alloc_split(&work,"partial-map",0xfu) || allocated!=2 || mock_free_calls!=1)return 3;
  if(dma_release_all() || allocated || mock_free_calls!=3 || mock_unmap_calls!=2)return 4;
  puts("PASS DMA mapping failure rolls back its handle and earlier mappings");

  reset_mock_allocator();mock_phys[0]=UINT32_MAX-0x1000u;
  if(!dma_alloc_split(&work,"oob",1) || allocated || mock_free_calls!=1 || mock_unmap_calls!=1)return 5;
  puts("PASS DMA physical address overflow is rejected before ring setup");

  reset_mock_allocator();mock_map_size[0]=0x10000u;
  if(!dma_alloc_split(&work,"short-map",1) || allocated || mock_free_calls!=1 || mock_unmap_calls!=1)return 6;
  puts("PASS short DMA mapping is rejected and released");

  reset_mock_allocator();
  uint64_t small_handle=0,small_phys=0;void*small_va=NULL;
  if(dmalloc(SMALL_DMA_SIZE,"layout-small",&small_handle,&small_phys,&small_va) ||
     dma_alloc_split(&g_wa,"layout-wa",0xfu) ||dma_alloc_split(&g_rxdata,"layout-rx",0xfu) ||
     dma_alloc_split(&g_txpayload,"layout-tx",0xfu) ||dma_alloc_split(&g_big,"layout-big",BIG_BLOCK_MASK))
    return 7;
  if(allocated!=14 || g_wa.present!=0xfu || g_rxdata.present!=0xfu ||
     g_txpayload.present!=0xfu || g_big.present!=BIG_BLOCK_MASK)return 8;
  for(unsigned i=0;i<allocated;i++)if(!allocations[i].size || allocations[i].size>DMA_BLOCK_SIZE)return 9;
  uint64_t phys=0;uint8_t*va=NULL;
  if(!dma_split_range(&g_big,DMA_BLOCK_SIZE,4096,&phys,&va))return 10;
  if(dma_split_range(&g_big,RXOFF,8*DMA_SLOT_SIZE,&phys,&va))return 14;
  if(dma_release_all() || allocated || mock_free_calls!=14 || mock_unmap_calls!=14)return 11;
  puts("PASS 14-handle split layout, 128 KiB cap and compact staging");

  reset_mock_allocator();
  mock_phys[0]=(uint64_t)UINT32_MAX+1-DMA_BLOCK_SIZE;
  if(dma_alloc_split(&work,"last-page",1) ||
     dma_split_range(&work,DMA_BLOCK_SIZE-DMA_SLOT_SIZE,DMA_SLOT_SIZE,&phys,&va) ||
     phys+DMA_SLOT_SIZE-1!=UINT32_MAX || dma_release_all())return 15;
  reset_mock_allocator();
  mock_map_fail_ticket=0;
  mock_free_fail_handle=0;
  if(!dma_alloc_split(&work,"rollback-error",1) || dma_release_all()!=1)return 16;
  puts("PASS DMA last address and rollback error reporting");

  reset_mock_allocator();
  if(dmalloc(SMALL_DMA_SIZE,"release-error",&small_handle,&small_phys,&small_va))return 12;
  mock_free_fail_handle=0;
  if(dma_release_all()!=1 || allocated)return 13;
  dma_release_errors=0;
  puts("PASS release error is counted after all cleanup attempts");
  return 0;
}

static int test_tx_segments(void){
  uint8_t packet[1532]={8,1};
  for(unsigned turn=0;turn<513;turn++){
    unsigned slot=turn%256;
    packet[32]=(uint8_t)turn;packet[33]=(uint8_t)(turn>>8);
    wr(TXRING+12,(turn+1)%256);
    if(tx_send_frame(packet,sizeof packet,0,"test"))return 20;
    uint64_t payload_phys=0,txwi_phys=0;uint8_t*payload=ring_slot_va(&g_txpayload,slot,&payload_phys);
    uint8_t*txwi=NULL;
    if(!payload || dma_small_range(SMALL_TXWI_OFF+(uint64_t)slot*TX_HEADER_SIZE,TX_HEADER_SIZE,
                                   SMALLP,SMALLV,&txwi_phys,&txwi))return 21;
    struct txwi_t*t=(struct txwi_t*)txwi;
    if(DTX[slot*4]!=txwi_phys || t->ptr[0].b0!=payload_phys ||
       memcmp(payload,packet,sizeof packet) || rr(TXRING+8)!=(turn+1)%256)return 22;
    if(turn){
      unsigned previous=(turn-1)%256;
      uint64_t previous_phys=0;uint8_t*previous_data=ring_slot_va(&g_txpayload,previous,&previous_phys);
      (void)previous_phys;
      if(!previous_data || le16r(previous_data+32)!=turn-1)return 23;
    }
  }
  if(!tx_send_frame(packet,2049,0,"oversize") || txprod!=513)return 24;
  puts("PASS 513 TX submissions across four noncontiguous payload blocks and wraparound");

  g_txstatus=0;tx_waits=tx_polls=tx_peak=0;txprod=0;
  complete_after_rx=1;
  cursor[0]=0;DRX[0]=0x12340000;DRX[1]=RX_DONE44;wr(TXRING+12,0);
  int delayed=tx_send_frame(packet,sizeof packet,0,"delayed");
  if(delayed || cursor[0]!=1 || tx_waits!=1 || tx_peak!=1 || tx_polls!=1){
    printf("RX-during-TX diagnostic rc=%d cursor=%u waits=%llu peak=%u polls=%llu io=%d rx=0x%x tx=%u\n",
           delayed,cursor[0],tx_waits,tx_peak,tx_polls,io_error,DRX[1],rr(TXRING+12));
    return 25;
  }
  complete_after_rx=0;
  puts("PASS RX staging refill during TX wait");
  return 0;
}

static int test_tx_fields(void){
  uint8_t packet[1532]={8,1};
  txprod=0;g_txstatus=0;
  g_qidx=3;
  wr(TXRING+12,1);if(tx_send_tagged(packet,sizeof packet,0,"probe",37))return 30;
  uint8_t*header=NULL;uint64_t phys=0;
  if(dma_small_range(SMALL_TXWI_OFF,TX_HEADER_SIZE,SMALLP,SMALLV,&phys,&header))return 31;
  if(le32r(header+20)!=0x425)return 32;
  uint8_t statuses[72]={72,[23]=36,[55]=37};
  consume(statuses,sizeof statuses,NULL);
  if(last_status_pid!=37)return 33;
  puts("PASS isolated gateway TX identifier and multi-record status");

  for(unsigned turn=0;turn<4;turn++){
    g_qidx=turn%2?1:3;unsigned slot=txprod%TX_SLOTS;
    wr(TXRING+12,(txprod+1)%TX_SLOTS);
    if(tx_send_frame(packet,sizeof packet,0,"queue"))return 34;
    if(dma_small_range(SMALL_TXWI_OFF+(uint64_t)slot*TX_HEADER_SIZE,TX_HEADER_SIZE,
                       SMALLP,SMALLV,&phys,&header))return 35;
    if((le32r(header)>>25)!=g_qidx || le32r(header+20)!=1)return 36;
  }
  g_qidx=3;
  puts("PASS alternating TX queues without leaking probe flags");

  if(g_data_rate!=0x4a || set_data_rate("24"))return 37;
  for(unsigned turn=0;turn<3;turn++){
    static const char*names[]={NULL,"24","54"};
    uint32_t want=turn==2?0x4c:0x49;unsigned slot=txprod%TX_SLOTS;
    wr(TXRING+12,(txprod+1)%TX_SLOTS);
    if(turn&&set_data_rate(names[turn]))return 38;
    if(tx_send_frame(packet,sizeof packet,0,"rate") ||
       dma_small_range(SMALL_TXWI_OFF+(uint64_t)slot*TX_HEADER_SIZE,TX_HEADER_SIZE,
                       SMALLP,SMALLV,&phys,&header) ||
       ((le32r(header+24)>>16)&0x3fff)!=want)return 39;
  }
  if(!set_data_rate("7") || g_data_rate!=0x4c)return 40;
  packet[4]=1;unsigned slot=txprod%TX_SLOTS;
  wr(TXRING+12,(txprod+1)%TX_SLOTS);
  if(tx_send_frame(packet,sizeof packet,0,"broadcast") ||
     dma_small_range(SMALL_TXWI_OFF+(uint64_t)slot*TX_HEADER_SIZE,TX_HEADER_SIZE,
                     SMALLP,SMALLV,&phys,&header) ||
     ((le32r(header+24)>>16)&0x3fff)!=0x4b)return 41;
  packet[4]=0;packet[0]=0;slot=txprod%TX_SLOTS;
  wr(TXRING+12,(txprod+1)%TX_SLOTS);
  if(tx_send_frame(packet,sizeof packet,0,"management") ||
     dma_small_range(SMALL_TXWI_OFF+(uint64_t)slot*TX_HEADER_SIZE,TX_HEADER_SIZE,
                     SMALLP,SMALLV,&phys,&header) ||
     ((le32r(header+24)>>16)&0x3fff))return 42;
  puts("PASS rate encoding and management frame isolation");
  return 0;
}

static int reset_receive_rings(void){
  cursor[0]=cursor[1]=cursor[2]=0;io_error=0;
  for(unsigned i=0;i<8;i++)DRX[i*4+1]=0;
  for(unsigned i=0;i<256;i++){DRX2[i*4+1]=0;DDATA[i*4+1]=0;}
  memset(mem,0,sizeof mem);
  return 0;
}

static int test_rx_segments(void){
  if(reset_receive_rings())return 50;
  cursor[2]=63;wr(0xd4520+12,65);
  DDATA[63*4+1]=RX_DONE44;
  DDATA[64*4+1]=RX_DONE44;
  if(pump(NULL)!=2 || cursor[2]!=65)return 51;
  if(DDATA[63*4]!=(uint32_t)(g_rxdata.block[0].phys+63*DMA_SLOT_SIZE) ||
     DDATA[64*4]!=(uint32_t)g_rxdata.block[1].phys)return 52;
  cursor[2]=255;wr(0xd4520+12,0);DDATA[255*4+1]=RX_DONE44;
  if(pump(NULL)!=1 || cursor[2]!=0 ||
     DDATA[255*4]!=(uint32_t)(g_rxdata.block[3].phys+63*DMA_SLOT_SIZE))return 53;
  puts("PASS RX data refill across block 0/1 boundary and final-to-first wraparound");

  reset_receive_rings();cursor[1]=255;wr(0xd4540+12,1);
  for(unsigned i=0;i<3;i++)DRX2[i*4+1]=(i==2)?0:RX_DONE44;
  DRX2[255*4+1]=DRX2[0*4+1]=RX_DONE44;
  if(pump(NULL)!=2 || cursor[1]!=1 ||
     DRX2[255*4]!=(uint32_t)(g_wa.block[3].phys+63*DMA_SLOT_SIZE))return 54;
  puts("PASS 256-slot WA ring across block boundary and wraparound");

  reset_receive_rings();cursor[1]=63;wr(0xd4540+12,65);
  for(unsigned slot=63;slot<=64;slot++){
    uint64_t slot_phys=0;uint8_t*a=ring_slot_va(&g_wa,slot,&slot_phys);
    if(!a)return 55;
    memset(a,0,DMA_SLOT_SIZE);a[0]=44;a[3]=0x38;a[24]=20;a[28]=0xf0;a[29]=1;((uint16_t*)a)[0]=44;
    if(slot==64){a[28]=1;a[36]=3;}
    DRX2[slot*4+1]=RX_DONE44;
  }
  struct pending q={UNI_CMD,1,3,0};
  if(pump(&q)!=2 || q.result!=1 || io_error)return 56;
  puts("PASS WA command reply across block 0/1 while all descriptors refill");

  /* Full-ring wraparound (cursor == DIDX with DDONE=1 on all slots) must not deadlock. */
  reset_receive_rings();
  cursor[2]=42;wr(0xd4520+12,42);
  for(unsigned i=0;i<256;i++)DDATA[i*4+1]=RX_DONE44;
  if(pump(NULL)!=256 || cursor[2]!=42 || io_error)return 57;
  if(rr(0xd4520+8)!=41)return 58;
  for(unsigned i=0;i<256;i++)if(DDATA[i*4+1]>>31)return 59;
  /* Empty ring (cursor == DIDX with DDONE=0) must consume 0 slots. */
  if(pump(NULL)!=0 || cursor[2]!=42 || io_error)return 60;
  puts("PASS RX full-ring wraparound drain breaks cursor==DIDX deadlock");
  return 0;
}

int main(void){
  if(test_dma_lifecycle())return 1;
  if(init_fixture())return 2;
  if(test_tx_segments())return 3;
  if(test_tx_fields())return 4;
  if(test_rx_segments())return 5;

  long pl=0,rl=0;
  uint8_t*pf=load_file("firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin",&pl);
  uint8_t*rf=load_file("firmware/mwx_mt7922_ram_code_1.bin",&rl);
  if(!pf || !rf || !valid_files(pf,pl,rf,rl) || valid_files(pf,8,rf,rl))return 6;
  free(pf);free(rf);
  puts("PASS firmware boundary validation");
  puts("离线 DMA 分段、非连续地址、跨段、回绕和失败清理全部通过");
  return 0;
}

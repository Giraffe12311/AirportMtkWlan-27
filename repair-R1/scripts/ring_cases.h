int main(void){
    long pl,rl;
    uint8_t *pf=load_file("src/analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin",&pl);
    uint8_t *rf=load_file("src/analysis/a2x-src/fw/mwx_mt7922_ram_code_1.bin",&rl);
    if(!pf || !rf || !valid_files(pf,pl,rf,rl) || valid_files(pf,8,rf,rl)) return 1;
    free(pf);free(rf);
    for(unsigned count=256;count<=512;count*=2){
        g_wa_n=count;
        cursor[1]=count-1;
        wr(0xd454c,1);
        DRX2[(count-1)*4+1]=0x802c0000;
        DRX2[1]=0x802c0000;
        if(pump(NULL)!=2 || cursor[1]!=1 || rr(0xd4548)!=0 || pump(NULL))return 2;
        cursor[1]=32;
        DRX2[1]=0x802c0000;
        if(pump(NULL)!=1 || cursor[1]!=1) return 3;
    }
    wr(0xd454c,3);DRX2[5]=0x802c0000;DRX2[9]=0x802c0000;
    uint8_t *a=WAV+2048; a[0]=44;a[3]=0x38;a[24]=20;a[28]=0xf0;a[29]=1;
    memcpy(a+2048,a,44);a[2048+28]=1;a[2048+36]=3;
    struct pending q={UNI_CMD,1,3,0};
    if(pump(&q)!=2 || q.result!=1 || io_error)return 4;
    puts("固件边界、两种环容量、回绕、复位和异步分流通过");
    return 0;
}

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "src/wpa2.h"

/* RFC 3394 AES-128 Key Wrap helper for test vector & simulated AP M3/G1. */
static int test_aes_wrap(const uint8_t kek[16],const uint8_t *plain,size_t plen,
                         uint8_t *cipher,size_t *clen){
    if(plen<16 || (plen%8)!=0 || plen>512)return -1;
    size_t n=plen/8;
    uint8_t a[8]={0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6};
    uint8_t r[512], b[16], enc[16];
    memcpy(r,plain,plen);
    for(int j=0;j<=5;j++){
        for(size_t i=1;i<=n;i++){
            memcpy(b,a,8);
            memcpy(b+8,r+(i-1)*8,8);
            if(wpa2_aes_ecb(kek,1,b,enc))return -1;
            uint64_t t=(uint64_t)n*(uint64_t)j+(uint64_t)i;
            memcpy(a,enc,8);
            for(int k=0;k<8;k++)a[7-k]^=(uint8_t)(t>>(k*8));
            memcpy(r+(i-1)*8,enc+8,8);
        }
    }
    memcpy(cipher,a,8);
    memcpy(cipher+8,r,plen);
    *clen=plen+8;
    return 0;
}

static size_t make_ap_eapol(const uint8_t ap[6],const uint8_t sta[6],uint16_t ki,
                            const uint8_t replay[8],const uint8_t nonce[32],
                            const uint8_t *kd,size_t kd_len,const uint8_t *kck,
                            uint8_t *out,size_t cap){
    size_t elen=4+95+kd_len;
    assert(32+elen<=cap);
    memset(out,0,32+elen);
    out[0]=0x08; out[1]=0x02; /* FromDS=1 */
    memcpy(out+4,sta,6); memcpy(out+10,ap,6); memcpy(out+16,ap,6);
    static const uint8_t snap8e[8]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
    memcpy(out+24,snap8e,8);
    uint8_t *e=out+32;
    e[0]=2; e[1]=3; wpa2_put_be16(e+2,(uint16_t)(95+kd_len));
    e[4]=2; wpa2_put_be16(e+5,ki); wpa2_put_be16(e+7,16);
    memcpy(e+9,replay,8);
    if(nonce)memcpy(e+17,nonce,32);
    wpa2_put_be16(e+97,(uint16_t)kd_len);
    if(kd_len && kd)memcpy(e+99,kd,kd_len);
    if(kck){
        uint8_t mic[20];
        wpa2_hmac_sha1(kck,16,e,elen,mic);
        memcpy(e+81,mic,16);
    }
    return 32+elen;
}

int main(void){
    /* 1. IEEE 802.11i PBKDF2-HMAC-SHA1 test vector: pass="password", ssid="IEEE" */
    uint8_t pmk[32];
    static const uint8_t want_pmk[32]={
        0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
        0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e
    };
    assert(wpa2_derive_pmk("password",(const uint8_t*)"IEEE",4,pmk)==0);
    assert(memcmp(pmk,want_pmk,32)==0);
    /* Raw 64-hex PSK */
    assert(wpa2_derive_pmk("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e",
                           (const uint8_t*)"IEEE",4,pmk)==0);
    assert(memcmp(pmk,want_pmk,32)==0);
    /* Reject invalid passphrase length */
    assert(wpa2_derive_pmk("short",(const uint8_t*)"IEEE",4,pmk)!=0);

    /* 2. RFC 3394 Section 4.1 AES-128 Key Wrap/Unwrap official test vector */
    static const uint8_t kek[16]={0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
                                  0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
    static const uint8_t keydata[16]={0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
                                      0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    static const uint8_t want_wrapped[24]={
        0x1f,0xa6,0x8b,0x0a,0x81,0x12,0xb4,0x47,0xae,0xf3,0x4b,0xd8,
        0xfb,0x5a,0x7b,0x82,0x9d,0x3e,0x86,0x23,0x71,0xd2,0xcf,0xe5
    };
    uint8_t wrapped[32], unwrapped[32]; size_t wlen=0, ulen=0;
    assert(test_aes_wrap(kek,keydata,16,wrapped,&wlen)==0 && wlen==24);
    assert(memcmp(wrapped,want_wrapped,24)==0);
    assert(wpa2_aes_unwrap(kek,want_wrapped,24,unwrapped,&ulen)==0 && ulen==16);
    assert(memcmp(unwrapped,keydata,16)==0);
    wrapped[0]^=1;
    assert(wpa2_aes_unwrap(kek,wrapped,24,unwrapped,&ulen)!=0);

    /* 3. CCMP-128 encrypt/decrypt round-trip (Data + QoS Data + tamper detection) */
    uint8_t plain[128], enc[160], dec[160];
    memset(plain,0,sizeof plain);
    plain[0]=0x08; plain[1]=0x01; /* Data ToDS */
    memcpy(plain+4,(uint8_t[]){0x02,0,0,0,0,1},6);
    memcpy(plain+10,(uint8_t[]){0x02,0,0,0,0,2},6);
    memcpy(plain+16,(uint8_t[]){0x02,0,0,0,0,3},6);
    for(size_t i=24;i<90;i++)plain[i]=(uint8_t)(i*7+3);
    size_t elen=wpa2_ccmp_encrypt(keydata,0x010203040506ULL,0,plain,90,enc,sizeof enc);
    assert(elen==90+16 && (enc[1]&0x40));
    uint64_t pn_out=0; uint8_t kid_out=99;
    size_t dlen=wpa2_ccmp_decrypt(keydata,enc,elen,&pn_out,&kid_out,dec,sizeof dec);
    assert(dlen==90 && pn_out==0x010203040506ULL && kid_out==0 && memcmp(dec,plain,90)==0);
    /* Bit flip in payload must fail MIC */
    enc[40]^=0x80;
    assert(wpa2_ccmp_decrypt(keydata,enc,elen,&pn_out,&kid_out,dec,sizeof dec)==0);
    enc[40]^=0x80;
    /* Bit flip in AAD (addr1) must fail MIC */
    enc[5]^=0x01;
    assert(wpa2_ccmp_decrypt(keydata,enc,elen,&pn_out,&kid_out,dec,sizeof dec)==0);
    /* QoS Data frame */
    plain[0]=0x88; plain[24]=0x03; plain[25]=0x00;
    elen=wpa2_ccmp_encrypt(keydata,42,1,plain,90,enc,sizeof enc);
    assert(elen==90+16);
    dlen=wpa2_ccmp_decrypt(keydata,enc,elen,&pn_out,&kid_out,dec,sizeof dec);
    assert(dlen==90 && pn_out==42 && kid_out==1 && memcmp(dec,plain,90)==0);

    /* 4. RSN IE parse + build */
    uint8_t beacon[80]={0};
    beacon[0]=0x80; beacon[34]=0x11;
    wpa2_build_rsn_ie(beacon+36,4);
    uint8_t grp=0;
    assert(wpa2_parse_rsn(beacon,58,&grp)==1 && grp==4);
    beacon[36+7]=2; /* TKIP group, CCMP pairwise */
    assert(wpa2_parse_rsn(beacon,58,&grp)==1 && grp==2);
    beacon[36+19]=1; /* 802.1X Enterprise instead of PSK -> reject */
    assert(wpa2_parse_rsn(beacon,58,&grp)==0);

    /* 5. Full 4-Way Handshake (M1 -> M2 -> M3+GTK -> M4) + Group Key Rekey (G1 -> G2) */
    const uint8_t ap[6]={0x02,0x00,0x00,0x00,0x00,0xaa};
    const uint8_t sta[6]={0x02,0x00,0x00,0x00,0x00,0xbb};
    struct wpa2_state w;
    assert(wpa2_init(&w,(const uint8_t*)"TestWPA2",8,"SuperSecretPass123",sta,ap,4)==0);
    assert(w.stage==WPA2_WAIT_M1);

    uint8_t anonce[32], replay1[8]={0,0,0,0,0,0,0,1}, replay2[8]={0,0,0,0,0,0,0,2};
    for(int i=0;i<32;i++)anonce[i]=(uint8_t)(0xa0+i);
    uint8_t m1[256], reply[256]; size_t rlen=0;
    size_t m1_len=make_ap_eapol(ap,sta,0x008a,replay1,anonce,NULL,0,NULL,m1,sizeof m1);
    assert(wpa2_on_eapol(&w,m1,m1_len,reply,sizeof reply,&rlen)==1);
    assert(w.stage==WPA2_WAIT_M3 && rlen==32+4+95+22);

    /* AP derives same PTK and verifies M2 MIC */
    uint8_t ap_ptk[48];
    wpa2_derive_ptk(w.pmk,ap,sta,anonce,w.snonce,ap_ptk);
    assert(memcmp(ap_ptk,w.kck,16)==0 && memcmp(ap_ptk+16,w.kek,16)==0 && memcmp(ap_ptk+32,w.tk,16)==0);
    uint8_t m2_copy[256], m2_mic[20];
    memcpy(m2_copy,reply+32,rlen-32);
    memset(m2_copy+81,0,16);
    wpa2_hmac_sha1(ap_ptk,16,m2_copy,rlen-32,m2_mic);
    assert(memcmp(m2_mic,reply+32+81,16)==0);

    /* AP builds M3 with AES-Key-Wrapped GTK KDE (key_id=1) */
    uint8_t gtk_orig[16];
    for(int i=0;i<16;i++)gtk_orig[i]=(uint8_t)(0x50+i);
    uint8_t kd_plain[32]={0xdd,22, 0x00,0x0f,0xac,0x01, 0x01,0x00};
    memcpy(kd_plain+8,gtk_orig,16);
    kd_plain[24]=0xdd; kd_plain[25]=0; /* padding to multiple of 8 */
    uint8_t kd_wrap[40]; size_t kdw_len=0;
    assert(test_aes_wrap(ap_ptk+16,kd_plain,32,kd_wrap,&kdw_len)==0 && kdw_len==40);

    uint8_t m3[256];
    size_t m3_len=make_ap_eapol(ap,sta,0x13ca,replay2,anonce,kd_wrap,kdw_len,ap_ptk,m3,sizeof m3);
    /* Tampered M3 MIC must be rejected */
    m3[32+81]^=1;
    assert(wpa2_on_eapol(&w,m3,m3_len,reply,sizeof reply,&rlen)==0 && w.stage==WPA2_WAIT_M3);
    m3[32+81]^=1;
    /* Valid M3 -> M4 & WPA2_READY */
    assert(wpa2_on_eapol(&w,m3,m3_len,reply,sizeof reply,&rlen)==2);
    assert(w.stage==WPA2_READY && w.have_gtk && w.gtk_id==1 && memcmp(w.gtk,gtk_orig,16)==0);

    /* Group Key Rekey (G1 -> G2) rotating GTK to key_id=2 */
    uint8_t gtk_new[16], replay3[8]={0,0,0,0,0,0,0,3};
    for(int i=0;i<16;i++)gtk_new[i]=(uint8_t)(0x90+i);
    kd_plain[6]=0x02; memcpy(kd_plain+8,gtk_new,16);
    assert(test_aes_wrap(ap_ptk+16,kd_plain,32,kd_wrap,&kdw_len)==0);
    uint8_t g1[256];
    size_t g1_len=make_ap_eapol(ap,sta,0x1382,replay3,NULL,kd_wrap,kdw_len,ap_ptk,g1,sizeof g1);
    assert(wpa2_on_eapol(&w,g1,g1_len,reply,sizeof reply,&rlen)==3);
    assert(w.gtk_id==2 && memcmp(w.gtk,gtk_new,16)==0 && w.g1_count==1);

    puts("PASS IEEE 802.11i PBKDF2, RFC 3394 AES-Unwrap, CCMP-128, RSN, 4-Way Handshake & GTK Rekey");
    return 0;
}

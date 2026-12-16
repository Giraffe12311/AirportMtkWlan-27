#ifndef MTK_WPA2_H
#define MTK_WPA2_H
#include <CommonCrypto/CommonCrypto.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonKeyDerivation.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mtk_review.h"

/* IEEE 802.11i WPA2-Personal (PSK + CCMP-128) software crypto & 4-Way Handshake. */

enum wpa2_stage { WPA2_OFF, WPA2_WAIT_M1, WPA2_WAIT_M3, WPA2_READY, WPA2_FAILED };

struct wpa2_state {
    enum wpa2_stage stage;
    uint8_t pmk[32], kck[16], kek[16], tk[16], gtk[16];
    uint8_t anonce[32], snonce[32], replay[8];
    uint8_t local[6], ap[6];
    uint8_t rsn_ie[22];
    uint8_t group_cipher, gtk_id, have_gtk;
    uint64_t tx_pn, rx_pn_ucast, rx_pn_bcast;
    unsigned m1_count, m3_count, g1_count, decrypt_ok, decrypt_err, replay_drop;
};

static int wpa2_ct_eq(const uint8_t *a,const uint8_t *b,size_t n){
    uint8_t diff=0;
    for(size_t i=0;i<n;i++)diff|=(uint8_t)(a[i]^b[i]);
    return diff==0;
}

static uint16_t wpa2_be16(const uint8_t *p){return (uint16_t)(((unsigned)p[0]<<8)|p[1]);}
static void wpa2_put_be16(uint8_t *p,uint16_t v){p[0]=(uint8_t)(v>>8);p[1]=(uint8_t)v;}

static int wpa2_hex_nibble(char c){
    if(c>='0' && c<='9')return c-'0';
    if(c>='a' && c<='f')return c-'a'+10;
    if(c>='A' && c<='F')return c-'A'+10;
    return -1;
}

/* Derive 32-byte PMK from ASCII passphrase (8..63) or 64-hex raw PSK. */
static int wpa2_derive_pmk(const char *pass,const uint8_t *ssid,size_t ssid_len,uint8_t pmk[32]){
    if(!pass || !ssid || !ssid_len || ssid_len>32)return -1;
    size_t plen=strlen(pass);
    if(plen==64){
        int all_hex=1;
        for(size_t i=0;i<64;i++)if(wpa2_hex_nibble(pass[i])<0){all_hex=0;break;}
        if(all_hex){
            for(size_t i=0;i<32;i++)
                pmk[i]=(uint8_t)((wpa2_hex_nibble(pass[2*i])<<4)|wpa2_hex_nibble(pass[2*i+1]));
            return 0;
        }
    }
    if(plen<8 || plen>63)return -1;
    return CCKeyDerivationPBKDF(kCCPBKDF2,pass,plen,ssid,ssid_len,
                                kCCPRFHmacAlgSHA1,4096,pmk,32)==kCCSuccess?0:-1;
}

static void wpa2_hmac_sha1(const uint8_t *key,size_t klen,const uint8_t *data,size_t dlen,uint8_t out[20]){
    CCHmac(kCCHmacAlgSHA1,key,klen,data,dlen,out);
}

/* IEEE 802.11i PRF-384 for PTK (48 bytes = KCK[16] || KEK[16] || TK[16]). */
static void wpa2_derive_ptk(const uint8_t pmk[32],const uint8_t aa[6],const uint8_t spa[6],
                            const uint8_t anonce[32],const uint8_t snonce[32],uint8_t ptk[48]){
    static const char label[]="Pairwise key expansion";
    uint8_t buf[sizeof label+76+1];
    size_t pos=0;
    memcpy(buf+pos,label,sizeof label); pos+=sizeof label; /* includes NUL */
    if(memcmp(aa,spa,6)<0){memcpy(buf+pos,aa,6);memcpy(buf+pos+6,spa,6);}
    else{memcpy(buf+pos,spa,6);memcpy(buf+pos+6,aa,6);}
    pos+=12;
    if(memcmp(anonce,snonce,32)<0){memcpy(buf+pos,anonce,32);memcpy(buf+pos+32,snonce,32);}
    else{memcpy(buf+pos,snonce,32);memcpy(buf+pos+32,anonce,32);}
    pos+=64;
    uint8_t out[60];
    for(uint8_t i=0;i<3;i++){
        buf[pos]=i;
        wpa2_hmac_sha1(pmk,32,buf,pos+1,out+i*20);
    }
    memcpy(ptk,out,48);
    memset(out,0,sizeof out);
}

static int wpa2_aes_ecb(const uint8_t key[16],int encrypt,const uint8_t in[16],uint8_t out[16]){
    size_t moved=0;
    return CCCrypt(encrypt?kCCEncrypt:kCCDecrypt,kCCAlgorithmAES128,kCCOptionECBMode,
                   key,16,NULL,in,16,out,16,&moved)==kCCSuccess && moved==16 ? 0 : -1;
}

/* RFC 3394 AES-128 Key Unwrap. */
static int wpa2_aes_unwrap(const uint8_t kek[16],const uint8_t *cipher,size_t clen,
                           uint8_t *plain,size_t *plen){
    if(clen<24 || (clen%8)!=0 || clen>520)return -1;
    size_t n=(clen/8)-1;
    uint8_t a[8], r[512], b[16], dec[16];
    memcpy(a,cipher,8);
    memcpy(r,cipher+8,n*8);
    for(int j=5;j>=0;j--){
        for(size_t i=n;i>=1;i--){
            uint64_t t=(uint64_t)n*(uint64_t)j+(uint64_t)i;
            memcpy(b,a,8);
            for(int k=0;k<8;k++)b[7-k]^=(uint8_t)(t>>(k*8));
            memcpy(b+8,r+(i-1)*8,8);
            if(wpa2_aes_ecb(kek,0,b,dec))return -1;
            memcpy(a,dec,8);
            memcpy(r+(i-1)*8,dec+8,8);
        }
    }
    static const uint8_t iv[8]={0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6};
    if(!wpa2_ct_eq(a,iv,8)){memset(r,0,sizeof r);return -1;}
    memcpy(plain,r,n*8);
    *plen=n*8;
    memset(r,0,sizeof r);
    return 0;
}

/* Build CCMP-128 AAD (22B for non-QoS, 24B for QoS) and 13B Nonce per IEEE 802.11-2012 11.4.3.3. */
static size_t wpa2_ccmp_aad_nonce(const uint8_t *hdr,size_t hlen,uint64_t pn,
                                  uint8_t aad[30],uint8_t nonce[13]){
    int qos=(hdr[0]&0x8c)==0x88;
    aad[0]=(uint8_t)(hdr[0]&0x8f);
    aad[1]=(uint8_t)((hdr[1]&0xc7)|0x40);
    memcpy(aad+2,hdr+4,18);
    aad[20]=(uint8_t)(hdr[22]&0x0f);
    aad[21]=0;
    size_t alen=22;
    uint8_t prio=0;
    if(qos && hlen>=26){
        prio=(uint8_t)(hdr[24]&0x0f);
        aad[22]=prio;
        aad[23]=0;
        alen=24;
    }
    nonce[0]=prio;
    memcpy(nonce+1,hdr+10,6);
    for(int i=0;i<6;i++)nonce[7+i]=(uint8_t)(pn>>((5-i)*8));
    return alen;
}

static int wpa2_ccm_mic(const uint8_t key[16],const uint8_t nonce[13],
                        const uint8_t *aad,size_t alen,const uint8_t *msg,size_t mlen,
                        uint8_t mic[8]){
    uint8_t x[16]={0}, b[16];
    /* B_0: Flags = 0x59 (Adata=1, M'=3 (8B MIC), L'=1 (2B len)) */
    b[0]=0x59;
    memcpy(b+1,nonce,13);
    b[14]=(uint8_t)(mlen>>8);
    b[15]=(uint8_t)mlen;
    if(wpa2_aes_ecb(key,1,b,x))return -1;
    /* AAD blocks: 2-byte length prefix + aad padded to 16B */
    uint8_t abuf[32]={0};
    abuf[0]=(uint8_t)(alen>>8);
    abuf[1]=(uint8_t)alen;
    memcpy(abuf+2,aad,alen);
    size_t atot=((2+alen+15)/16)*16;
    for(size_t off=0;off<atot;off+=16){
        for(int i=0;i<16;i++)b[i]=x[i]^abuf[off+i];
        if(wpa2_aes_ecb(key,1,b,x))return -1;
    }
    /* Message blocks */
    for(size_t off=0;off<mlen;off+=16){
        memset(b,0,16);
        size_t chunk=mlen-off<16?mlen-off:16;
        memcpy(b,msg+off,chunk);
        for(int i=0;i<16;i++)b[i]^=x[i];
        if(wpa2_aes_ecb(key,1,b,x))return -1;
    }
    memcpy(mic,x,8);
    return 0;
}

static int wpa2_ccm_ctr(const uint8_t key[16],const uint8_t nonce[13],
                        const uint8_t *in,uint8_t *out,size_t len,
                        const uint8_t mic_in[8],uint8_t mic_out[8]){
    uint8_t ctr[16]={0}, s[16];
    ctr[0]=0x01; /* L'=1 */
    memcpy(ctr+1,nonce,13);
    /* S_0 masks MIC */
    if(wpa2_aes_ecb(key,1,ctr,s))return -1;
    for(int i=0;i<8;i++)mic_out[i]=mic_in[i]^s[i];
    /* S_1..S_m encrypts/decrypts payload */
    uint16_t blk=1;
    for(size_t off=0;off<len;off+=16,blk++){
        ctr[14]=(uint8_t)(blk>>8);
        ctr[15]=(uint8_t)blk;
        if(wpa2_aes_ecb(key,1,ctr,s))return -1;
        size_t chunk=len-off<16?len-off:16;
        for(size_t i=0;i<chunk;i++)out[off+i]=in[off+i]^s[i];
    }
    return 0;
}

static size_t wpa2_ccmp_encrypt(const uint8_t key[16],uint64_t pn,uint8_t key_id,
                                const uint8_t *plain,size_t plen,uint8_t *out,size_t cap){
    if(plen<24 || (plain[0]!=0x08 && plain[0]!=0x88))return 0;
    size_t hlen=plain[0]==0x88?26:24;
    if(plen<=hlen || plen+16>cap || pn==0 || pn>0xffffffffffffULL)return 0;
    size_t mlen=plen-hlen;
    memcpy(out,plain,hlen);
    out[1]|=0x40; /* Protected */
    uint8_t *ccmp=out+hlen;
    ccmp[0]=(uint8_t)(pn&0xff);
    ccmp[1]=(uint8_t)((pn>>8)&0xff);
    ccmp[2]=0;
    ccmp[3]=(uint8_t)(((key_id&3u)<<6)|0x20u); /* ExtIV */
    ccmp[4]=(uint8_t)((pn>>16)&0xff);
    ccmp[5]=(uint8_t)((pn>>24)&0xff);
    ccmp[6]=(uint8_t)((pn>>32)&0xff);
    ccmp[7]=(uint8_t)((pn>>40)&0xff);
    uint8_t aad[30], nonce[13], mic[8], enc_mic[8];
    size_t alen=wpa2_ccmp_aad_nonce(out,hlen,pn,aad,nonce);
    if(wpa2_ccm_mic(key,nonce,aad,alen,plain+hlen,mlen,mic))return 0;
    if(wpa2_ccm_ctr(key,nonce,plain+hlen,out+hlen+8,mlen,mic,enc_mic))return 0;
    memcpy(out+hlen+8+mlen,enc_mic,8);
    return hlen+8+mlen+8;
}

static size_t wpa2_ccmp_decrypt(const uint8_t key[16],const uint8_t *enc,size_t elen,
                                uint64_t *pn_out,uint8_t *key_id_out,
                                uint8_t *out,size_t cap){
    if(elen<41 || (enc[0]!=0x08 && enc[0]!=0x88) || !(enc[1]&0x40))return 0;
    size_t hlen=enc[0]==0x88?26:24;
    if(elen<=hlen+16 || elen-16>cap)return 0;
    const uint8_t *ccmp=enc+hlen;
    if(!(ccmp[3]&0x20) || ccmp[2])return 0;
    uint64_t pn=((uint64_t)ccmp[0]) | ((uint64_t)ccmp[1]<<8) |
                ((uint64_t)ccmp[4]<<16) | ((uint64_t)ccmp[5]<<24) |
                ((uint64_t)ccmp[6]<<32) | ((uint64_t)ccmp[7]<<40);
    uint8_t key_id=(uint8_t)((ccmp[3]>>6)&3);
    size_t mlen=elen-hlen-16;
    uint8_t aad[30], nonce[13], dec_mic[8], calc_mic[8];
    size_t alen=wpa2_ccmp_aad_nonce(enc,hlen,pn,aad,nonce);
    if(wpa2_ccm_ctr(key,nonce,enc+hlen+8,out+hlen,mlen,enc+hlen+8+mlen,dec_mic))return 0;
    if(wpa2_ccm_mic(key,nonce,aad,alen,out+hlen,mlen,calc_mic))return 0;
    if(!wpa2_ct_eq(dec_mic,calc_mic,8))return 0;
    memcpy(out,enc,hlen);
    out[1]&=(uint8_t)~0x40;
    if(pn_out)*pn_out=pn;
    if(key_id_out)*key_id_out=key_id;
    return hlen+mlen;
}

/* Parse beacon/probe-resp RSN IE (tag 48). Returns 1 if WPA2-PSK CCMP is supported. */
static int wpa2_parse_rsn(const uint8_t *f,size_t n,uint8_t *group_cipher){
    if(n<36)return 0;
    static const uint8_t oui[3]={0x00,0x0f,0xac};
    for(size_t i=36;i+2<=n;){
        uint8_t id=f[i], len=f[i+1];
        i+=2;
        if(len>n-i)break;
        if(id==48 && len>=20 && le16r(f+i)==1){
            const uint8_t *p=f+i;
            if(memcmp(p+2,oui,3))return 0;
            uint8_t grp=p[5];
            if(grp!=4 && grp!=2)return 0; /* CCMP or TKIP group */
            size_t pos=6;
            if(pos+2>len)return 0;
            unsigned pc=le16r(p+pos); pos+=2;
            if(pos+pc*4>len)return 0;
            int has_ccmp=0;
            for(unsigned k=0;k<pc;k++){
                if(!memcmp(p+pos+k*4,oui,3) && p[pos+k*4+3]==4)has_ccmp=1;
            }
            pos+=pc*4;
            if(!has_ccmp || pos+2>len)return 0;
            unsigned ac=le16r(p+pos); pos+=2;
            if(pos+ac*4>len)return 0;
            int has_psk=0;
            for(unsigned k=0;k<ac;k++){
                if(!memcmp(p+pos+k*4,oui,3) && p[pos+k*4+3]==2)has_psk=1;
            }
            if(has_psk){
                if(group_cipher)*group_cipher=grp;
                return 1;
            }
        }
        i+=len;
    }
    return 0;
}

static void wpa2_build_rsn_ie(uint8_t ie[22],uint8_t group_cipher){
    static const uint8_t tpl[22]={
        48,20, 0x01,0x00,
        0x00,0x0f,0xac,0x04, /* group cipher */
        0x01,0x00, 0x00,0x0f,0xac,0x04, /* 1 pairwise: CCMP */
        0x01,0x00, 0x00,0x0f,0xac,0x02, /* 1 AKM: PSK */
        0x00,0x00 /* RSN caps */
    };
    memcpy(ie,tpl,22);
    ie[7]=group_cipher?group_cipher:4;
}

static int wpa2_init(struct wpa2_state *w,const uint8_t *ssid,size_t ssid_len,const char *pass,
                     const uint8_t local[6],const uint8_t ap[6],uint8_t group_cipher){
    memset(w,0,sizeof *w);
    if(wpa2_derive_pmk(pass,ssid,ssid_len,w->pmk))return -1;
    memcpy(w->local,local,6);
    memcpy(w->ap,ap,6);
    w->group_cipher=group_cipher?group_cipher:4;
    wpa2_build_rsn_ie(w->rsn_ie,w->group_cipher);
    arc4random_buf(w->snonce,sizeof w->snonce);
    w->stage=WPA2_WAIT_M1;
    return 0;
}

static size_t wpa2_build_eapol(const struct wpa2_state *w,uint16_t key_info,
                               const uint8_t *nonce,const uint8_t *key_data,size_t kd_len,
                               uint8_t *out,size_t cap){
    size_t eapol_len=4+95+kd_len;
    size_t total=32+eapol_len;
    if(total>cap)return 0;
    memset(out,0,total);
    out[0]=0x08; out[1]=0x01; /* Data, ToDS=1 */
    memcpy(out+4,w->ap,6);
    memcpy(out+10,w->local,6);
    memcpy(out+16,w->ap,6);
    static const uint8_t eapol_snap[8]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
    memcpy(out+24,eapol_snap,8);
    uint8_t *e=out+32;
    e[0]=1; /* EAPOL v1 */
    e[1]=3; /* EAPOL-Key */
    wpa2_put_be16(e+2,(uint16_t)(95+kd_len));
    e[4]=2; /* RSN Key Descriptor */
    wpa2_put_be16(e+5,key_info);
    wpa2_put_be16(e+7,16); /* Key Length: 16 (CCMP) */
    memcpy(e+9,w->replay,8);
    if(nonce)memcpy(e+17,nonce,32);
    wpa2_put_be16(e+97,(uint16_t)kd_len);
    if(kd_len && key_data)memcpy(e+99,key_data,kd_len);
    uint8_t mic[20];
    wpa2_hmac_sha1(w->kck,16,e,eapol_len,mic);
    memcpy(e+81,mic,16);
    return total;
}

static int wpa2_extract_gtk(const uint8_t *kd,size_t len,uint8_t gtk[16],uint8_t *gtk_id){
    static const uint8_t gtk_oui[4]={0x00,0x0f,0xac,0x01};
    for(size_t i=0;i+2<=len;){
        uint8_t tag=kd[i], l=kd[i+1];
        if(tag==0xdd && l==0)break; /* padding */
        i+=2;
        if(l>len-i)break;
        if(tag==0xdd && l>=22 && !memcmp(kd+i,gtk_oui,4)){
            *gtk_id=(uint8_t)(kd[i+4]&3);
            memcpy(gtk,kd+i+6,16);
            return 1;
        }
        i+=l;
    }
    return 0;
}

/* Process incoming EAPOL-Key frame. Returns:
 * 0 = not EAPOL or ignored, 1 = send M2, 2 = send M4 (ready!), 3 = send Group M2 (GTK updated). */
static int wpa2_on_eapol(struct wpa2_state *w,const uint8_t *f,size_t n,
                         uint8_t *reply,size_t cap,size_t *reply_len){
    *reply_len=0;
    if(w->stage==WPA2_OFF || w->stage==WPA2_FAILED)return 0;
    if(n<32+99 || (f[0]!=0x08 && f[0]!=0x88) || (f[1]&0x87)!=2)return 0;
    if(memcmp(f+4,w->local,6) || memcmp(f+10,w->ap,6))return 0;
    size_t off=f[0]==0x88?26:24;
    static const uint8_t eapol_snap[8]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
    if(n<off+8+99 || memcmp(f+off,eapol_snap,8))return 0;
    const uint8_t *e=f+off+8;
    size_t elen=n-off-8;
    if(e[1]!=3)return 0; /* EAPOL-Key */
    size_t body_len=wpa2_be16(e+2);
    if(body_len<95 || 4+body_len>elen)return 0;
    size_t msg_len=4+body_len;
    if(e[4]!=2)return 0; /* RSN descriptor */
    uint16_t ki=wpa2_be16(e+5);
    size_t kd_len=wpa2_be16(e+97);
    if(99+kd_len>msg_len)return 0;
    int pairwise=(ki&0x0008)!=0;
    int install=(ki&0x0040)!=0;
    int ack=(ki&0x0080)!=0;
    int has_mic=(ki&0x0100)!=0;
    int secure=(ki&0x0200)!=0;
    int enc_kd=(ki&0x1000)!=0;

    /* M1: Pairwise + Ack, no MIC, no Install */
    if(pairwise && ack && !has_mic && !install && (w->stage==WPA2_WAIT_M1 || w->stage==WPA2_WAIT_M3)){
        memcpy(w->replay,e+9,8);
        memcpy(w->anonce,e+17,32);
        uint8_t ptk[48];
        wpa2_derive_ptk(w->pmk,w->ap,w->local,w->anonce,w->snonce,ptk);
        memcpy(w->kck,ptk,16);
        memcpy(w->kek,ptk+16,16);
        memcpy(w->tk,ptk+32,16);
        memset(ptk,0,sizeof ptk);
        /* M2 Key Info: version 2 (HMAC-SHA1/AES) | Pairwise | MIC = 0x010a */
        *reply_len=wpa2_build_eapol(w,0x010a,w->snonce,w->rsn_ie,sizeof w->rsn_ie,reply,cap);
        if(!*reply_len)return 0;
        w->stage=WPA2_WAIT_M3;
        w->m1_count++;
        return 1;
    }

    /* Verify MIC for M3 and Group M1 */
    if(!has_mic || !ack)return 0;
    if(msg_len>1024)return 0;
    uint8_t tmp[1024], calc[20];
    memcpy(tmp,e,msg_len);
    memset(tmp+81,0,16);
    wpa2_hmac_sha1(w->kck,16,tmp,msg_len,calc);
    if(!wpa2_ct_eq(calc,e+81,16))return 0;

    /* M3: Pairwise + Ack + MIC + Secure */
    if(pairwise && secure && (w->stage==WPA2_WAIT_M3 || w->stage==WPA2_READY)){
        if(memcmp(w->anonce,e+17,32))return 0;
        memcpy(w->replay,e+9,8);
        if(enc_kd && kd_len>=24){
            uint8_t plain[512]; size_t plen=0;
            if(wpa2_aes_unwrap(w->kek,e+99,kd_len,plain,&plen))return 0;
            if(wpa2_extract_gtk(plain,plen,w->gtk,&w->gtk_id))w->have_gtk=1;
            memset(plain,0,sizeof plain);
        }
        /* M4 Key Info: version 2 | Pairwise | MIC | Secure = 0x030a */
        *reply_len=wpa2_build_eapol(w,0x030a,NULL,NULL,0,reply,cap);
        if(!*reply_len)return 0;
        if(w->stage!=WPA2_READY){
            w->tx_pn=1;
            w->rx_pn_ucast=0;
            w->rx_pn_bcast=0;
            w->stage=WPA2_READY;
        }
        w->m3_count++;
        return 2;
    }

    /* Group Key M1 (GTK rotation): !Pairwise + Ack + MIC + Secure + EncryptedKeyData */
    if(!pairwise && secure && enc_kd && w->stage==WPA2_READY && kd_len>=24){
        uint8_t plain[512]; size_t plen=0;
        if(wpa2_aes_unwrap(w->kek,e+99,kd_len,plain,&plen))return 0;
        if(!wpa2_extract_gtk(plain,plen,w->gtk,&w->gtk_id)){memset(plain,0,sizeof plain);return 0;}
        memset(plain,0,sizeof plain);
        w->have_gtk=1;
        w->rx_pn_bcast=0;
        memcpy(w->replay,e+9,8);
        /* Group M2 Key Info: version 2 | MIC | Secure = 0x0302 */
        *reply_len=wpa2_build_eapol(w,0x0302,NULL,NULL,0,reply,cap);
        if(!*reply_len)return 0;
        w->g1_count++;
        return 3;
    }
    return 0;
}
#endif

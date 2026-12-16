#include <assert.h>
#include <stdio.h>
#include "src/link.h"
#include "src/delivery.h"
#include "src/gateway_time.h"

static void check_gateway_time(void){
    uint8_t router[4]={192,168,1,1};
    uint8_t ip[32]={0x46,[3]=32,[9]=1,[24]=8,[28]=1,[31]=9};
    memcpy(ip+16,router,4);
    uint32_t key;
    assert(gateway_echo(ip,sizeof ip,router,1,&key) && key==0x01000009);
    struct gateway_probe probe={.key=key,.read_us=100,.fetched_us=350,.pid=19};
    assert(!gateway_status(&probe,20,0,400));
    assert(!gateway_status(&probe,19,0,99));
    assert(!gateway_status(&probe,19,0,31000000));
    assert(gateway_status(&probe,19,1u<<16,400));
    assert(!gateway_status(&probe,19,0,401));
    assert(probe.status_us==400 && probe.errors==1);
    uint64_t local,after;
    assert(!gateway_echo(ip,31,router,1,&key));
    ip[6]=0x20;
    assert(!gateway_echo(ip,sizeof ip,router,1,&key));
    ip[6]=ip[24]=0;
    assert(!gateway_echo(ip,sizeof ip,router,0,&key));
    memcpy(ip+12,router,4);
    assert(gateway_echo(ip,sizeof ip,router,0,&key));
    assert(!gateway_elapsed(&probe,key+64,500,&local,&after));
    assert(!gateway_elapsed(&probe,key,349,&local,&after));
    assert(!gateway_elapsed(&probe,key,31000000,&local,&after));
    assert(gateway_elapsed(&probe,key,1000350,&local,&after));
    assert(local==250 && after==1000000);
    assert(!gateway_elapsed(&probe,key,1000351,&local,&after));
    struct gateway_probe late={.pid=65,.reply_us=900};
    assert(!gateway_status(&late,65,0,899));
    assert(gateway_status(&late,65,0,950)==2);
    assert(!gateway_status(&late,65,0,960));
    puts("PASS gateway timing, fragments, collision, duplicate and clock checks");
}

static unsigned next_packet;
static ssize_t mock_write(int error,const void *data,size_t size){
    if(error){
        errno=error;
        return -1;
    }
    assert(size==LINK_MTU+4 && *(const uint8_t *)data==next_packet);
    next_packet++;
    return (ssize_t)size;
}

static void check_delivery(void){
    struct delivery_queue queue={0};
    uint8_t packet[LINK_MTU+4]={0};
    for(unsigned turn=0;turn<2;turn++){
        for(unsigned index=0;index<DELIVERY_CAPACITY;index++){
            packet[0]=(uint8_t)(turn*DELIVERY_CAPACITY+index);
            assert(delivery_push(&queue,packet,sizeof packet));
        }
        assert(!delivery_push(&queue,packet,sizeof packet));
        assert(!delivery_flush(&queue,EAGAIN,mock_write));
        assert(!delivery_flush(&queue,ENOBUFS,mock_write));
        assert(!delivery_flush(&queue,EINTR,mock_write));
        assert(delivery_flush(&queue,EIO,mock_write)==-1);
        assert(queue.count==DELIVERY_CAPACITY);
        assert(!delivery_flush(&queue,0,mock_write));
        assert(!queue.count && queue.delivered==next_packet);
    }
    assert(queue.blocked==6 && queue.dropped==2 && queue.peak==DELIVERY_CAPACITY);
    puts("PASS utun FIFO ordering, backpressure, overflow and recovery");
}

static void check_performance_bounds(void){
    assert(link_write_would_block(EAGAIN));
    assert(link_write_would_block(ENOBUFS));
    assert(link_write_would_block(EINTR));
    assert(!link_write_would_block(EIO));
    unsigned previous=0,total=0;
    for(unsigned idle=0;idle<LINK_TX_POLL_LIMIT;idle++){
        unsigned delay=link_tx_wait_us(idle);
        assert(delay && delay<=2000 && delay>=previous);
        previous=delay;
        total+=delay;
    }
    assert(total>=387000 && total<=390000);
    printf("MTK_PERF tx_spin_limit=%u tx_poll_limit=%u tx_wait_budget_us=%u\n",
           LINK_TX_SPIN_LIMIT,LINK_TX_POLL_LIMIT,total);
    puts("PASS direct-write fallback classification and bounded TX wait budget");
}

int main(void){
    check_gateway_time();
    check_delivery();
    check_performance_bounds();
    struct network list[2]={0};
    size_t count=0;
    uint8_t beacon[44]={0x80,[10]=2,[16]=2,[36]=0,3,'A',' ','B',3,1,6};
    assert(add_network(list,&count,2,beacon,sizeof beacon));
    assert(!add_network(list,&count,2,beacon,sizeof beacon));
    assert(!list[0].protected_network && list[0].channel==6);
    beacon[34]=0x10;
    assert(add_network(list,&count,2,beacon,sizeof beacon));
    assert(list[1].protected_network && count==2);
    beacon[38]='C';
    assert(!add_network(list,&count,2,beacon,sizeof beacon));
    count=0;
    assert(!add_network(list,&count,2,beacon,sizeof beacon-1));
    struct lease_clock timer={0};
    assert(lease_elapsed(&timer,0,0)==0);
    for(uint64_t sec=1;sec<=24;sec++)assert(lease_elapsed(&timer,sec,sec)==sec);
    assert(lease_elapsed(&timer,18446744099ULL,25)==25);
    assert(lease_elapsed(&timer,26,18446744099ULL)==26);
    assert(lease_elapsed(&timer,20,27)==26);
    assert(lease_elapsed(&timer,21,28)==27);
    assert(lease_elapsed(&timer,UINT64_MAX,UINT64_MAX)==27);
    assert(lease_elapsed(&timer,1161495,1161495)==27 && timer.pending==1161495 && !timer.jumps);
    assert(lease_elapsed(&timer,22,29)==28 && !timer.pending && !timer.jumps);
    assert(lease_elapsed(&timer,UINT64_MAX,1161495)==28);
    /* Persistent dual-clock jump (132 -> 194985 from real 0.2.16 log) must rebase, not expire. */
    struct lease_clock jumped={0};
    for(uint64_t sec=0;sec<=132;sec++)assert(lease_elapsed(&jumped,sec,sec)==sec);
    assert(lease_elapsed(&jumped,194985,194985)==132 && jumped.pending==194985 && !jumped.jumps);
    assert(lease_elapsed(&jumped,194985,194985)==132 && !jumped.pending && jumped.jumps==1);
    assert(lease_elapsed(&jumped,194986,194986)==133 && jumped.jumps==1);
    assert(lease_elapsed(&jumped,500000,500000)==133 && jumped.pending==500000);
    assert(lease_elapsed(&jumped,500001,500001)==133 && !jumped.pending && jumped.jumps==2);
    assert(lease_elapsed(&jumped,500002,500002)==134);
    /* Real 48-hour expiry still triggers via normal incremental ticks. */
    struct lease_clock real_expiry={0};
    assert(lease_elapsed(&real_expiry,0,0)==0);
    for(uint64_t sec=5;sec<=172800;sec+=5)assert(lease_elapsed(&real_expiry,sec,sec)==sec);
    assert(interval_passed(real_expiry.elapsed,0,172800) && !real_expiry.jumps);
    puts("PASS transient/persistent clock jump rebase, rollback and real 48h expiry");
    struct idle_keepalive ka={0};
    for(uint64_t sec=0;sec<KEEPALIVE_IDLE;sec++)assert(!keepalive_due(&ka,sec));
    assert(keepalive_due(&ka,KEEPALIVE_IDLE) && ka.sent==1);
    assert(!keepalive_due(&ka,KEEPALIVE_IDLE+1));
    assert(!keepalive_due(&ka,KEEPALIVE_IDLE*2-1));
    assert(keepalive_due(&ka,KEEPALIVE_IDLE*2) && ka.sent==2);
    keepalive_activity(&ka,KEEPALIVE_IDLE*2+10);
    assert(!keepalive_due(&ka,KEEPALIVE_IDLE*3));
    assert(keepalive_due(&ka,KEEPALIVE_IDLE*3+10) && ka.sent==3);
    puts("PASS idle keepalive cadence and activity reset");
    assert(!interval_passed(999,1000,172800));
    assert(!interval_passed(1020,1000,172800));
    assert(!interval_passed(173799,1000,172800));
    assert(interval_passed(173800,1000,172800));
    struct transaction tx={
        .stage=CONFIRMED,.seconds=300,.local={2,1,2,3,4,5},.ap={2,6,7,8,9,10},
        .address={192,168,10,8},.mask={255,255,255,0},.router={192,168,10,1}
    };
    struct link_state state={0};
    const uint8_t peer[]={2,10,11,12,13,14};
    uint8_t frame[LINK_HEADER+LINK_MTU+2]={0},out[LINK_MTU];
    size_t length=0;
    assert(lease_ready(&tx));
    tx.mask[3]=3;
    assert(!lease_ready(&tx));
    tx.mask[3]=0;
    tx.router[2]=11;
    assert(!lease_ready(&tx));
    tx.router[2]=10;
    link_arp(frame,&tx,NULL,tx.router);
    assert(!memcmp(frame+4,tx.ap,6) && !memcmp(frame+16,broadcast,6));
    assert(net16(frame+30)==0x806 && net16(frame+38)==1);
    frame[1]=2;
    memcpy(frame+4,tx.local,6);
    memcpy(frame+10,tx.ap,6);
    memcpy(frame+16,peer,6);
    memcpy(frame+40,peer,6);
    memcpy(frame+46,tx.router,4);
    memcpy(frame+56,tx.address,4);
    assert(link_receive(&state,&tx,frame,60,out,&length)==LINK_REPLY);
    assert(length==60 && net16(out+38)==2 && !memcmp(out+50,peer,6));
    put16(frame+38,2);
    memcpy(frame+50,tx.local,6);
    for(size_t size=0;size<60;size++)
        assert(link_receive(&state,&tx,frame,size,out,&length)==LINK_IGNORE);
    assert(!state.resolved);
    frame[10]^=1;
    link_receive(&state,&tx,frame,60,out,&length);
    assert(!state.resolved);
    frame[10]^=1;
    assert(link_receive(&state,&tx,frame,60,out,&length)==LINK_GATEWAY);
    assert(state.resolved && !memcmp(state.gateway,peer,6));
    put16(frame+30,0x800);
    uint8_t *ip=frame+32;
    memset(ip,0,LINK_MTU);
    ip[0]=0x45;
    put16(ip+2,LINK_MTU);
    memcpy(ip+16,tx.address,4);
    put16(ip+10,fold16(sum16(ip,20)));
    assert(link_receive(&state,&tx,frame,1532,out,&length)==LINK_INPUT);
    assert(length==LINK_MTU && !memcmp(ip,out,length));
    frame[1]|=8;
    assert(link_receive(&state,&tx,frame,1532,out,&length)==LINK_IGNORE);
    assert(state.duplicates==1);
    frame[1]=2;
    assert(link_receive(&state,&tx,frame,1532,out,&length)==LINK_INPUT);
    assert(link_receive(&state,&tx,frame,1531,out,&length)==LINK_IGNORE);
    memmove(frame+26,frame+24,LINK_MTU+8);
    frame[0]=0x88;
    frame[24]=0;
    assert(link_receive(&state,&tx,frame,sizeof frame,out,&length)==LINK_INPUT);
    frame[44]^=1;
    assert(link_receive(&state,&tx,frame,sizeof frame,out,&length)==LINK_IGNORE);
    frame[0]=0xc0;
    memcpy(frame+16,tx.ap,6);
    assert(link_receive(&state,&tx,frame,26,out,&length)==LINK_IGNORE);
    frame[1]=0;
    assert(link_receive(&state,&tx,frame,25,out,&length)==LINK_IGNORE);
    frame[16]^=2;
    assert(link_receive(&state,&tx,frame,26,out,&length)==LINK_IGNORE);
    frame[16]^=2;
    assert(link_receive(&state,&tx,frame,26,out,&length)==LINK_DOWN);
    frame[0]=0xa0;
    assert(link_receive(&state,&tx,frame,26,out,&length)==LINK_DOWN);
    puts("PASS gateway ARP, IPv4, QoS, truncation, checksum and disconnect");
}

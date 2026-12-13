#ifndef MTK_DHCP_CASES_H
#define MTK_DHCP_CASES_H
#include <stdio.h>
#define DHCP_CHECK(x) do{if(!(x)){fprintf(stderr,"DHCP 故障注入测试失败，行号 %d\n",__LINE__);return 1;}}while(0)
#ifdef MTK_DHCP_CONSUME_TEST
static size_t dhcp_consume_record(uint8_t *record,unsigned kind,const uint8_t *frame,size_t length){
    size_t total=24+length;
    uint32_t word=(uint32_t)total|((uint32_t)kind<<27);
    memset(record,0,total);
    record[0]=(uint8_t)word;record[1]=(uint8_t)(word>>8);
    record[2]=(uint8_t)(word>>16);record[3]=(uint8_t)(word>>24);
    memcpy(record+24,frame,length);
    return total;
}
static int dhcp_consume_case(unsigned kind,const uint8_t *frame,size_t length,int active){
    uint8_t record[128];
    disconnected=0;lease_active=active;
    consume(record,dhcp_consume_record(record,kind,frame,length),NULL);
    return disconnected;
}
int main(void){
    static const uint8_t local[6]={2,7,8,9,10,11},ap[6]={0,1,2,3,4,5};
    uint8_t frame[32]={0};
    memcpy(MYMAC,local,6);selected.valid=1;memcpy(selected.addr,ap,6);
    frame[0]=0xc0;memcpy(frame+4,local,6);memcpy(frame+10,ap,6);memcpy(frame+16,ap,6);
    frame[24]=7;frame[25]=0;
    DHCP_CHECK(dhcp_consume_case(8,frame,26,1));
    DHCP_CHECK(!dhcp_consume_case(8,frame,25,1));
    frame[0]=0xc1;DHCP_CHECK(!dhcp_consume_case(8,frame,26,1));
    frame[0]=0xc0;frame[1]=1;DHCP_CHECK(!dhcp_consume_case(8,frame,26,1));
    frame[1]=2;DHCP_CHECK(!dhcp_consume_case(8,frame,26,1));
    frame[1]=0;frame[10]=9;DHCP_CHECK(!dhcp_consume_case(8,frame,26,1));
    frame[10]=ap[0];frame[0]=0xa0;DHCP_CHECK(dhcp_consume_case(2,frame,26,1));
    DHCP_CHECK(!dhcp_consume_case(8,frame,26,0));
    puts("DHCP 通信窗口内的管理帧断开检测、长度和帧头边界测试通过");
    return 0;
}
#else
enum dhcp_mock_mode {
    DHCP_MOCK_RECOVER_DISCOVER, DHCP_MOCK_RECOVER_REQUEST, DHCP_MOCK_CAP,
    DHCP_MOCK_STALE, DHCP_MOCK_REFUSED, DHCP_MOCK_CANCEL_WAIT,
    DHCP_MOCK_CANCEL_BOUNDARY, DHCP_MOCK_WAIT_IO, DHCP_MOCK_SEND_IO,
    DHCP_MOCK_LINK_DOWN, DHCP_MOCK_ACK_THEN_DOWN, DHCP_MOCK_JOIN,
    DHCP_MOCK_LATE, DHCP_MOCK_ZERO_BUDGET
};
struct dhcp_mock {
    enum dhcp_mock_mode mode;
    enum lease_wait_status guard_result;
    unsigned transactions,sends,waits,elapsed,events;
    unsigned offer_attempt,last_limit;
    int restart_clean,stale_offer_checked,stale_ack_checked;
    struct transaction stale;
    enum lease_event seen[64];
};
static enum lease_wait_status dhcp_mock_guard(void *context){
    return ((struct dhcp_mock *)context)->guard_result;
}
static int dhcp_transaction_payload_clear(const struct transaction *t){
    static const uint8_t zero[32]={0};
    return !memcmp(t->address,zero,4) && !memcmp(t->server,zero,4) &&
           !memcmp(t->mask,zero,4) && !memcmp(t->router,zero,4) &&
           !memcmp(t->dns,zero,4) && !memcmp(t->xid,zero,4) && !t->seconds && !t->stage;
}
static void dhcp_mock_prepare(struct transaction *t,unsigned transaction,void *context){
    struct dhcp_mock *mock=context;
    if(transaction)mock->restart_clean=dhcp_transaction_payload_clear(t);
    t->stage=DISCOVERING;
    t->xid[0]=0x40;t->xid[1]=0;t->xid[2]=0;t->xid[3]=(uint8_t)(transaction+1);
    memcpy(t->local,(uint8_t[]){2,7,8,9,10,11},6);
    memcpy(t->ap,(uint8_t[]){0,1,2,3,4,5},6);
    mock->transactions++;
}
static enum lease_send_status dhcp_mock_send(struct transaction *t,enum stage waiting,
                                             unsigned attempt,void *context){
    struct dhcp_mock *mock=context;
    uint8_t packet[360];
    if(make_packet(t,packet,sizeof packet)!=360 ||
       net16(packet+70)!=(t->prefer_unicast?0:0x8000) ||
       udp_check(packet+32,packet+52,308) || memcmp(packet+16,broadcast,6) ||
       net32(packet+48)!=UINT32_MAX || t->prefer_unicast)return LEASE_SEND_IO_ERROR;
    if(mock->mode==DHCP_MOCK_SEND_IO)return LEASE_SEND_IO_ERROR;
    if(mock->mode==DHCP_MOCK_STALE && mock->transactions==1 && waiting==REQUESTING && attempt==1)
        mock->stale=*t;
    mock->sends++;
    return LEASE_SEND_OK;
}
static struct lease_wait_result dhcp_mock_wait(struct transaction *t,enum stage waiting,
                                               unsigned attempt,unsigned limit,void *context){
    struct dhcp_mock *mock=context;
    unsigned transaction=mock->transactions-1;
    (void)attempt;
    mock->waits++;
    if(mock->mode==DHCP_MOCK_CANCEL_WAIT){
        mock->elapsed+=17;
        return(struct lease_wait_result){LEASE_WAIT_CANCELLED,17};
    }
    if(mock->mode==DHCP_MOCK_WAIT_IO){
        mock->elapsed+=5;
        return(struct lease_wait_result){LEASE_WAIT_IO_ERROR,5};
    }
    if(mock->mode==DHCP_MOCK_LINK_DOWN){
        mock->elapsed+=5;
        return(struct lease_wait_result){LEASE_WAIT_LINK_DOWN,5};
    }
    if(mock->mode==DHCP_MOCK_ACK_THEN_DOWN){
        if(waiting==DISCOVERING){
            t->stage=OFFERED;
            mock->elapsed+=1;
            return(struct lease_wait_result){LEASE_WAIT_READY,1};
        }
        t->stage=CONFIRMED;
        mock->elapsed+=5;
        return(struct lease_wait_result){LEASE_WAIT_LINK_DOWN,5};
    }
    if(mock->mode==DHCP_MOCK_REFUSED){
        if(waiting==DISCOVERING){
            t->stage=OFFERED;
        }else{
            t->stage=REFUSED;
        }
        mock->elapsed+=1;
        return(struct lease_wait_result){LEASE_WAIT_READY,1};
    }
    if(mock->mode==DHCP_MOCK_RECOVER_DISCOVER){
        if(transaction){
            if(waiting==DISCOVERING){
                t->stage=OFFERED;
            }else{
                t->stage=CONFIRMED;t->seconds=3600;
            }
            mock->elapsed+=1;
            return(struct lease_wait_result){LEASE_WAIT_READY,1};
        }
    }
    if(mock->mode==DHCP_MOCK_RECOVER_REQUEST){
        if(!transaction && waiting==DISCOVERING){
            t->stage=OFFERED;
            mock->elapsed+=1;
            return(struct lease_wait_result){LEASE_WAIT_READY,1};
        }
        if(transaction){
            if(waiting==DISCOVERING)t->stage=OFFERED;
            else t->stage=CONFIRMED;
            mock->elapsed+=1;
            return(struct lease_wait_result){LEASE_WAIT_READY,1};
        }
    }
    if(mock->mode==DHCP_MOCK_LATE){
        mock->last_limit=limit;
        if(!transaction && waiting==DISCOVERING && attempt==mock->offer_attempt){
            uint8_t packet[360];
            response(packet,t,2);accept_reply(t,packet,sizeof packet);
            mock->elapsed+=125;
            return(struct lease_wait_result){LEASE_WAIT_READY,125};
        }
    }
    if(mock->mode==DHCP_MOCK_STALE && (transaction || waiting==DISCOVERING)){
        uint8_t packet[360];
        unsigned kind=waiting==DISCOVERING?2:5;
        if(transaction){
            response(packet,&mock->stale,kind);
            accept_reply(t,packet,sizeof packet);
            int isolated=t->stage==waiting && t->rx_candidates==1 && !t->rx_matched;
            if(kind==2)mock->stale_offer_checked=isolated;
            else mock->stale_ack_checked=isolated;
        }
        response(packet,t,kind);accept_reply(t,packet,sizeof packet);
        mock->elapsed+=1;
        return(struct lease_wait_result){LEASE_WAIT_READY,1};
    }
    if(mock->mode==DHCP_MOCK_CANCEL_BOUNDARY && transaction==0 && attempt==3)
        mock->guard_result=LEASE_WAIT_CANCELLED;
    mock->elapsed+=limit;
    return(struct lease_wait_result){LEASE_WAIT_TIMEOUT,limit};
}
static void dhcp_mock_event(enum lease_event event,const struct transaction *t,
                            unsigned transaction,unsigned attempt,int result,void *context){
    struct dhcp_mock *mock=context;
    (void)t;(void)transaction;(void)attempt;(void)result;
    if(mock->events<sizeof mock->seen/sizeof mock->seen[0])mock->seen[mock->events++]=event;
}
static unsigned dhcp_event_count(const struct dhcp_mock *mock,enum lease_event event){
    unsigned count=0;
    for(unsigned i=0;i<mock->events;i++)count+=mock->seen[i]==event;
    return count;
}
static int dhcp_mock_run(struct dhcp_mock *mock,int recover,unsigned budget){
    struct transaction t={0};
    const struct lease_run_ops ops={
        .guard=dhcp_mock_guard,.prepare=dhcp_mock_prepare,.send=dhcp_mock_send,
        .wait=dhcp_mock_wait,.event=dhcp_mock_event,.context=mock
    };
    return lease_run_controller(&t,&ops,recover,budget);
}
static int dhcp_fault_cases(void){
    struct dhcp_mock m={0};
    int result;
    m.mode=DHCP_MOCK_RECOVER_DISCOVER;result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==0 && m.transactions==2 && m.restart_clean && m.sends==5);
    DHCP_CHECK(dhcp_event_count(&m,LEASE_EVENT_RESTART)==1 &&
               dhcp_event_count(&m,LEASE_EVENT_CONFIRMED)==1);

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_RECOVER_REQUEST;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==0 && m.transactions==2 && m.sends==6 && m.elapsed==9003);

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_CAP;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==18 && m.transactions==2 && m.sends==6 && m.elapsed==18000);
    DHCP_CHECK(dhcp_event_count(&m,LEASE_EVENT_RESTART)==1 &&
               dhcp_event_count(&m,LEASE_EVENT_LIMIT)==1);

    /* 两种迟到的 OFFER；125ms 为模拟值，第二事务只能使用剩余预算。 */
    for(unsigned offer=2;offer<=3;offer++){
        memset(&m,0,sizeof m);m.mode=DHCP_MOCK_LATE;m.offer_attempt=offer;
        result=dhcp_mock_run(&m,1,lease_total_wait_ms);
        DHCP_CHECK(result==18 && m.transactions==2 && m.elapsed==18000 && m.sends==7);
        DHCP_CHECK(m.last_limit==2875 && dhcp_event_count(&m,LEASE_EVENT_LIMIT)==1);
    }

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_STALE;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==0 && m.transactions==2 && m.stale_offer_checked && m.stale_ack_checked);

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_REFUSED;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==20 && m.transactions==1 && !dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_CANCEL_WAIT;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==34 && m.transactions==1 && m.sends==1 && m.elapsed==17);

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_CANCEL_BOUNDARY;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==34 && m.transactions==1 && m.sends==3 && !dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_WAIT_IO;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==21 && m.transactions==1 && !dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_SEND_IO;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==21 && m.transactions==1 && m.sends==0 && !dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_LINK_DOWN;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==27 && m.transactions==1 && !dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_ACK_THEN_DOWN;
    result=dhcp_mock_run(&m,1,lease_total_wait_ms);
    DHCP_CHECK(result==27 && m.transactions==1 && !dhcp_event_count(&m,LEASE_EVENT_CONFIRMED) &&
               !dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_JOIN;
    result=dhcp_mock_run(&m,0,lease_total_wait_ms);
    DHCP_CHECK(result==18 && m.transactions==1 && m.sends==3 && m.elapsed==9000);
    DHCP_CHECK(!dhcp_event_count(&m,LEASE_EVENT_RESTART));

    memset(&m,0,sizeof m);m.mode=DHCP_MOCK_ZERO_BUDGET;
    result=dhcp_mock_run(&m,1,0);
    DHCP_CHECK(result==18 && m.transactions==1 && m.sends==0 && m.waits==0);
    DHCP_CHECK(dhcp_event_count(&m,LEASE_EVENT_LIMIT)==1);
    puts("DHCP 超时恢复、一次重启、总预算、旧包隔离、取消和故障分类测试通过");
    return 0;
}
#endif
#endif

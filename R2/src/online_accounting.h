#ifndef ONLINE_ACCOUNTING_H
#define ONLINE_ACCOUNTING_H

#include <stddef.h>
#include <sys/types.h>

struct online_accounting {
    unsigned long long tx_bytes;
    unsigned long long rx_bytes;
    unsigned long long delivered_bytes;
};

static void online_account_nic_tx(struct online_accounting *stats,int result,size_t bytes){
    if(!result)stats->tx_bytes+=bytes;
}

static void online_account_nic_rx(struct online_accounting *stats,size_t bytes){
    stats->rx_bytes+=bytes;
}

static void online_account_utun_write(struct online_accounting *stats,ssize_t written,size_t requested){
    if(written>=0 && (size_t)written==requested && requested>=4)
        stats->delivered_bytes+=requested-4;
}

#endif

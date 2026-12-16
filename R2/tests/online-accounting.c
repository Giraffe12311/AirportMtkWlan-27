#include <assert.h>
#include <stdio.h>
#include "src/online_accounting.h"

int main(void){
    struct online_accounting stats={0};

    online_account_nic_rx(&stats,1400);
    assert(stats.rx_bytes==1400 && stats.tx_bytes==0 && stats.delivered_bytes==0);

    online_account_nic_tx(&stats,-1,1400);
    online_account_nic_tx(&stats,1,1400);
    assert(stats.tx_bytes==0 && stats.rx_bytes==1400 && stats.delivered_bytes==0);

    online_account_nic_tx(&stats,0,1400);
    assert(stats.tx_bytes==1400 && stats.rx_bytes==1400 && stats.delivered_bytes==0);

    online_account_utun_write(&stats,-1,1044);
    online_account_utun_write(&stats,1043,1044);
    assert(stats.delivered_bytes==0);

    online_account_utun_write(&stats,1044,1044);
    assert(stats.delivered_bytes==1040);

    online_account_nic_tx(&stats,0,60);
    assert(stats.tx_bytes==1460 && stats.rx_bytes==1400 && stats.delivered_bytes==1040);
    puts("PASS NIC TX/RX and full utun delivery bytes stay directional and reject failures");
    return 0;
}

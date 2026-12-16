#ifndef MTK_DELIVERY_H
#define MTK_DELIVERY_H
#include <errno.h>
#include <unistd.h>
#include "link.h"

enum { DELIVERY_CAPACITY=64 };
struct delivery_queue {
    uint8_t packets[DELIVERY_CAPACITY][LINK_MTU+4];
    size_t lengths[DELIVERY_CAPACITY];
    unsigned head, count, peak;
    unsigned long long delivered, blocked, dropped;
};

static int delivery_flush(struct delivery_queue *queue,int fd,
                          ssize_t (*send_packet)(int,const void *,size_t)){
    while(queue->count){
        unsigned index=queue->head;
        size_t size=queue->lengths[index];
        ssize_t sent=send_packet(fd,queue->packets[index],size);
        if(sent<0 && (errno==EAGAIN || errno==ENOBUFS || errno==EINTR)){
            queue->blocked++;
            return 0;
        }
        if(sent!=(ssize_t)size)return -1;
        queue->delivered++;
        queue->head=(index+1)%DELIVERY_CAPACITY;
        queue->count--;
    }
    return 0;
}

static int delivery_push(struct delivery_queue *queue,const uint8_t *packet,size_t size){
    if(size<4 || size>LINK_MTU+4 || queue->count==DELIVERY_CAPACITY){
        queue->dropped++;
        return 0;
    }
    unsigned index=(queue->head+queue->count)%DELIVERY_CAPACITY;
    memcpy(queue->packets[index],packet,size);
    queue->lengths[index]=size;
    queue->count++;
    if(queue->count>queue->peak)queue->peak=queue->count;
    return 1;
}
#endif

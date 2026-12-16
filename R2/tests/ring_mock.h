#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
#include "src/mtk_review.h"
#include "src/wpa2.h"

static void online_receive(const uint8_t *frame,size_t size){(void)frame;(void)size;}
static unsigned last_status_pid;
static void online_status(const uint8_t *record){last_status_pid=le32r(record+12)>>24;}

#define MOCK_HANDLES 32
#define MOCK_BLOCK_SIZE 0x20000u
static io_connect_t C=1;
static uint8_t mock_arena[MOCK_HANDLES][MOCK_BLOCK_SIZE];
static uint64_t mock_phys[MOCK_HANDLES],mock_map_size[MOCK_HANDLES];
static int mock_map_fail_ticket=-1,mock_unmap_fail_handle=-1,mock_free_fail_handle=-1;
static int mock_alloc_fail_ticket=-1;
static unsigned mock_next_handle,mock_alloc_calls,mock_map_calls,mock_free_calls,mock_unmap_calls;

static kern_return_t mock_scalar_call(io_connect_t connect,uint32_t selector,const uint64_t*input,
                                      uint32_t input_count,uint64_t*output,uint32_t*output_count){
  (void)connect;
  if(selector==4){
    unsigned ticket=mock_alloc_calls++;
    if(mock_alloc_fail_ticket>=0 && (int)ticket>=mock_alloc_fail_ticket)return 0xe00002bd;
    if(mock_next_handle>=MOCK_HANDLES)return 0xe00002bd;
    if(!input_count || input[0]>MOCK_BLOCK_SIZE)return 0xe00002c1;
    unsigned handle=mock_next_handle++;
    if(output && output_count && *output_count>=3){
      output[0]=handle;output[1]=mock_phys[handle];output[2]=(uint64_t)mock_map_size[handle];
    }
    return 0;
  }
  if(selector==5){
    mock_free_calls++;
    if((int)input[0]==mock_free_fail_handle)return 0xe00002c9;
    return 0;
  }
  return 0xe00002bc;
}

static kern_return_t mock_map_memory(io_connect_t connect,uint32_t type,task_port_t task,
                                     mach_vm_address_t*address,mach_vm_size_t*size,IOOptionBits options){
  (void)connect;(void)task;(void)options;
  unsigned handle=type-0x1000;
  if((int)handle==mock_map_fail_ticket)return 0xe00002bd;
  if(!address || !size || handle>=MOCK_HANDLES)return 0xe00002c1;
  *address=(mach_vm_address_t)mock_arena[handle];
  *size=mock_map_size[handle]?mock_map_size[handle]:MOCK_BLOCK_SIZE;
  mock_map_calls++;
  return 0;
}

static kern_return_t mock_unmap_memory(io_connect_t connect,uint32_t type,task_port_t task,
                                       mach_vm_address_t address){
  (void)connect;(void)task;(void)address;
  mock_unmap_calls++;
  if((int)(type-0x1000)==mock_unmap_fail_handle)return 0xe00002c9;
  return 0;
}

#undef IOConnectCallScalarMethod
#undef IOConnectMapMemory64
#undef IOConnectUnmapMemory64
#define IOConnectCallScalarMethod mock_scalar_call
#define IOConnectMapMemory64 mock_map_memory
#define IOConnectUnmapMemory64 mock_unmap_memory
#undef mach_task_self
#define mach_task_self() 0

static uint32_t mem[4096];
static int complete_after_rx;
static unsigned rr(unsigned index){return mem[index&4095];}
static void wr(unsigned index,unsigned value){
  mem[index&4095]=value;
  if(complete_after_rx && index==0xd4308u)mem[0xd450c&4095]=1;
  if(complete_after_rx && index==0xd4508u)mem[0xd430c&4095]=mem[0xd4308&4095];
}

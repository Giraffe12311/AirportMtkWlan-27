#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "src/analysis/a2x-src/mtk_review.h"
static volatile uint32_t DRX[32],DRX2[2048],DDATA[1024];
static uint8_t BIG[0xc0000],WAV[0x100000],DATAV[0x80000];
static uint64_t BIGP,PWA,DATAP;static int g_wa_n=512;static char g_target[33];
#define RXR 0xd4500
#define RXOFF 0x79000
static uint32_t mem[256];static unsigned rr(unsigned i){return mem[i&255];} static void wr(unsigned i,unsigned v){mem[i&255]=v;}

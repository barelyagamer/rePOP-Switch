#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include "../../src/kernel/nv2a_texture_upload.h"
static uint32_t E(uint32_t v,uint32_t b){return v*255u/((1u<<b)-1u);}
static uint32_t twin(uint32_t f){switch(f){case 0:return 0x13;case 2:return 0x10;case 3:return 0x1C;case 4:return 0x1D;case 5:return 0x11;case 6:return 0x12;case 7:return 0x1E;case 0x19:return 0x1F;default:return f;}}
/* copy of sample_tex's texel switch */
static uint32_t ref(const uint8_t *base,uint32_t fmt,uint32_t u,uint32_t v,uint32_t w,uint32_t h,uint32_t pitch){
  const uint8_t *p; uint32_t t;
  if(d3d8_format_dxt_block_bytes(fmt)){uint32_t a;d3d8_dxt_decode_texel(base,fmt,u,v,w,&a);return a;}
  if(d3d8_format_is_swizzled(fmt)){fmt=twin(fmt);p=base;u=swizzle_offset(u,v,w,h);} else p=base+(size_t)v*pitch;
  switch(fmt){
  case 0x12:return ((const uint32_t*)p)[u];
  case 0x1E:return ((const uint32_t*)p)[u]|0xFF000000u;
  case 0x3F:t=((const uint32_t*)p)[u];return (t&0xFF00FF00u)|((t&0xFF)<<16)|((t>>16)&0xFF);
  case 0x40:t=((const uint32_t*)p)[u];return ((t&0xFFu)<<24)|(((t>>8)&0xFFu)<<16)|(((t>>16)&0xFFu)<<8)|((t>>24)&0xFFu);
  case 0x41:t=((const uint32_t*)p)[u];return ((t&0xFFu)<<24)|(t>>8);
  case 0x10:t=((const uint16_t*)p)[u];return ((t&0x8000u)?0xFF000000u:0u)|(E((t>>10)&0x1F,5)<<16)|(E((t>>5)&0x1F,5)<<8)|E(t&0x1F,5);
  case 0x1C:t=((const uint16_t*)p)[u];return 0xFF000000u|(E((t>>10)&0x1F,5)<<16)|(E((t>>5)&0x1F,5)<<8)|E(t&0x1F,5);
  case 0x11:t=((const uint16_t*)p)[u];return 0xFF000000u|(E((t>>11)&0x1F,5)<<16)|(E((t>>5)&0x3F,6)<<8)|E(t&0x1F,5);
  case 0x1D:t=((const uint16_t*)p)[u];return (E((t>>12)&15,4)<<24)|(E((t>>8)&15,4)<<16)|(E((t>>4)&15,4)<<8)|E(t&15,4);
  case 0x13:t=p[u];return 0xFF000000u|(t<<16)|(t<<8)|t;
  case 0x1F:return ((uint32_t)p[u]<<24)|0x00FFFFFFu;
  }
  return 0xDEAD;
}
int main(void){
  uint32_t fm[]={0x0C,0x0E,0x0F,0x00,0x02,0x03,0x04,0x05,0x06,0x07,0x19,0x10,0x11,0x12,0x13,0x1C,0x1D,0x1E,0x1F,0x3F,0x40,0x41};
  uint32_t sh[][2]={{1,1},{2,2},{4,4},{8,2},{3,5},{6,10},{64,32},{32,256},{256,256},{512,512},{100,60}};
  uint8_t *src=malloc(4<<20); uint32_t *dst=malloc(4<<20); uint32_t seed=1,i,fi,si,x,y,bad=0;
  for(int pass=0;pass<4;pass++){
    for(i=0;i<(4u<<20);i++){seed=seed*1664525u+1013904223u;src[i]=(uint8_t)(seed>>24);}
    if(pass==1) for(i=0;i<(4u<<20);i+=8){uint8_t a=src[i],b=src[i+2];src[i]=b;src[i+2]=a;} /* flip endpoint order */
    for(fi=0;fi<sizeof fm/4;fi++)for(si=0;si<sizeof sh/8;si++){
      uint32_t w=sh[si][0],h=sh[si][1],f=fm[fi],pitch=w*4+(pass*12);
      if(!resot_decode_fast(dst,src,w,h,pitch,f)){printf("refused fmt %X\n",f);return 1;}
      for(y=0;y<h;y++)for(x=0;x<w;x++){uint32_t e=ref(src,f,x,y,w,h,pitch);
        if(dst[y*w+x]!=e){if(bad++<10)printf("fmt %X %ux%u at %u,%u got %08X want %08X\n",f,w,h,x,y,dst[y*w+x],e);}}
    }
  }
  /* timing */
  clock_t c=clock(); for(i=0;i<20;i++) resot_decode_fast(dst,src,256,256,0,0x0C);
  double fast=(double)(clock()-c)/CLOCKS_PER_SEC/20*1000;
  c=clock(); for(i=0;i<5;i++) for(y=0;y<256;y++)for(x=0;x<256;x++){uint32_t a;d3d8_dxt_decode_texel(src,0x0C,x,y,256,&a);dst[y*256+x]=a;}
  printf("mismatches %u; 256x256 DXT1 bulk %.3f ms vs per-texel %.3f ms\n",bad,fast,(double)(clock()-c)/CLOCKS_PER_SEC/5*1000);
  return bad!=0;
}

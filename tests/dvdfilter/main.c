/* Copyright (C) 2026 The parallel-ps2 team. SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "CDVD/cdvd_reader.h"

retro_log_printf_t log_cb;
cdvd_reader_t* cdvd_cso_new(void) { return NULL; }
cdvd_reader_t* cdvd_chd_new(void) { return NULL; }
cdvd_reader_t* cdvd_gz_new(const char* index, const char* data)
{ (void)index; (void)data; return NULL; }

static unsigned allocations, tracking;
#ifdef TRACK_ALLOCS
void* __real_malloc(size_t size);
void* __real_calloc(size_t count, size_t size);
void* __real_realloc(void* pointer, size_t size);
void* __wrap_malloc(size_t size)
{ if (tracking) allocations++; return __real_malloc(size); }
void* __wrap_calloc(size_t count, size_t size)
{ if (tracking) allocations++; return __real_calloc(count, size); }
void* __wrap_realloc(void* pointer, size_t size)
{ if (tracking) allocations++; return __real_realloc(pointer, size); }
#endif
typedef struct Filter
{
 u64 offset;
 size_t bytes;
 unsigned calls, disposals;
 bool fail;
} Filter;
static bool transform(void* opaque, u64 offset, void* data, size_t bytes)
{
 Filter* f=(Filter*)opaque;
 u8* p=(u8*)data;
 size_t i;
 f->offset=offset; f->bytes=bytes; f->calls++;
 if (f->fail) return false;
 for(i=0;i<bytes;i++)p[i]^=0x5a;
 return true;
}
static void dispose(void* opaque) { ((Filter*)opaque)->disposals++; }
static u8 input[2048], output[2048];
static void quiet_log(enum retro_log_level level,const char* format,...)
{ (void)level; (void)format; }
int main(int argc,char** argv)
{
 char path[1024];
 FILE* file;
 cdvd_reader_t* r;
 cdvd_reader_t fake;
 const cdvd_reader_ops_t* raw_ops;
 Filter f;
 unsigned sector,i,calls;
 assert(argc==2);
 log_cb=quiet_log;
 snprintf(path,sizeof(path),"%s/movie.iso",argv[1]);
 file=fopen(path,"wb"); assert(file);
 for(sector=0;sector<1025;sector++)
 {
  for(i=0;i<sizeof(input);i++)input[i]=(u8)(sector*7+i*13);
  assert(fwrite(input,1,sizeof(input),file)==sizeof(input));
 }
 assert(!fclose(file));
 memset(&f,0,sizeof(f)); memset(&fake,0,sizeof(fake));
 assert(!cdvd_flat_set_transform(&fake,transform,&f,dispose));
 r=cdvd_reader_open(path,NULL,NULL); assert(r);
 raw_ops=r->ops;
 assert(cdvd_reader_read(r,output,70,1)==2048);
 for(i=0;i<sizeof(output);i++)assert(output[i]==(u8)(70*7+i*13));
 assert(!f.calls && !f.disposals && r->ops==raw_ops);
 assert(!cdvd_flat_set_transform(r,NULL,&f,dispose) && !f.disposals);
 assert(cdvd_flat_set_transform(r,transform,&f,dispose));
 assert(r->ops!=raw_ops && r->ops->read_chunk!=raw_ops->read_chunk);
 assert(!r->direct && !r->direct_size && !r->direct_file);
 assert(!cdvd_flat_set_transform(r,transform,&f,dispose));
 allocations=0; tracking=1;
 assert(cdvd_reader_read(r,output,70,1)==2048);
 assert(f.calls==1 && f.offset==128*1024 && f.bytes==128*1024);
 for(i=0;i<sizeof(output);i++)assert(output[i]==((u8)(70*7+i*13)^0x5a));
 assert(cdvd_reader_read(r,output,71,1)==2048 && f.calls==1);
 for(i=0;i<sizeof(output);i++)assert(output[i]==((u8)(71*7+i*13)^0x5a));
 f.fail=true; calls=f.calls;
 memset(output,0xa5,sizeof(output));
 assert(cdvd_reader_read(r,output,1023,1)<0 && f.calls>calls);
 for(i=0;i<sizeof(output);i++)assert(output[i]==0xa5);
 for(i=0;i<CDVD_CACHE_SLOTS;i++)assert(!r->cache[i].size || r->cache[i].offset!=15u*128*1024);
 f.fail=false;
 assert(cdvd_reader_read(r,output,1023,1)==2048);
 assert(f.offset==15u*128*1024 && f.bytes==128*1024);
 for(i=0;i<sizeof(output);i++)assert(output[i]==((u8)(1023*7+i*13)^0x5a));
 assert(cdvd_reader_read(r,output,1024,1)==2048);
 assert(f.offset==2u*1024*1024 && f.bytes==2048);
 for(i=0;i<sizeof(output);i++)assert(output[i]==((u8)(1024*7+i*13)^0x5a));
 assert(!allocations);
 tracking=0;
 r->ops->close(r);assert(f.disposals==1 && r->ops==raw_ops);
 cdvd_reader_free(r);assert(f.disposals==1);
 assert(!remove(path));
 puts("DVD reader filter: neutral raw path, owned cache, failed publication and disposal passed");
 return 0;
}

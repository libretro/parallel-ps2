/* Copyright (C) 2026 The parallel-ps2 team. SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <streams/rdvd_css_disc.h>
#include "CDVD/CDVDcommon.h"
#include "CDVD/cdvd_iso.h"
#include "CDVD/cdvd_dvd_video.h"
struct rdvd_css_disc { unsigned marker; };
static struct rdvd_css_disc context;
retro_log_printf_t log_cb;
static bool physical, key_failure, install_failure, cancelled;
static unsigned type, detects, preparations, installations, frees, transformations;
static uint32_t transformed_lba;
static cdvd_flat_transform_t installed_transform;
static cdvd_flat_dispose_t installed_dispose;
static void* installed_opaque;
static void quiet_log(enum retro_log_level level,const char* format,...)
{ (void)level; (void)format; }
bool CDVDsys_IsPhysical(void) { return physical; }
s32 DoCDVDdetectDiskType(void) { detects++; return (s32)type; }
const char* CDVDsys_GetFile(CDVD_SourceType source)
{ assert(source==CDVD_SOURCE_ISO);return "cdrom://D:/drive.iso"; }
static bool cancel(void* opaque) { assert(opaque==&context); return cancelled; }
rdvd_css_disc_t* rdvd_css_disc_prepare(const char* path,rdvd_css_disc_cancel_t callback,
 void* opaque,enum rdvd_css_disc_error* error)
{
 assert(!strcmp(path,"cdrom://D:/drive.iso")); preparations++;
 assert(callback==cancel && opaque==&context);
 if(callback(opaque)) { *error=RDVD_CSS_DISC_CANCELLED;return NULL; }
 if(key_failure) { *error=RDVD_CSS_DISC_KEY;return NULL; }
 return &context;
}
void rdvd_css_disc_free(rdvd_css_disc_t* pointer) { assert(pointer==&context);frees++; }
bool rdvd_css_disc_transform(const rdvd_css_disc_t* pointer,uint32_t lba,void* data,size_t bytes)
{ assert(pointer==&context && data && bytes==2048);transformations++;transformed_lba=lba;return true; }
bool cdvdImageSetTransform(cdvd_flat_transform_t callback,void* opaque,cdvd_flat_dispose_t destructor)
{
 installations++;
 if(install_failure)return false;
 installed_transform=callback;installed_opaque=opaque;installed_dispose=destructor;
 return true;
}
int main(void)
{
 static unsigned char sector[2048];
 log_cb=quiet_log;
 type=CDVD_TYPE_DVDV;physical=false;
 assert(cdvdPreparePhysicalDvdVideo(cancel,&context));
 assert(!detects && !preparations && !installations);
 physical=true;type=CDVD_TYPE_PS2DVD;
 assert(cdvdPreparePhysicalDvdVideo(cancel,&context));
 type=CDVD_TYPE_PS2CD;
 assert(cdvdPreparePhysicalDvdVideo(cancel,&context));
 assert(detects==2 && !preparations && !installations);
 type=CDVD_TYPE_DVDV;key_failure=true;
 assert(!cdvdPreparePhysicalDvdVideo(cancel,&context) && preparations==1 && !installations && !frees);
 key_failure=false;cancelled=true;
 assert(!cdvdPreparePhysicalDvdVideo(cancel,&context) && preparations==2 && !installations);
 cancelled=false;install_failure=true;
 assert(!cdvdPreparePhysicalDvdVideo(cancel,&context) && installations==1 && frees==1);
 install_failure=false;
 assert(cdvdPreparePhysicalDvdVideo(cancel,&context) && installations==2 && frees==1);
 assert(installed_transform(installed_opaque,512u*2048,sector,sizeof(sector)));
 assert(transformations==1 && transformed_lba==512);
 assert(!installed_transform(installed_opaque,1,sector,sizeof(sector)));
 assert(!installed_transform(installed_opaque,((u64)0xffffffffu+1)*2048,sector,sizeof(sector)));
 assert(transformations==1);
 installed_dispose(installed_opaque);assert(frees==2);
 puts("DVD core preparation: physical DVDV only, failure ownership, cancellation and LBA mapping passed");
 return 0;
}

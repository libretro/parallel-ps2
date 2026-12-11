/* Compile the production miss handler with controlled cache/queue outcomes.
 * Shader equivalence is covered separately by vkpipewarm's GPU runs. */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
typedef unsigned u32;
typedef unsigned char u8;
typedef int bool;
#define true 1
#define false 0
typedef unsigned long VkPipeline;
#define VK_NULL_HANDLE 0ul
#define DIRTY_FLAG_TFX_KEY 1u
typedef struct gs_flat_map_t { unsigned count; } gs_flat_map_t;
typedef struct gs_vk_pipeline_selector { u32 ps; } gs_vk_pipeline_selector;
typedef struct gs_device_vk {
 bool tfx_dynamic; int test_pipelines; void* warm;
 gs_flat_map_t tfx_test_order, tfx_pending, tfx_pipelines;
 struct { bool vk_ext_graphics_pipeline_library; } optional_extensions;
 bool gpl_failed; unsigned modules; VkPipeline pipeline_cache;
 unsigned pipelines_built_here, sibling_draws, tfx_key[4], dirty_flags;
} gs_device_vk;
static struct { unsigned device; } vk_init_info;
static int ready, pending, accept, insert_ok, cached, queued, built;
static VkPipeline slot;
static u8 byte_slot;
static size_t gs_key_hash(const void* p, size_t n) { (void)p; (void)n; return 1; }
static void* gs_flat_map_find(gs_flat_map_t* m, const void* p, size_t n, size_t h)
{ (void)m; (void)p; (void)n; (void)h; return pending ? &byte_slot : NULL; }
static void* gs_flat_map_insert(gs_flat_map_t* m, const void* p, size_t h, int* inserted)
{ (void)m; (void)p; (void)h; *inserted = 1; return insert_ok ? &byte_slot : NULL; }
static VkPipeline vkd_get_tfx_sibling(gs_device_vk* d, const gs_vk_pipeline_selector* p, bool build)
{ (void)d; (void)p; (void)build; return ready ? 1ul : VK_NULL_HANDLE; }
static bool vkd_pipeline_warm_take(gs_device_vk* d) { (void)d; return cached; }
static const VkPipeline* vk_pipe_find(gs_flat_map_t* m, const gs_vk_pipeline_selector* p)
{ (void)m; (void)p; return cached ? &slot : NULL; }
static bool vkd_pipeline_warm_queue(gs_device_vk* d, const gs_vk_pipeline_selector* p, u32 dynamic)
{ (void)d; (void)p; (void)dynamic; queued++; return accept; }
static VkPipeline vkd_build_tfx_pipeline(gs_device_vk* d, const gs_vk_pipeline_selector* p,
 unsigned* mods, VkPipeline cache, bool dynamic, unsigned flags)
{ (void)d; (void)p; (void)mods; (void)cache; (void)dynamic; (void)flags; built++; return 2ul; }
static VkPipeline* vk_pipe_slot(gs_device_vk* d, gs_flat_map_t* m, const gs_vk_pipeline_selector* p, int* inserted)
{ (void)d; (void)m; (void)p; *inserted = 1; return &slot; }
static void vkDestroyPipeline(unsigned d, VkPipeline p, void* a) { (void)d; (void)p; (void)a; }
static void vkd_pipeline_list_add(gs_device_vk* d, const gs_vk_pipeline_selector* p) { (void)d; (void)p; }
static void VKTFXDynamicKey(const u32* ps, u32 k[4]) { memset(k,0,4*sizeof(*k)); k[0] = *ps; }
#include "body.inc"
static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n",__LINE__,#x); fails++; } } while (0)
int main(void)
{
 gs_device_vk d;
 gs_vk_pipeline_selector p;
 int q, already, insertion;
 for (q=0;q<2;q++) for (already=0;already<2;already++) for(insertion=0;insertion<2;insertion++)
 {
  memset(&d,0,sizeof(d)); d.warm=&d; d.optional_extensions.vk_ext_graphics_pipeline_library=true;
  p.ps=0x1234; ready=1; pending=already; accept=q; insert_ok=insertion; cached=0; queued=built=0;
  CHECK(vkd_get_tfx_pipeline_missed(&d,&p)==1ul);
  CHECK(built==0 && d.pipelines_built_here==0 && d.tfx_dynamic && d.sibling_draws==1);
  CHECK(queued==!already);
  CHECK(d.tfx_key[0]==p.ps && d.dirty_flags==DIRTY_FLAG_TFX_KEY);
 }
 memset(&d,0,sizeof(d)); d.warm=&d; ready=0; cached=0; queued=built=0;
 CHECK(vkd_get_tfx_pipeline_missed(&d,&p)==2ul && built==1 && !d.tfx_dynamic);
 memset(&d,0,sizeof(d)); d.warm=&d; cached=1; slot=3ul; queued=built=0;
 CHECK(vkd_get_tfx_pipeline_missed(&d,&p)==3ul && built==0 && queued==0);
 puts(fails ? "FAIL" : "PASS: ready siblings survive queue and pending-table backpressure");
 return fails ? 1 : 0;
}

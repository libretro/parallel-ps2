/* Execute the production shared-region classifier on Vulkan. Independent
 * sorted keys check exactly one first occurrence per key; wrapped grids
 * check the selected regions preserve the original requested-block union. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#define CASES 1024u
#define STRIDE 1281u
#define INPUT_BYTES ((VkDeviceSize)CASES * STRIDE * 4u)
#define OUTPUT_BYTES ((VkDeviceSize)CASES * 256u * 4u)
#define V(call) do { VkResult result = (call); if (result != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #call, (int)result); return 1; } } while (0)
struct key { unsigned texture; int x, y, x1, y1; unsigned ordinal; };
static struct key keys[256];
static unsigned char expected[256], reference_grid[8][64][64], filtered_grid[8][64][64];
static unsigned spirv[65536], seed = 0x13579bdu;
static unsigned random_value(void) { seed = seed * 1664525u + 1013904223u; return seed; }
static int compare(const void *pa, const void *pb)
{
 const struct key *a = (const struct key *)pa, *b = (const struct key *)pb;
#define CMP(f) if (a->f != b->f) return a->f < b->f ? -1 : 1
 CMP(texture); CMP(x); CMP(y); CMP(x1); CMP(y1); CMP(ordinal);
#undef CMP
 return 0;
}
static int equal_key(const struct key *a, const struct key *b)
{ return a->texture == b->texture && a->x == b->x && a->y == b->y && a->x1 == b->x1 && a->y1 == b->y1; }
int main(int argc, char **argv)
{
 VkApplicationInfo app; VkInstanceCreateInfo ici; VkInstance instance;
 VkPhysicalDevice physical[16]; uint32_t devices = 16, queue_count = 32, family, i, memory_type;
 VkQueueFamilyProperties queues[32]; VkPhysicalDeviceMemoryProperties memories;
 VkDeviceQueueCreateInfo qci; VkDeviceCreateInfo dci; VkDevice device; VkQueue queue; float priority = 1.0f;
 VkBufferCreateInfo bci; VkBuffer buffer; VkMemoryRequirements requirements; VkMemoryAllocateInfo mai; VkDeviceMemory memory;
 VkDescriptorSetLayoutBinding bindings[2]; VkDescriptorSetLayoutCreateInfo dlci; VkDescriptorSetLayout layout;
 VkPipelineLayoutCreateInfo plci; VkPipelineLayout pipeline_layout; VkShaderModuleCreateInfo smci; VkShaderModule module;
 VkComputePipelineCreateInfo cpci; VkPipeline pipeline; VkDescriptorPoolSize pool_size; VkDescriptorPoolCreateInfo dpci; VkDescriptorPool pool;
 VkDescriptorSetAllocateInfo dsai; VkDescriptorSet descriptors; VkDescriptorBufferInfo buffers[2]; VkWriteDescriptorSet writes[2];
 VkCommandPoolCreateInfo cpi; VkCommandPool command_pool; VkCommandBufferAllocateInfo cbai; VkCommandBuffer command;
 VkCommandBufferBeginInfo begin; VkMemoryBarrier barrier; VkSubmitInfo submit;
 FILE *file; size_t bytes; void *mapped; unsigned *input, *output, c, n, j, at, selected, unique; int x, y, ok = 1;
 if (argc != 2 || !(file = fopen(argv[1], "rb"))) return 1;
 bytes = fread(spirv, 1, sizeof(spirv), file); fclose(file); if (!bytes || bytes == sizeof(spirv) || bytes % 4) return 1;
 memset(&app, 0, sizeof(app)); app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO; app.apiVersion = VK_API_VERSION_1_1;
 memset(&ici, 0, sizeof(ici)); ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO; ici.pApplicationInfo = &app; V(vkCreateInstance(&ici, NULL, &instance));
 V(vkEnumeratePhysicalDevices(instance, &devices, physical)); if (!devices) return 77;
 vkGetPhysicalDeviceQueueFamilyProperties(physical[0], &queue_count, queues);
 for (family = 0; family < queue_count; family++) if (queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
 if (family == queue_count) return 77;
 memset(&qci, 0, sizeof(qci)); qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO; qci.queueFamilyIndex = family; qci.queueCount = 1; qci.pQueuePriorities = &priority;
 memset(&dci, 0, sizeof(dci)); dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; V(vkCreateDevice(physical[0], &dci, NULL, &device)); vkGetDeviceQueue(device, family, 0, &queue);
 memset(&bci, 0, sizeof(bci)); bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO; bci.size = INPUT_BYTES + OUTPUT_BYTES; bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; V(vkCreateBuffer(device, &bci, NULL, &buffer));
 vkGetBufferMemoryRequirements(device, buffer, &requirements); vkGetPhysicalDeviceMemoryProperties(physical[0], &memories);
 for (memory_type = 0; memory_type < memories.memoryTypeCount; memory_type++) if ((requirements.memoryTypeBits & (1u << memory_type)) && (memories.memoryTypes[memory_type].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) break;
 if (memory_type == memories.memoryTypeCount) return 77;
 memset(&mai, 0, sizeof(mai)); mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; mai.allocationSize = requirements.size; mai.memoryTypeIndex = memory_type; V(vkAllocateMemory(device, &mai, NULL, &memory)); V(vkBindBufferMemory(device, buffer, memory, 0)); V(vkMapMemory(device, memory, 0, requirements.size, 0, &mapped)); input = (unsigned *)mapped; output = input + CASES * STRIDE;
 memset(output, 0xff, (size_t)OUTPUT_BYTES);
 for (c = 0; c < CASES; c++) {
  unsigned *p = input + c * STRIDE; n = c < 257u ? c : random_value() % 257u; p[0] = n;
  for (j = 0; j < 256u; j++) {
   at = 1u + j * 5u; p[at] = random_value() % 8u; p[at+1] = (unsigned)((int)(random_value() % 129u) - 64); p[at+2] = (unsigned)((int)(random_value() % 129u) - 64); p[at+3] = p[at+1] + random_value() % 17u; p[at+4] = p[at+2] + random_value() % 17u;
   if (j && c % 3u && random_value() % 2u) memcpy(p + at, p + 1u + (random_value() % j) * 5u, 5u * sizeof(unsigned));
   if (j && c % 7u == 0) memcpy(p + at, p + 1, 5u * sizeof(unsigned));
  }
  /* Near matches differ in exactly one key field; none may collapse. */
  if (c >= 300u && c < 305u) {
   p[0] = 256u;
   for (j = 0; j < 256u; j++) { at = 1u+j*5u; p[at] = 0; p[at+1] = (unsigned)-8; p[at+2] = (unsigned)-8; p[at+3] = 8; p[at+4] = 8; p[at+c-300u] += j % 8u; }
  }
  if (c == 306u || c == 307u) {
   p[0] = 256u;
   for (j = 0; j < 256u; j++) { at = 1u+j*5u; p[at] = 0; p[at+1] = 0; p[at+2] = 0; p[at+3] = c == 306u ? j : 0u; p[at+4] = 0; }
  }
 }
 memset(bindings, 0, sizeof(bindings)); for (i = 0; i < 2; i++) { bindings[i].binding = i; bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; bindings[i].descriptorCount = 1; bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; }
 memset(&dlci, 0, sizeof(dlci)); dlci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO; dlci.bindingCount = 2; dlci.pBindings = bindings; V(vkCreateDescriptorSetLayout(device, &dlci, NULL, &layout));
 memset(&plci, 0, sizeof(plci)); plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO; plci.setLayoutCount = 1; plci.pSetLayouts = &layout; V(vkCreatePipelineLayout(device, &plci, NULL, &pipeline_layout));
 memset(&smci, 0, sizeof(smci)); smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO; smci.codeSize = bytes; smci.pCode = spirv; V(vkCreateShaderModule(device, &smci, NULL, &module));
 memset(&cpci, 0, sizeof(cpci)); cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO; cpci.layout = pipeline_layout; cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpci.stage.module = module; cpci.stage.pName = "main"; V(vkCreateComputePipelines(device, (VkPipelineCache)0, 1, &cpci, NULL, &pipeline));
 memset(&pool_size, 0, sizeof(pool_size)); pool_size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; pool_size.descriptorCount = 2;
 memset(&dpci, 0, sizeof(dpci)); dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO; dpci.maxSets = 1; dpci.poolSizeCount = 1; dpci.pPoolSizes = &pool_size; V(vkCreateDescriptorPool(device, &dpci, NULL, &pool));
 memset(&dsai, 0, sizeof(dsai)); dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO; dsai.descriptorPool = pool; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &layout; V(vkAllocateDescriptorSets(device, &dsai, &descriptors));
 memset(buffers, 0, sizeof(buffers)); buffers[0].buffer = buffer; buffers[0].range = INPUT_BYTES; buffers[1].buffer = buffer; buffers[1].offset = INPUT_BYTES; buffers[1].range = OUTPUT_BYTES;
 memset(writes, 0, sizeof(writes)); for (i = 0; i < 2; i++) { writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstSet = descriptors; writes[i].dstBinding = i; writes[i].descriptorCount = 1; writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[i].pBufferInfo = &buffers[i]; } vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
 memset(&cpi, 0, sizeof(cpi)); cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO; cpi.queueFamilyIndex = family; V(vkCreateCommandPool(device, &cpi, NULL, &command_pool));
 memset(&cbai, 0, sizeof(cbai)); cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO; cbai.commandPool = command_pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1; V(vkAllocateCommandBuffers(device, &cbai, &command));
 memset(&begin, 0, sizeof(begin)); begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO; V(vkBeginCommandBuffer(command, &begin));
 memset(&barrier, 0, sizeof(barrier)); barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER; barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
 vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline); vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &descriptors, 0, NULL); vkCmdDispatch(command, CASES, 1, 1);
 barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT; vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL); V(vkEndCommandBuffer(command));
 memset(&submit, 0, sizeof(submit)); submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &command; V(vkQueueSubmit(queue, 1, &submit, (VkFence)0)); V(vkQueueWaitIdle(queue));
 for (c = 0; c < CASES && ok; c++) {
  const unsigned *p = input + c * STRIDE; n = p[0]; memset(expected, 0, sizeof(expected)); memset(reference_grid, 0, sizeof(reference_grid)); memset(filtered_grid, 0, sizeof(filtered_grid));
  for (j = 0; j < n; j++) { at = 1u+j*5u; keys[j].texture = p[at]; keys[j].x = (int)p[at+1]; keys[j].y = (int)p[at+2]; keys[j].x1 = (int)p[at+3]; keys[j].y1 = (int)p[at+4]; keys[j].ordinal = j; }
  qsort(keys, n, sizeof(keys[0]), compare); unique = 0;
  for (j = 0; j < n; j++) if (!j || !equal_key(&keys[j-1], &keys[j])) { expected[keys[j].ordinal] = 1; unique++; }
  selected = 0;
  for (j = 0; j < 256u; j++) {
   unsigned keep = output[c*256u+j]; if (keep != expected[j]) { ok = 0; break; } selected += keep; if (j >= n) continue;
   at = 1u+j*5u; for (y = (int)p[at+2]; y <= (int)p[at+4]; y++) for (x = (int)p[at+1]; x <= (int)p[at+3]; x++) { reference_grid[p[at]][(unsigned)y&63u][(unsigned)x&63u] = 1; if (keep) filtered_grid[p[at]][(unsigned)y&63u][(unsigned)x&63u] = 1; }
  }
  if (selected != unique || memcmp(reference_grid, filtered_grid, sizeof(reference_grid))) ok = 0;
  if (!ok) fprintf(stderr, "pgsfeedback: case %u (%u regions) differs\n", c, n);
 }
 vkUnmapMemory(device, memory); vkDestroyCommandPool(device, command_pool, NULL); vkDestroyDescriptorPool(device, pool, NULL); vkDestroyPipeline(device, pipeline, NULL); vkDestroyShaderModule(device, module, NULL); vkDestroyPipelineLayout(device, pipeline_layout, NULL); vkDestroyDescriptorSetLayout(device, layout, NULL); vkDestroyBuffer(device, buffer, NULL); vkFreeMemory(device, memory, NULL); vkDestroyDevice(device, NULL); vkDestroyInstance(instance, NULL);
 if (!ok) return 1;
 puts("pgsfeedback: production GPU classifier, 1024 exact-selection/union cases, 0..256 regions: ok"); return 0;
}

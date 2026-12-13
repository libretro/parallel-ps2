/* Execute the production shared-region classifier on Vulkan. Independent
 * sorted keys check exactly one first occurrence per key; wrapped grids
 * check the selected regions preserve the original requested-block union. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#define CASES 32u
#define BLOCKS 2048u
#define OUT_WORDS (8u + BLOCKS * 2u + BLOCKS / 32u)
#define CONTEXT_BYTES ((VkDeviceSize)CASES * 32u)
#define REQUEST_BYTES ((VkDeviceSize)CASES * BLOCKS * 4u)
#define INPUT_BYTES (CONTEXT_BYTES + REQUEST_BYTES)
#define OUTPUT_BYTES ((VkDeviceSize)CASES * OUT_WORDS * 4u)
#define V(call) do { VkResult result = (call); if (result != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #call, (int)result); return 1; } } while (0)
static unsigned spirv[65536], expected[BLOCKS / 32u], seen[BLOCKS / 32u], seed = 0x13579bdu;
static unsigned random_value(void) { seed = seed * 1664525u + 1013904223u; return seed; }
int main(int argc, char **argv)
{
 VkPhysicalDeviceBufferDeviceAddressFeatures bda; VkMemoryAllocateFlagsInfo address_flags; VkBufferDeviceAddressInfo bdai; VkDeviceAddress address;
 VkPhysicalDeviceProperties properties; VkPhysicalDeviceFeatures2 features; VkResult created;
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
 FILE *file; size_t bytes; void *mapped; unsigned *input, *output, c, j, selected, unique; int ok = 1;
 if (argc != 2 || !(file = fopen(argv[1], "rb"))) return 1;
 bytes = fread(spirv, 1, sizeof(spirv), file); fclose(file); if (!bytes || bytes == sizeof(spirv) || bytes % 4) return 1;
 memset(&app, 0, sizeof(app)); app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO; app.apiVersion = VK_API_VERSION_1_2;
 memset(&ici, 0, sizeof(ici)); ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO; ici.pApplicationInfo = &app; created = vkCreateInstance(&ici, NULL, &instance); if (created == VK_ERROR_INCOMPATIBLE_DRIVER) return 77; V(created);
 V(vkEnumeratePhysicalDevices(instance, &devices, physical)); if (!devices) return 77;
 vkGetPhysicalDeviceProperties(physical[0], &properties); if (properties.apiVersion < VK_API_VERSION_1_2) return 77;
 memset(&bda, 0, sizeof(bda)); bda.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
 memset(&features, 0, sizeof(features)); features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2; features.pNext = &bda; vkGetPhysicalDeviceFeatures2(physical[0], &features); if (!bda.bufferDeviceAddress) return 77;
 vkGetPhysicalDeviceQueueFamilyProperties(physical[0], &queue_count, queues);
 for (family = 0; family < queue_count; family++) if (queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
 if (family == queue_count) return 77;
 memset(&qci, 0, sizeof(qci)); qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO; qci.queueFamilyIndex = family; qci.queueCount = 1; qci.pQueuePriorities = &priority;
 memset(&bda, 0, sizeof(bda)); bda.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES; bda.bufferDeviceAddress = VK_TRUE;
 memset(&dci, 0, sizeof(dci)); dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO; dci.pNext = &bda; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; V(vkCreateDevice(physical[0], &dci, NULL, &device)); vkGetDeviceQueue(device, family, 0, &queue);
 memset(&bci, 0, sizeof(bci)); bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO; bci.size = INPUT_BYTES + OUTPUT_BYTES; bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT; V(vkCreateBuffer(device, &bci, NULL, &buffer));
 vkGetBufferMemoryRequirements(device, buffer, &requirements); vkGetPhysicalDeviceMemoryProperties(physical[0], &memories);
 for (memory_type = 0; memory_type < memories.memoryTypeCount; memory_type++) if ((requirements.memoryTypeBits & (1u << memory_type)) && (memories.memoryTypes[memory_type].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) break;
 if (memory_type == memories.memoryTypeCount) return 77;
 memset(&address_flags, 0, sizeof(address_flags)); address_flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO; address_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
 memset(&mai, 0, sizeof(mai)); mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; mai.pNext = &address_flags; mai.allocationSize = requirements.size; mai.memoryTypeIndex = memory_type; V(vkAllocateMemory(device, &mai, NULL, &memory)); V(vkBindBufferMemory(device, buffer, memory, 0)); V(vkMapMemory(device, memory, 0, requirements.size, 0, &mapped)); input = (unsigned *)mapped; output = input + (unsigned)(INPUT_BYTES / 4u);
 memset(&bdai, 0, sizeof(bdai)); bdai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO; bdai.buffer = buffer; address = vkGetBufferDeviceAddress(device, &bdai);
 if (!address) return 1;
 memset(output, 0, (size_t)OUTPUT_BYTES);
 for (c = 0; c < CASES; c++) {
  unsigned *context = input + c * 8u, *requests = input + (unsigned)(CONTEXT_BYTES / 4u) + c * BLOCKS;
  VkDeviceAddress base = address + INPUT_BYTES + (VkDeviceSize)c * OUT_WORDS * 4u, pointer;
  pointer = base; memcpy(context, &pointer, 8);
  pointer = base + 16; memcpy(context+2, &pointer, 8);
  pointer = base + 32 + BLOCKS * 8u; memcpy(context+4, &pointer, 8);
  context[6] = 32; context[7] = 1u + c % 4u;
  for (j = 0; j < BLOCKS; j++) {
   switch (c % 8u) {
   case 0: requests[j] = ~0u; break;
   case 1: requests[j] = 500; break;
   case 2: requests[j] = j; break;
   case 3: requests[j] = j % 3u == 0 ? ~0u : j % 256u; break;
   case 4: requests[j] = random_value() % BLOCKS; break;
   case 5: requests[j] = BLOCKS-1u; break;
   case 6: requests[j] = (j * 33u) % BLOCKS; break;
   default: requests[j] = j == BLOCKS-1u ? 7u : ~0u; break;
   }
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
 memset(buffers, 0, sizeof(buffers)); buffers[0].buffer = buffer; buffers[0].range = CONTEXT_BYTES; buffers[1].buffer = buffer; buffers[1].offset = CONTEXT_BYTES; buffers[1].range = REQUEST_BYTES;
 memset(writes, 0, sizeof(writes)); for (i = 0; i < 2; i++) { writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstSet = descriptors; writes[i].dstBinding = i; writes[i].descriptorCount = 1; writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; writes[i].pBufferInfo = &buffers[i]; } vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
 memset(&cpi, 0, sizeof(cpi)); cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO; cpi.queueFamilyIndex = family; V(vkCreateCommandPool(device, &cpi, NULL, &command_pool));
 memset(&cbai, 0, sizeof(cbai)); cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO; cbai.commandPool = command_pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1; V(vkAllocateCommandBuffers(device, &cbai, &command));
 memset(&begin, 0, sizeof(begin)); begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO; V(vkBeginCommandBuffer(command, &begin));
 memset(&barrier, 0, sizeof(barrier)); barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER; barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
 vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline); vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &descriptors, 0, NULL); vkCmdDispatch(command, CASES * (BLOCKS / 256u), 1, 1);
 barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT; vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL); V(vkEndCommandBuffer(command));
 memset(&submit, 0, sizeof(submit)); submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &command; V(vkQueueSubmit(queue, 1, &submit, (VkFence)0)); V(vkQueueWaitIdle(queue));
 for (c = 0; c < CASES && ok; c++) {
  const unsigned *requests = input + (unsigned)(CONTEXT_BYTES/4u) + c*BLOCKS, *out = output + c*OUT_WORDS;
  memset(expected, 0, sizeof(expected)); memset(seen, 0, sizeof(seen)); unique = 0;
  for (j = 0; j < BLOCKS; j++) if (requests[j] != ~0u) { unsigned block = requests[j], mask = 1u << (block & 31u); if (!(expected[block >> 5] & mask)) unique++; expected[block >> 5] |= mask; }
  selected = out[0];
  if (selected != unique || out[1] != (unique ? 1u : 0u) || out[2] != (unique ? 1u+c%4u : 0u) || out[4] != (unique ? 1u : 0u)) ok = 0;
  for (j = 0; j < selected && j < BLOCKS; j++) {
   unsigned x = out[8u+j*2u], y = out[9u+j*2u], block, mask;
   if (x >= 32u || y >= BLOCKS/32u) { ok = 0; break; }
   block = x+y*32u; mask = 1u << (block & 31u); if (seen[block >> 5] & mask) ok = 0; seen[block >> 5] |= mask;
  }
  if (memcmp(expected, seen, sizeof(expected)) || memcmp(expected, out+8u+BLOCKS*2u, sizeof(expected))) ok = 0;
  if (!ok) fprintf(stderr, "pgsfeedbackfirst: case %u differs (count %u, expected %u)\n", c, selected, unique);
 }
 vkUnmapMemory(device, memory); vkDestroyCommandPool(device, command_pool, NULL); vkDestroyDescriptorPool(device, pool, NULL); vkDestroyPipeline(device, pipeline, NULL); vkDestroyShaderModule(device, module, NULL); vkDestroyPipelineLayout(device, pipeline_layout, NULL); vkDestroyDescriptorSetLayout(device, layout, NULL); vkDestroyBuffer(device, buffer, NULL); vkFreeMemory(device, memory, NULL); vkDestroyDevice(device, NULL); vkDestroyInstance(instance, NULL);
 if (!ok) return 1;
 puts("pgsfeedbackfirst: production allocator, concurrent empty/repeated/unique blocks and layer headers: ok"); return 0;
}

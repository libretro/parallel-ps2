/* Execute the shipped compute shader, including wrap and sentinel checks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "../../patch_manager/ridge_racer_v/mirror/generated.h"

#define BYTES 8388608u
#define SPILL_BYTES (28u * 8192u)
#define VK_CHECK(call) do { VkResult result = (call); if (result != VK_SUCCESS) { \
 fprintf(stderr, "%s: %d\n", #call, (int)result); exit(1); } } while (0)

/* Table oracle, independent of the shader's bit permutation. */
static unsigned address(unsigned x, unsigned y, unsigned page, unsigned pitch)
{
 static const unsigned blocks[4][8] = {
  {0,1,4,5,16,17,20,21}, {2,3,6,7,18,19,22,23},
  {8,9,12,13,24,25,28,29}, {10,11,14,15,26,27,30,31}};
 static const unsigned columns[2][8] = {
  {0,1,4,5,8,9,12,13}, {2,3,6,7,10,11,14,15}};
 return ((page * 8192u + (y / 32u * pitch + x / 64u) * 8192u +
  blocks[(y % 32u) / 8u][(x % 64u) / 8u] * 256u +
  (y % 8u) / 2u * 64u + columns[y % 2u][x % 8u] * 4u) & (BYTES - 1u)) / 4u;
}

int main(void)
{
 VkInstance instance;
 VkPhysicalDevice gpu;
 VkDevice device;
 VkQueue queue;
 VkBuffer buffer;
 VkBuffer spill_buffer;
 VkDeviceMemory memory;
 VkDeviceMemory spill_memory;
 VkShaderModule shader;
 VkDescriptorSetLayout set_layout;
 VkPipelineLayout pipeline_layout;
 VkPipeline pipeline;
 VkDescriptorPool pool;
 VkDescriptorSet set;
 VkCommandPool command_pool;
 VkCommandBuffer command;
 VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
 VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
 VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
 VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
 VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
 VkMemoryRequirements requirements;
 VkPhysicalDeviceMemoryProperties properties;
 VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
 VkShaderModuleCreateInfo sci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
 VkDescriptorSetLayoutBinding binding;
 VkDescriptorSetLayoutCreateInfo slci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
 VkPushConstantRange range;
 VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
 VkComputePipelineCreateInfo pci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
 VkDescriptorPoolSize pool_size;
 VkDescriptorPoolCreateInfo dpci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
 VkDescriptorSetAllocateInfo dsai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
 VkDescriptorBufferInfo dbi;
 VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
 VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
 VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
 VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
 VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
 VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
 VkBufferCopy spill_copy = {0, 0, SPILL_BYTES};
 VkQueueFamilyProperties *families;
 uint32_t count, family, type, i, test, x, y, push[5];
 uint32_t *mapped, *expected;
 float priority = 1.0f;

 app.apiVersion = VK_API_VERSION_1_1;
 ici.pApplicationInfo = &app;
 VK_CHECK(vkCreateInstance(&ici, NULL, &instance));
 count = 1;
 VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, &gpu));
 vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, NULL);
 families = (VkQueueFamilyProperties *)calloc(count, sizeof(*families));
 if (!families) return 1;
 vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
 for (family = 0; family < count; family++)
  if (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
 free(families);
 if (family == count) return 1;
 qci.queueFamilyIndex = family; qci.queueCount = 1; qci.pQueuePriorities = &priority;
 dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
 VK_CHECK(vkCreateDevice(gpu, &dci, NULL, &device));
 vkGetDeviceQueue(device, family, 0, &queue);
 bci.size = BYTES; bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
 VK_CHECK(vkCreateBuffer(device, &bci, NULL, &buffer));
 vkGetBufferMemoryRequirements(device, buffer, &requirements);
 vkGetPhysicalDeviceMemoryProperties(gpu, &properties);
 for (type = 0; type < properties.memoryTypeCount; type++)
  if ((requirements.memoryTypeBits & (1u << type)) &&
   (properties.memoryTypes[type].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) break;
 if (type == properties.memoryTypeCount) return 1;
 mai.allocationSize = requirements.size; mai.memoryTypeIndex = type;
 VK_CHECK(vkAllocateMemory(device, &mai, NULL, &memory));
 VK_CHECK(vkBindBufferMemory(device, buffer, memory, 0));
 VK_CHECK(vkMapMemory(device, memory, 0, BYTES, 0, (void **)&mapped));
 bci.size = SPILL_BYTES;
 bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
 VK_CHECK(vkCreateBuffer(device, &bci, NULL, &spill_buffer));
 vkGetBufferMemoryRequirements(device, spill_buffer, &requirements);
 if (!(requirements.memoryTypeBits & (1u << type))) return 1;
 mai.allocationSize = requirements.size;
 VK_CHECK(vkAllocateMemory(device, &mai, NULL, &spill_memory));
 VK_CHECK(vkBindBufferMemory(device, spill_buffer, spill_memory, 0));
 expected = (uint32_t *)malloc(BYTES);
 if (!expected) return 1;
 sci.codeSize = sizeof(rr5_mirror_spirv); sci.pCode = rr5_mirror_spirv;
 VK_CHECK(vkCreateShaderModule(device, &sci, NULL, &shader));
 memset(&binding, 0, sizeof(binding));
 binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
 binding.descriptorCount = 1; binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
 slci.bindingCount = 1; slci.pBindings = &binding;
 VK_CHECK(vkCreateDescriptorSetLayout(device, &slci, NULL, &set_layout));
 range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; range.offset = 0; range.size = 20;
 plci.setLayoutCount = 1; plci.pSetLayouts = &set_layout;
 plci.pushConstantRangeCount = 1; plci.pPushConstantRanges = &range;
 VK_CHECK(vkCreatePipelineLayout(device, &plci, NULL, &pipeline_layout));
 pci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
 pci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; pci.stage.module = shader; pci.stage.pName = "main";
 pci.layout = pipeline_layout;
 VK_CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pci, NULL, &pipeline));
 pool_size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; pool_size.descriptorCount = 1;
 dpci.maxSets = 1; dpci.poolSizeCount = 1; dpci.pPoolSizes = &pool_size;
 VK_CHECK(vkCreateDescriptorPool(device, &dpci, NULL, &pool));
 dsai.descriptorPool = pool; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &set_layout;
 VK_CHECK(vkAllocateDescriptorSets(device, &dsai, &set));
 dbi.buffer = buffer; dbi.offset = 0; dbi.range = BYTES;
 write.dstSet = set; write.descriptorCount = 1;
 write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; write.pBufferInfo = &dbi;
 vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
 cpci.queueFamilyIndex = family; cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
 VK_CHECK(vkCreateCommandPool(device, &cpci, NULL, &command_pool));
 cbai.commandPool = command_pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1;
 VK_CHECK(vkAllocateCommandBuffers(device, &cbai, &command));
 for (test = 0; test < 10; test++)
 {
  push[4] = test < 4 || test >= 8 ? 0 : (test % 2 ? 2 : 1);
  push[2] = test < 4 ? (test < 2 ? 640 : 720) : (test < 6 ? 640 : 720);
  push[3] = push[2] == 640 ? 10 : 12;
  push[0] = push[4] ? 512 + 2 * push[3] * 15 : 512 + (test % 2 ? push[3] * 15 : 0);
  push[1] = push[4] ? 140 : (test % 2 ? 70 : 0);
  if (test >= 8)
  {
   push[0] = 512 + (test % 2 ? 180 : 0);
   push[1] = 0;
  }
  for (i = 0; i < BYTES / 4; i++) mapped[i] = 0x9e3779b9u * i + test;
  for (y = 0; y < 480; y++)
   for (x = 0; x < push[2]; x++)
   {
    unsigned word = address(x, y, push[0], push[3]) ^ (push[4] ? 1536u : 0u);
    unsigned value = (x << 12) | y;
    mapped[word] = push[4] == 2 ? (value << 4) | (x & 15u) :
     (push[4] ? 0xa5000000u | value : 0x80000000u | (x << 16) | y);
   }
  memcpy(expected, mapped, BYTES);
  for (y = 0; y < 224; y++)
   for (x = 0; x < 640; x++)
   {
    unsigned sx = (2 * x + 1) * push[2] / 1280;
    unsigned sy = (2 * y + 1) * 480 / 448;
    unsigned word = address(x, y, push[1], 10) ^ (push[4] ? 1536u : 0u);
    expected[word] = push[4] ? (expected[word] & 0xff000000u) | (sx << 12) | sy :
     0x80000000u | (sx << 16) | sy;
   }
  if (test >= 8) memcpy(expected, mapped, SPILL_BYTES);
  VK_CHECK(vkResetCommandBuffer(command, 0));
  VK_CHECK(vkBeginCommandBuffer(command, &begin));
  if (test >= 8)
  {
   barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
    0, 1, &barrier, 0, NULL, 0, NULL);
   vkCmdCopyBuffer(command, buffer, spill_buffer, 1, &spill_copy);
   barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
    0, 1, &barrier, 0, NULL, 0, NULL);
  }
  barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
   0, 1, &barrier, 0, NULL, 0, NULL);
  vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
  vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0, NULL);
  vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 20, push);
  vkCmdDispatch(command, 80, 28, 1);
  if (test >= 8)
  {
   barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
   vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
   vkCmdCopyBuffer(command, spill_buffer, buffer, 1, &spill_copy);
  }
  barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
   0, 1, &barrier, 0, NULL, 0, NULL);
  VK_CHECK(vkEndCommandBuffer(command));
  submit.commandBufferCount = 1; submit.pCommandBuffers = &command;
  VK_CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
  VK_CHECK(vkQueueWaitIdle(queue));
  for (i = 0; i < BYTES / 4; i++)
   if (mapped[i] != expected[i])
   {
    fprintf(stderr, "mirror case %u word %u: %08x != %08x\n", test, i, mapped[i], expected[i]);
    return 1;
   }
 }
 free(expected);
 vkUnmapMemory(device, memory);
 vkDestroyCommandPool(device, command_pool, NULL);
 vkDestroyDescriptorPool(device, pool, NULL);
 vkDestroyPipeline(device, pipeline, NULL);
 vkDestroyPipelineLayout(device, pipeline_layout, NULL);
 vkDestroyDescriptorSetLayout(device, set_layout, NULL);
 vkDestroyShaderModule(device, shader, NULL);
 vkDestroyBuffer(device, buffer, NULL);
 vkDestroyBuffer(device, spill_buffer, NULL);
 vkFreeMemory(device, spill_memory, NULL);
 vkFreeMemory(device, memory, NULL);
 vkDestroyDevice(device, NULL);
 vkDestroyInstance(instance, NULL);
 puts("rr5mirror: ok, ten GPU cases, both colour views and wrapped-depth spill, all eight MiB checked");
 return 0;
}

/* Whether the frontend's first GPU supports descriptor indexing.
 * The fixed-12-texture fallback has a different flush/work budget. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
int main(void)
{
 PFN_vkGetInstanceProcAddr get;
 PFN_vkCreateInstance create;
 PFN_vkDestroyInstance destroy;
 PFN_vkEnumeratePhysicalDevices enumerate;
 PFN_vkGetPhysicalDeviceFeatures2 features;
 VkApplicationInfo app;
 VkInstanceCreateInfo ci;
 VkInstance instance;
 VkPhysicalDevice gpu[32];
 VkPhysicalDeviceFeatures2 f;
 VkPhysicalDeviceVulkan12Features v12;
 uint32_t count=32;
 int supported;
#ifdef _WIN32
 HMODULE lib=LoadLibraryA("vulkan-1.dll");
 if(!lib)return 77;
 get=(PFN_vkGetInstanceProcAddr)GetProcAddress(lib,"vkGetInstanceProcAddr");
#else
 void *lib=dlopen("libvulkan.so.1",RTLD_NOW);
#ifdef __APPLE__
 if(!lib)lib=dlopen("libvulkan.1.dylib",RTLD_NOW);
#endif
 if(!lib)return 77;
 get=(PFN_vkGetInstanceProcAddr)dlsym(lib,"vkGetInstanceProcAddr");
#endif
 if(!get)return 77;
 create=(PFN_vkCreateInstance)get(VK_NULL_HANDLE,"vkCreateInstance");
 memset(&app,0,sizeof(app));app.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO;app.apiVersion=VK_API_VERSION_1_2;
 memset(&ci,0,sizeof(ci));ci.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;ci.pApplicationInfo=&app;
 if(!create || create(&ci,0,&instance)!=VK_SUCCESS)return 77;
 destroy=(PFN_vkDestroyInstance)get(instance,"vkDestroyInstance");
 enumerate=(PFN_vkEnumeratePhysicalDevices)get(instance,"vkEnumeratePhysicalDevices");
 features=(PFN_vkGetPhysicalDeviceFeatures2)get(instance,"vkGetPhysicalDeviceFeatures2");
 if(!features || !enumerate || enumerate(instance,&count,gpu)!=VK_SUCCESS || !count){destroy(instance,0);return 77;}
 memset(&f,0,sizeof(f));memset(&v12,0,sizeof(v12));f.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;v12.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;f.pNext=&v12;
 features(gpu[0],&f);supported=v12.descriptorIndexing!=VK_FALSE;
 destroy(instance,0);return supported?0:77;
}

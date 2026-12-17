#pragma once

// The Vulkan functions Arm ASR's Vulkan backend (ffxm_vk.cpp) calls by their own names (most of the device's it asks
// vkGetDeviceProcAddr for; two it calls by name). The game links no Vulkan loader (SDL opens it at run time), so the backend's sources
// and render/asr.cpp are compiled with this header first (cmake/Dependencies.cmake, GT3R_ASR): Vulkan's prototypes left
// out and these names turned into pointers render/asr.cpp fills from SDL's vkGetInstanceProcAddr once the device is made.
// (Their own names, not Vulkan's, so that nothing here stands in for the loader's exports.)

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#define vkGetDeviceProcAddr gt3r_asr_vkGetDeviceProcAddr
#define vkEnumerateDeviceExtensionProperties gt3r_asr_vkEnumerateDeviceExtensionProperties
#define vkGetPhysicalDeviceMemoryProperties gt3r_asr_vkGetPhysicalDeviceMemoryProperties
#define vkGetPhysicalDeviceProperties2 gt3r_asr_vkGetPhysicalDeviceProperties2
#define vkGetPhysicalDeviceFeatures2 gt3r_asr_vkGetPhysicalDeviceFeatures2
#define vkCmdSetViewport gt3r_asr_vkCmdSetViewport
#define vkCmdSetScissor gt3r_asr_vkCmdSetScissor

extern PFN_vkGetDeviceProcAddr gt3r_asr_vkGetDeviceProcAddr;
extern PFN_vkEnumerateDeviceExtensionProperties gt3r_asr_vkEnumerateDeviceExtensionProperties;
extern PFN_vkGetPhysicalDeviceMemoryProperties gt3r_asr_vkGetPhysicalDeviceMemoryProperties;
extern PFN_vkGetPhysicalDeviceProperties2 gt3r_asr_vkGetPhysicalDeviceProperties2;
extern PFN_vkGetPhysicalDeviceFeatures2 gt3r_asr_vkGetPhysicalDeviceFeatures2;
extern PFN_vkCmdSetViewport gt3r_asr_vkCmdSetViewport;
extern PFN_vkCmdSetScissor gt3r_asr_vkCmdSetScissor;

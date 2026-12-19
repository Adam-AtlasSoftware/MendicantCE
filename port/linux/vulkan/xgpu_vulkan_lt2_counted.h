/*
XGPU_VULKAN_LT2_COUNTED.H

For the files of lt2 alone: the core's images and buffers they make are
counted under XGPU_MEMORY_LT2 (xgpu_vulkan_memory.h), by the calls' names.
Included after the file's other headers, and not by any file of another use.
*/
#ifndef XGPU_VULKAN_LT2_COUNTED_H
#define XGPU_VULKAN_LT2_COUNTED_H

#include "xgpu_vulkan.h"

#define xgpu_vulkan_image_create(description) xgpu_vulkan_image_create_for(XGPU_MEMORY_LT2, description)
#define xgpu_vulkan_buffer_create(size) xgpu_vulkan_buffer_create_for(XGPU_MEMORY_LT2, size)
#define xgpu_vulkan_buffer_create_device(size) xgpu_vulkan_buffer_create_device_for(XGPU_MEMORY_LT2, size)
#define xgpu_vulkan_buffer_create_mirror(size) xgpu_vulkan_buffer_create_mirror_for(XGPU_MEMORY_LT2, size)
#define xgpu_vulkan_buffer_create_bar_dynamic(size) xgpu_vulkan_buffer_create_bar_dynamic_for(XGPU_MEMORY_LT2, size)

#endif

/*
XGPU_VULKAN_MOD_SKIN.C

A mod's model's parts skinned to its rig's bones (xgpu_vulkan_mod_skin.h;
the records' plan, xgpu_vulkan_mod_skin_plan.c). A part's buffer (the
host's memory) holds its vertices as the mirror had them at its first
draw, then its joints as its PART record had them; the palettes of a
submission go into a ring of the host's memory, the skinned vertices into
a ring of the device's, each range free once the GPU is past the
submission. Each part is skinned once a submission for each palette its
draws have, and again by its frame before's where it is given
(lt/mod_skin.comp, in the early commands: before every draw of the
submission); its draws read the one as their vertex stream 0, the other
as their positions of the frame before. A draw for which a ring has no
room is drawn by its nodes (said once).
*/

#include "xgpu_vulkan_mod_skin.h"
#include "xgpu_vulkan_mod_skin_plan.h"
#include "xgpu_vulkan_lt.h"
#include "host.h"
#include "../src/xgpu_stream.h"

#include <stdlib.h>
#include <string.h>

/* the rings: the palettes' (host), the skinned vertices' (device) */
#define MOD_SKIN_PALETTE_RING (4u << 20)
#define MOD_SKIN_SKINNED_RING (32u << 20)
/* (checking the draws by their nodes where it is full: the skinned
vertices' ring of so many bytes) */
#define MOD_SKIN_RING_VARIABLE "HALO_VULKAN_MOD_SKIN_RING"
/* the sets a pool holds: a part's each, and as many let go while the GPU
may still read them */
#define MOD_SKIN_SETS (2u * MOD_SKIN_PLAN_PARTS)
#define MOD_SKIN_GROUP 64u

#define MOD_SKIN_FUNCTIONS(F) \
	F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
	F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkFreeDescriptorSets) F(vkCmdBindPipeline) \
	F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdPipelineBarrier) \
	F(vkDestroyDescriptorPool) F(vkDestroyPipeline) F(vkDestroyPipelineLayout) F(vkDestroyDescriptorSetLayout)

/* the kernel's push constants (lt/mod_skin.comp's Job) */
struct mod_skin_job
{
	uint32_t count, bones, palette_at, out_at;
};

/* a set let go, and the submission that last used it */
struct mod_skin_retired
{
	VkDescriptorSet set;
	uint64_t serial;
};

static struct
{
#define F(name) PFN_##name name;
	MOD_SKIN_FUNCTIONS(F)
#undef F
	VkDevice device;
	VkPipelineCache cache;
	int made, failed, said, said_full;
	VkDescriptorSetLayout layout;
	VkPipelineLayout pipeline_layout;
	VkPipeline pipeline;
	VkDescriptorPool pool;
	struct xgpu_vulkan_buffer *palettes, *skinned;
	struct mod_skin_plan_ring palette_ring, skinned_ring;
	struct mod_skin_retired *retired;
	uint32_t retired_count, retired_capacity;
	/* the draw found (xgpu_vulkan_mod_skin_drawn): its part, the vertex of it
	its stream 0 begins at */
	struct mod_skin_plan_part *part;
	uint32_t first;
	uint32_t parts_skinned;
} mod_skin;

static struct mod_skin_plan plan;

/* (the plan's) a part's buffer and set let go: the buffer once the GPU is
past the submission being recorded (xgpu_vulkan_buffer_destroy), the set
once it is past the part's last */
static void part_release(struct mod_skin_plan_part *part, void *context)
{
	(void)context;
	if (part->buffer)
		xgpu_vulkan_buffer_destroy((struct xgpu_vulkan_buffer *)part->buffer);
	if (part->set)
	{
		if (mod_skin.retired_count == mod_skin.retired_capacity)
		{
			uint32_t capacity = mod_skin.retired_capacity ? 2 * mod_skin.retired_capacity : 64;
			struct mod_skin_retired *grown = realloc(mod_skin.retired, capacity * sizeof(*grown));

			if (!grown)
				return;
			mod_skin.retired = grown;
			mod_skin.retired_capacity = capacity;
		}
		mod_skin.retired[mod_skin.retired_count].set = (VkDescriptorSet)(uintptr_t)part->set;
		mod_skin.retired[mod_skin.retired_count].serial = xgpu_vulkan_serial();
		mod_skin.retired_count++;
	}
	part->buffer = NULL;
	part->set = 0;
}

/* the sets let go that the GPU is past: freed */
static void retired_free(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	uint32_t index = 0;

	while (index < mod_skin.retired_count)
	{
		if (mod_skin.retired[index].serial <= completed)
		{
			(void)mod_skin.vkFreeDescriptorSets(mod_skin.device, mod_skin.pool, 1, &mod_skin.retired[index].set);
			mod_skin.retired[index] = mod_skin.retired[--mod_skin.retired_count];
		}
		else
			index++;
	}
}

static int mod_skin_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	VkDescriptorSetLayoutBinding bindings[3];
	VkDescriptorSetLayoutCreateInfo layout_info;
	VkPipelineLayoutCreateInfo pipeline_info;
	VkPushConstantRange push;
	VkComputePipelineCreateInfo compute;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool_info;
	VkShaderModule module;
	uint32_t binding;

	if (mod_skin.made || mod_skin.failed)
		return mod_skin.made;
	mod_skin.failed = 1;
	xgpu_vulkan_lt2_device(&device);
	mod_skin.device = device.device;
	mod_skin.cache = device.cache;
#define F(name) mod_skin.name = (PFN_##name)device.get_device_proc_addr(device.device, #name); \
	if (!mod_skin.name) \
		goto failed;
	MOD_SKIN_FUNCTIONS(F)
#undef F
	module = xgpu_vulkan_lt_kernel("mod_skin.comp");
	if (!module)
		goto failed;
	memset(bindings, 0, sizeof(bindings));
	/* (the part's, the palettes', the skinned vertices') */
	for (binding = 0; binding < 3; binding++)
	{
		bindings[binding].binding = binding;
		bindings[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[binding].descriptorCount = 1;
		bindings[binding].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout_info.bindingCount = 3;
	layout_info.pBindings = bindings;
	if (mod_skin.vkCreateDescriptorSetLayout(mod_skin.device, &layout_info, NULL, &mod_skin.layout) != VK_SUCCESS)
		goto failed;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.size = sizeof(struct mod_skin_job);
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline_info.setLayoutCount = 1;
	pipeline_info.pSetLayouts = &mod_skin.layout;
	pipeline_info.pushConstantRangeCount = 1;
	pipeline_info.pPushConstantRanges = &push;
	if (mod_skin.vkCreatePipelineLayout(mod_skin.device, &pipeline_info, NULL, &mod_skin.pipeline_layout) != VK_SUCCESS)
		goto failed;
	memset(&compute, 0, sizeof(compute));
	compute.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	compute.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	compute.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	compute.stage.module = module;
	compute.stage.pName = "main";
	compute.layout = mod_skin.pipeline_layout;
	if (mod_skin.vkCreateComputePipelines(mod_skin.device, mod_skin.cache, 1, &compute, NULL, &mod_skin.pipeline) !=
		VK_SUCCESS)
	{
		mod_skin.pipeline = VK_NULL_HANDLE;
		goto failed;
	}
	size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	size.descriptorCount = 3 * MOD_SKIN_SETS;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool_info.maxSets = MOD_SKIN_SETS;
	pool_info.poolSizeCount = 1;
	pool_info.pPoolSizes = &size;
	if (mod_skin.vkCreateDescriptorPool(mod_skin.device, &pool_info, NULL, &mod_skin.pool) != VK_SUCCESS)
		goto failed;
	mod_skin.palettes = xgpu_vulkan_buffer_create(MOD_SKIN_PALETTE_RING);
	mod_skin.skinned = xgpu_vulkan_buffer_create_device(MOD_SKIN_SKINNED_RING);
	if (!mod_skin.palettes || !mod_skin.skinned)
		goto failed;
	mod_skin.palette_ring.size = MOD_SKIN_PALETTE_RING;
	mod_skin.skinned_ring.size = MOD_SKIN_SKINNED_RING;
	{
		const char *ring = getenv(MOD_SKIN_RING_VARIABLE);

		if (ring && strtoul(ring, NULL, 0) && strtoul(ring, NULL, 0) < MOD_SKIN_SKINNED_RING)
			mod_skin.skinned_ring.size = (uint32_t)strtoul(ring, NULL, 0);
	}
	mod_skin.failed = 0;
	mod_skin.made = 1;
	return 1;
failed:
	host_logf(HOST_LOG_WARN, "vulkan: a mod's model's skinning cannot be made: its parts drawn by their nodes");
	return 0;
}

/* a part's buffer (its vertices from the mirror's bytes, then its joints)
and its set, made as it is first skinned */
static int part_make(struct mod_skin_plan_part *part, const unsigned char *segment_bytes, uint32_t segment_size)
{
	struct xgpu_vulkan_buffer *buffer;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo buffers[3];
	VkWriteDescriptorSet write;
	VkDescriptorSet set;
	uint32_t vertices = part->count * MOD_SKIN_PLAN_VERTEX_BYTES;

	if (!segment_bytes || plan.draw_offset > segment_size || vertices > segment_size - plan.draw_offset)
		return 0;
	buffer = xgpu_vulkan_buffer_create(vertices + part->count * MOD_SKIN_PLAN_JOINT_BYTES);
	if (!buffer)
		return 0;
	/* (no work reads it yet: written now) */
	xgpu_vulkan_buffer_write(buffer, 0, segment_bytes + plan.draw_offset, vertices, 1);
	xgpu_vulkan_buffer_write(buffer, vertices, part->joints, part->count * MOD_SKIN_PLAN_JOINT_BYTES, 1);
	retired_free();
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = mod_skin.pool;
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &mod_skin.layout;
	if (mod_skin.vkAllocateDescriptorSets(mod_skin.device, &allocate, &set) != VK_SUCCESS)
	{
		xgpu_vulkan_buffer_destroy(buffer);
		return 0;
	}
	memset(buffers, 0, sizeof(buffers));
	buffers[0].buffer = xgpu_vulkan_buffer_handle(buffer);
	buffers[1].buffer = xgpu_vulkan_buffer_handle(mod_skin.palettes);
	buffers[2].buffer = xgpu_vulkan_buffer_handle(mod_skin.skinned);
	buffers[0].range = buffers[1].range = buffers[2].range = VK_WHOLE_SIZE;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = set;
	write.dstBinding = 0;
	write.descriptorCount = 3;
	write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	write.pBufferInfo = buffers;
	mod_skin.vkUpdateDescriptorSets(mod_skin.device, 1, &write, 0, NULL);
	part->buffer = buffer;
	part->set = (uint64_t)(uintptr_t)set;
	part->skinned_serial = 0;
	if (mod_skin.parts_skinned++ < 8)
		host_logf(HOST_LOG_INFO, "vulkan: a mod's model's part skinned to its rig's bones (%u vertices, %u bones)",
			(unsigned)part->count, (unsigned)plan.bones);
	return 1;
}

void xgpu_vulkan_mod_skin_record(const struct xgpu_stream_mod_skin *record, const void *data)
{
	if (!plan.release)
	{
		plan.release = part_release;
		plan.draw_segment = -1;
	}
	if (!mod_skin_plan_record(&plan, record->kind, record->key, record->count, data, record->segment, record->offset,
		xgpu_vulkan_serial()) && !mod_skin.said)
	{
		mod_skin.said = 1;
		host_logf(HOST_LOG_WARN, "vulkan: a mod's model's part's joints cannot be kept: drawn by its nodes");
	}
}

int xgpu_vulkan_mod_skin_drawn(int32_t segment, uint32_t offset, uint32_t stride, uint32_t bytes)
{
	mod_skin.part = NULL;
	if (!plan.bones || !plan.draw_key || mod_skin.failed)
		return 0;
	mod_skin.part = mod_skin_plan_drawn(&plan, segment, offset, stride, bytes, &mod_skin.first);
	return mod_skin.part != NULL && mod_skin_make();
}

int xgpu_vulkan_mod_skin_range(const unsigned char *segment_bytes, uint32_t segment_size,
	struct xgpu_vulkan_range *range, struct xgpu_vulkan_range *previous)
{
	struct mod_skin_plan_part *part = mod_skin.part;
	struct mod_skin_plan_work work;
	uint64_t serial = xgpu_vulkan_serial();
	uint32_t index;

	if (!part || !mod_skin.made || (!part->buffer && !part_make(part, segment_bytes, segment_size)))
		return 0;
	part->used = serial;
	if (!mod_skin_plan_skin(&plan, part, &mod_skin.palette_ring, &mod_skin.skinned_ring, serial,
		xgpu_vulkan_completed(), &work))
	{
		if (!mod_skin.said_full)
		{
			mod_skin.said_full = 1;
			host_logf(HOST_LOG_WARN, "vulkan: a mod's model's skinning has no room in its rings: a part's draw drawn "
				"by its nodes");
		}
		return 0;
	}
	for (index = 0; index < work.jobs; index++)
	{
		const struct mod_skin_plan_job *skinning = &work.job[index];
		VkCommandBuffer commands = xgpu_vulkan_early_commands();
		VkDescriptorSet set = (VkDescriptorSet)(uintptr_t)part->set;
		VkMemoryBarrier barrier;
		struct mod_skin_job job;

		if (skinning->palette_write)
			xgpu_vulkan_buffer_write(mod_skin.palettes, skinning->palette_at, skinning->palette,
				skinning->bones * MOD_SKIN_PLAN_BONE_BYTES, 1);
		if (!commands)
		{
			/* (not run: not counted as skinned) */
			part->skinned_serial = part->previous_serial = 0;
			return 0;
		}
		/* (named by the work of this submission: let go no sooner) */
		(void)xgpu_vulkan_buffer_handle((struct xgpu_vulkan_buffer *)part->buffer);
		(void)xgpu_vulkan_buffer_handle(mod_skin.palettes);
		job.count = part->count;
		job.bones = skinning->bones;
		job.palette_at = skinning->palette_at / 4;
		job.out_at = skinning->out_at / 4;
		mod_skin.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, mod_skin.pipeline);
		mod_skin.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, mod_skin.pipeline_layout, 0, 1, &set,
			0, NULL);
		mod_skin.vkCmdPushConstants(commands, mod_skin.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(job),
			&job);
		mod_skin.vkCmdDispatch(commands, (part->count + MOD_SKIN_GROUP - 1) / MOD_SKIN_GROUP, 1, 1);
		/* (skinned before the submission's draws read them) */
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
		mod_skin.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0,
			1, &barrier, 0, NULL, 0, NULL);
	}
	range->buffer = previous->buffer = xgpu_vulkan_buffer_handle(mod_skin.skinned);
	range->offset = (VkDeviceSize)work.at + (VkDeviceSize)mod_skin.first * MOD_SKIN_PLAN_VERTEX_BYTES;
	previous->offset = (VkDeviceSize)work.previous_at + (VkDeviceSize)mod_skin.first * MOD_SKIN_PLAN_VERTEX_BYTES;
	return range->buffer != VK_NULL_HANDLE;
}

void xgpu_vulkan_mod_skin_destroy(void)
{
	mod_skin_plan_clear(&plan);
	if (mod_skin.made)
	{
		mod_skin.vkDestroyDescriptorPool(mod_skin.device, mod_skin.pool, NULL);
		mod_skin.vkDestroyPipeline(mod_skin.device, mod_skin.pipeline, NULL);
		mod_skin.vkDestroyPipelineLayout(mod_skin.device, mod_skin.pipeline_layout, NULL);
		mod_skin.vkDestroyDescriptorSetLayout(mod_skin.device, mod_skin.layout, NULL);
		xgpu_vulkan_buffer_destroy(mod_skin.palettes);
		xgpu_vulkan_buffer_destroy(mod_skin.skinned);
	}
	free(mod_skin.retired);
	memset(&mod_skin, 0, sizeof(mod_skin));
	memset(&plan, 0, sizeof(plan));
}

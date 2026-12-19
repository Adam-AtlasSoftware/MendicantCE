/*
MOD_SKIN_MOTION_SHADER.C

A mod's model's skinned part's motion (xgpu_spirv_options'
motion_previous_position, xgpu_vulkan_mod_skin.h), for
tools/test_mod_skin_vulkan.py to run on the CPU: the SPIR-V emitter's vertex
shader, with display.temporal_aa's motion, of a model's program as Halo's
skin it (node 0's three registers, c[-36] to c[-34], take v0 into the
world; c[-96] to c[-93] the world to the clip), written as

  mod_skin_motion_shader <directory>

<directory>/stock.spv (its motion the program run again from v0),
<directory>/skinned.spv (from xPreviousPosition, at location 15).

Built by the test with the shader decoders and the SPIR-V emitter, as
tools/spirv_corpus is.
*/

#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_shader.h"
#include "xgpu_spirv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_log(const char *format, ...) { (void)format; }

/* an instruction of the MAC alone: a dot product of four (or a move) of a
and b into a temporary's component (mask) or the position's */
static void instruction(struct xgpu_vertex_instruction *to, unsigned char mac, unsigned char a_file,
	unsigned char a_index, unsigned char constant, unsigned char mask, int position)
{
	int component;

	memset(to, 0, sizeof(*to));
	to->mac = mac;
	to->a.file = a_file;
	to->a.index = a_index;
	to->b.file = XGPU_VERTEX_CONSTANT;
	to->b.index = constant;
	for (component = 0; component < 4; component++)
		to->a.swizzle[component] = to->b.swizzle[component] = (unsigned char)component;
	if (position)
	{
		to->writes_output = 1;
		to->output_is_register = 1;
		to->output = XGPU_OUTPUT_POSITION;
		to->output_mask = mask;
	}
	else
	{
		to->mac_mask = mask;
		to->mac_temporary = 0;
	}
}

static int write_module(const char *directory, const char *name, const struct xgpu_vertex_program *program,
	unsigned char previous_position)
{
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	char path[1024];
	FILE *file;
	int written;

	memset(&options, 0, sizeof(options));
	options.motion = TRUE;
	options.motion_previous_position = previous_position;
	if (!xgpu_spirv_vertex_shader(program, 0, 0, NULL, &options, &module))
		return 0;
	snprintf(path, sizeof(path), "%s/%s.spv", directory, name);
	file = fopen(path, "wb");
	if (!file)
	{
		free(module.words);
		return 0;
	}
	written = fwrite(module.words, sizeof(module.words[0]), module.count, file) == module.count;
	fclose(file);
	free(module.words);
	return written;
}

int main(int argc, char **argv)
{
	struct xgpu_vertex_program program;
	const unsigned char node = XGPU_VERTEX_CONSTANT_BIAS - 36, clip = XGPU_VERTEX_CONSTANT_BIAS - 96;
	int row;

	if (argc != 2)
	{
		fprintf(stderr, "usage: mod_skin_motion_shader <directory>\n");
		return 2;
	}
	memset(&program, 0, sizeof(program));
	/* r0.xyz = node 0's rows . v0, r0.w = v0.w; oPos = the clip's rows . r0 */
	for (row = 0; row < 3; row++)
		instruction(&program.instructions[row], XGPU_MAC_DP4, XGPU_VERTEX_INPUT, 0, (unsigned char)(node + row),
			(unsigned char)(8 >> row), 0);
	instruction(&program.instructions[3], XGPU_MAC_MOV, XGPU_VERTEX_INPUT, 0, 0, 1, 0);
	for (row = 0; row < 4; row++)
		instruction(&program.instructions[4 + row], XGPU_MAC_DP4, XGPU_VERTEX_TEMPORARY, 0,
			(unsigned char)(clip + row), (unsigned char)(8 >> row), 1);
	program.instruction_count = 8;
	program.instructions[7].last = 1;
	return write_module(argv[1], "stock", &program, 0) && write_module(argv[1], "skinned", &program, 15) ? 0 : 1;
}

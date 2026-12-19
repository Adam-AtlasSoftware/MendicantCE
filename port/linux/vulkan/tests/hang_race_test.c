/*
HANG_RACE_TEST.C

HALO_VULKAN_HANG_SECONDS' report made off the render thread (the watcher's,
for a render thread in a call that does not return), built with
ThreadSanitizer, over passes_test.c's fake device: while the render thread
records named work, submits, asks the timeline and moves to the next frame,
two threads report at once. What a report reads of the state is taken at
once under the state lock the render thread changes it under
(lost_state_take), and the driver is asked with the lock free; one thread
reports and ends the game, the other waits for it. ThreadSanitizer's
report of any race fails the test, as does a second report.
*/

#define main passes_main
#include "passes_test.c"
#undef main

/* (passes_test.c leaves FSR 4's device to the optimizer; ThreadSanitizer's build keeps the call) */
void xgpu_vulkan_fsr4_device(const struct xgpu_vulkan_fsr_device *device, VkPhysicalDevice physical,
	int matrix_conversions)
{
	(void)device; (void)physical; (void)matrix_conversions;
}

static int race_stop;
static uint64_t race_finished;

/* (the GPU finishing each submission as soon as it is made) */
static VkResult VKAPI_CALL race_counter(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
	(void)device; (void)semaphore;
	*value = __atomic_load_n(&race_finished, __ATOMIC_ACQUIRE);
	return VK_SUCCESS;
}

static void *race_render_main(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&race_stop, __ATOMIC_ACQUIRE))
	{
		uint64_t serial;

		recording_begin();
		(void)slot_work("a pass");
		(void)slot_work("another pass");
		(void)completed_serial();
		serial = submit(VK_NULL_HANDLE, (VkSemaphore)(uintptr_t)0x40);
		frame_advance();
		__atomic_store_n(&race_finished, serial, __ATOMIC_RELEASE);
	}
	return NULL;
}

/* (the state taken over and over while the render thread runs) */
static void *race_take_main(void *unused)
{
	static struct lost_state states[2];
	static int next;
	struct lost_state *state = &states[__atomic_fetch_add(&next, 1, __ATOMIC_ACQ_REL) & 1];

	(void)unused;
	while (!__atomic_load_n(&race_stop, __ATOMIC_ACQUIRE))
		lost_state_take(state);
	return NULL;
}

/* (two reports at once, which nothing else orders: one ends its thread at host_fatal, the other waits for it, XGPU_HANG_GRACE seconds at most) */
static int race_go;

static void *race_report_main(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&race_go, __ATOMIC_ACQUIRE))
		;
	hang_lost(5, 16.0, 1);
	return NULL;
}

int main(void)
{
	pthread_t render, takes[2], reports[2];
	unsigned index;

	reset();
	vkGetSemaphoreCounterValue = race_counter;
	vkResetCommandPool = fake_reset_pool;
	vkBeginCommandBuffer = fake_begin_commands;
	vkEndCommandBuffer = window_end_commands;
	vkQueueSubmit = window_submit;
	vk.device = (VkDevice)(uintptr_t)0x20;
	vk.timeline = (VkSemaphore)(uintptr_t)0x30;
	vk.recording = 0;
	vk.serial = 1;
	vk.hang_limit = 30.0;
	fatal_thread_ends = 1;
	assert(pthread_create(&render, NULL, race_render_main, NULL) == 0);
	for (index = 0; index < 2; index++)
		assert(pthread_create(&takes[index], NULL, race_take_main, NULL) == 0);
	usleep(100000);
	for (index = 0; index < 2; index++)
	{
		assert(pthread_create(&reports[index], NULL, race_report_main, NULL) == 0);
		pthread_detach(reports[index]);
	}
	__atomic_store_n(&race_go, 1, __ATOMIC_RELEASE);
	/* (the reporter ends its thread at host_fatal; the other is still waiting for it, the test being over before its wait is) */
	while (!__atomic_load_n(&fatals, __ATOMIC_SEQ_CST))
		usleep(1000);
	usleep(200000);
	__atomic_store_n(&race_stop, 1, __ATOMIC_RELEASE);
	pthread_join(render, NULL);
	for (index = 0; index < 2; index++)
		pthread_join(takes[index], NULL);
	assert(__atomic_load_n(&fatals, __ATOMIC_SEQ_CST) == 1);
	assert(lost_line_count("the GPU finished nothing for") == 1 && lost_line_count("the device was taken as lost") == 1);
	assert(vk.serial > 10);
	printf("hang race test: %llu submissions, one report\n", (unsigned long long)vk.serial);
	return 0;
}

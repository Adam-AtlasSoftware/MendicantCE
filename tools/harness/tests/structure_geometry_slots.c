/*
STRUCTURE_GEOMETRY_SLOTS.C (test)

The structure geometry provider's decodes (port/linux/game/structure_geometry.c),
taken from the source by test_structure_geometry_slots.py (under_test.inc): the
slots' state machine and the thread that decodes, with a decode of the
test's own (any thread, as the game's: it takes the budget, and stops once
cancelled). The highest priority asked for is decoded first; a decode asked
for now is the caller's and never the thread's; a slot waited for is
cancelled and its decode waited for, and one asked for and not begun is not
made; a bsp's unload waits for a decode that reads it where it loads; the
decodes not wanted are let go of, the oldest first, while all of them take
more than half the budget; the thread stops, its decode cancelled. Built as
well with ThreadSanitizer, the cases have no data race.
*/

#include "harness.h"
#include <pthread.h>
#include <stdint.h>
#include <time.h>

/* (structure_geometry.c's, small) */
#define MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO 8
#define MAXIMUM_STRUCTURE_GEOMETRY_BYTES 1000UL
#define csmemset memset

struct structure_geometry;
void structure_geometry_free(struct structure_geometry *geometry);

#include "under_test.inc"

/* (structure_geometry_decode.c's) */
void structure_geometry_free(struct structure_geometry *geometry)
{
	if (geometry->block)
	{
		if (geometry->release)
			geometry->release(geometry->release_context, geometry->block, geometry->block_size);
		else
			free(geometry->block);
	}
	memset(geometry, 0, sizeof(*geometry));
}

/* the test's decode: each slot's size of the budget (0: none, it fails),
whether it holds until cancelled, and what it did */
static unsigned long decode_sizes[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
static int decode_holds[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
static int decode_order[64];
static int decode_count;
static int decode_threads[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
static int decode_saw_cancel[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
static int decode_done[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
static int decode_states[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
static pthread_mutex_t decode_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t main_thread;

static void sleep_milliseconds(long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

static void test_release(void *context, void *block, size_t size)
{
	free(block);
	slots_budget_give((struct geometry_slots *)context, (unsigned long)size);
}

static void test_decode(struct geometry_slots *slots, struct geometry_slot *slot, short index)
{
	long waited;

	pthread_mutex_lock(&decode_lock);
	if (decode_count < 64)
		decode_order[decode_count] = index;
	decode_count++;
	decode_threads[index] = !pthread_equal(pthread_self(), main_thread);
	pthread_mutex_unlock(&decode_lock);
	/* (as it decodes, the slot is decoding: the thread does not take it) */
	decode_states[index] = slot_state(slots, slot);
	slot->result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
	/* (held: until cancelled, three seconds at most) */
	for (waited = 0; decode_holds[index] && waited < 3000; waited++)
	{
		if (__atomic_load_n(&slot->cancel, __ATOMIC_ACQUIRE))
		{
			slot->result = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
			break;
		}
		sleep_milliseconds(1);
	}
	if (!decode_holds[index] && decode_sizes[index] && slots_budget_take(slots, decode_sizes[index]))
	{
		slot->geometry.block = malloc(decode_sizes[index]);
		slot->geometry.block_size = decode_sizes[index];
		slot->geometry.release = test_release;
		slot->geometry.release_context = slots;
		slot->result = STRUCTURE_GEOMETRY_OK;
	}
	pthread_mutex_lock(&decode_lock);
	decode_saw_cancel[index] = slot->result == STRUCTURE_GEOMETRY_ERROR_CANCELLED;
	decode_done[index] = 1;
	pthread_mutex_unlock(&decode_lock);
}

static int decode_read(int *values, short index)
{
	int value;

	pthread_mutex_lock(&decode_lock);
	value = values[index];
	pthread_mutex_unlock(&decode_lock);
	return value;
}

static struct geometry_slots slots = { { { 0 } }, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, FALSE, 0, 0,
	test_decode };
static pthread_t thread;

static void *thread_main(void *unused)
{
	(void)unused;
	slots_decode(&slots);
	return NULL;
}

static void thread_start(void)
{
	CHECK(!pthread_create(&thread, NULL, thread_main, NULL), "no thread");
}

static void thread_stop(void)
{
	slots_stop(&slots);
	pthread_join(thread, NULL);
	pthread_mutex_lock(&slots.lock);
	slots.stopping = FALSE;
	pthread_mutex_unlock(&slots.lock);
}

/* whether a slot comes to a state within milliseconds */
static boolean state_within(short index, short state, long milliseconds)
{
	long waited;

	for (waited = 0; waited < milliseconds; waited++)
	{
		if (slot_state(&slots, &slots.slots[index]) == state)
			return TRUE;
		sleep_milliseconds(1);
	}
	return slot_state(&slots, &slots.slots[index]) == state;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	short index;

	main_thread = pthread_self();
	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
		decode_sizes[index] = 100;

	/* the thread decodes what is asked of it, the highest priority first;
	one asked for now is the caller's, which the thread never takes */
	CASE("ahead")
	{
		/* (asked for before the thread starts: the latest asked first) */
		slot_ask(&slots, 1, FALSE);
		slot_ask(&slots, 2, FALSE);
		slot_ask(&slots, 3, FALSE);
		slot_prefer(&slots, &slots.slots[1], ~0UL);
		thread_start();
		CHECK(state_within(1, _slot_ready, 2000) && state_within(2, _slot_ready, 2000) &&
			state_within(3, _slot_ready, 2000), "not decoded");
		CHECK(decode_order[0] == 1 && decode_order[1] == 3 && decode_order[2] == 2,
			"decoded %d, %d, %d: not the highest priority first", decode_order[0], decode_order[1], decode_order[2]);
		CHECK(slots_budget_used(&slots) == 300, "the budget's %lu", slots_budget_used(&slots));
		slot_ask(&slots, 4, TRUE);
		CHECK(slot_state(&slots, &slots.slots[4]) == _slot_ready && !decode_read(decode_threads, 4) &&
			decode_read(decode_states, 4) == _slot_decoding && decode_count == 4,
			"a decode asked for now not the caller's alone");
		/* (one that fails: no budget) */
		decode_sizes[5] = 0;
		slot_ask(&slots, 5, FALSE);
		CHECK(state_within(5, _slot_failed, 2000) && decode_read(decode_threads, 5), "a failed decode not failed");
		for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
			slot_empty(&slots, &slots.slots[index]);
		CHECK(slots_budget_used(&slots) == 0, "the budget not given back: %lu", slots_budget_used(&slots));
		thread_stop();
		return 0;
	}
	/* a slot waited for: its decode cancelled and waited for (it saw the
	flag); one asked for behind it and not begun, not made; emptied, the
	slot is asked for again from nothing */
	CASE("wait-cancels")
	{
		decode_holds[3] = 1;
		thread_start();
		slot_ask(&slots, 3, FALSE);
		CHECK(state_within(3, _slot_decoding, 2000), "not decoding");
		slot_ask(&slots, 6, FALSE);
		slot_wait(&slots, &slots.slots[6]);
		CHECK(slot_state(&slots, &slots.slots[6]) == _slot_empty, "one asked for and not begun still asked for");
		slot_wait(&slots, &slots.slots[3]);
		CHECK(decode_read(decode_done, 3) && decode_read(decode_saw_cancel, 3), "the decode not waited for or not cancelled");
		CHECK(slot_state(&slots, &slots.slots[3]) == _slot_failed && slots.slots[3].result == STRUCTURE_GEOMETRY_ERROR_CANCELLED,
			"a cancelled decode's state");
		slot_empty(&slots, &slots.slots[3]);
		CHECK(slot_state(&slots, &slots.slots[3]) == _slot_empty && !slots.slots[3].cancel, "not empty");
		decode_holds[3] = 0;
		slot_ask(&slots, 3, FALSE);
		CHECK(state_within(3, _slot_ready, 2000), "asked for again, not decoded");
		CHECK(decode_count == 2, "%d decodes: the one not begun was made", decode_count);
		thread_stop();
		slot_empty(&slots, &slots.slots[3]);
		return 0;
	}
	/* a bsp's unload: the decode that reads it where it loads is cancelled
	and waited for, and let go of; others go on */
	CASE("unload-waits")
	{
		decode_holds[2] = 1;
		thread_start();
		slots.slots[2].from_loaded = TRUE;
		slot_ask(&slots, 2, FALSE);
		slot_ask(&slots, 5, FALSE);
		CHECK(state_within(5, _slot_ready, 2000) && state_within(2, _slot_decoding, 2000), "not decoding");
		slots_unload(&slots);
		CHECK(decode_read(decode_done, 2) && decode_read(decode_saw_cancel, 2), "the unload did not wait for its decode");
		CHECK(slot_state(&slots, &slots.slots[2]) == _slot_empty && !slots.slots[2].from_loaded, "not let go of");
		CHECK(slot_state(&slots, &slots.slots[5]) == _slot_ready, "a decode from a copy let go of");
		thread_stop();
		slot_empty(&slots, &slots.slots[5]);
		return 0;
	}
	/* the decodes not wanted let go of, the oldest asked for first, until all
	of them take no more than half the budget; the current and the wanted
	kept; one asked for and not wanted, not made */
	CASE("let-go")
	{
		boolean wanted[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
		unsigned long sizes[7] = { 100, 150, 100, 150, 150, 150, 100 };

		memset(wanted, 0, sizeof(wanted));
		for (index = 0; index < 7; index++)
		{
			decode_sizes[index] = sizes[index];
			slot_ask(&slots, index, TRUE);
			CHECK(slot_state(&slots, &slots.slots[index]) == _slot_ready, "slot %d not ready", index);
		}
		CHECK(slots_budget_used(&slots) == 900, "the budget's %lu", slots_budget_used(&slots));
		slot_ask(&slots, 7, FALSE);
		/* (the current 6, wanted 0 and 2: 1, 3 and 4 go, the oldest first,
		until 450 of the 1000 are used; 5, the newest, is kept) */
		wanted[0] = wanted[2] = TRUE;
		slots_let_go(&slots, 6, wanted);
		CHECK(slot_state(&slots, &slots.slots[1]) == _slot_empty && slot_state(&slots, &slots.slots[3]) == _slot_empty &&
			slot_state(&slots, &slots.slots[4]) == _slot_empty, "the oldest not let go of");
		CHECK(slot_state(&slots, &slots.slots[5]) == _slot_ready, "let go of past half the budget, or the newest first");
		CHECK(slot_state(&slots, &slots.slots[0]) == _slot_ready && slot_state(&slots, &slots.slots[2]) == _slot_ready &&
			slot_state(&slots, &slots.slots[6]) == _slot_ready, "a wanted or the current one let go of");
		CHECK(slots_budget_used(&slots) == 450, "the budget's %lu after", slots_budget_used(&slots));
		CHECK(slot_state(&slots, &slots.slots[7]) == _slot_empty, "one asked for and not wanted kept asked for");
		for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
			slot_empty(&slots, &slots.slots[index]);
		return 0;
	}
	/* the current bsp's decode out of room: every other decode, ready,
	being made or asked for, stopped and let go of, the budget given back;
	with none to let go of, nothing done (no asking again for ever) */
	CASE("make-room")
	{
		decode_holds[3] = 1;
		thread_start();
		slot_ask(&slots, 1, TRUE);
		slot_ask(&slots, 2, TRUE);
		slot_ask(&slots, 3, FALSE);
		slot_ask(&slots, 5, TRUE);
		CHECK(state_within(3, _slot_decoding, 2000) && slots_budget_used(&slots) == 300, "not set up");
		CHECK(slots_make_room(&slots, 5), "nothing let go of");
		CHECK(slot_state(&slots, &slots.slots[1]) == _slot_empty && slot_state(&slots, &slots.slots[2]) == _slot_empty &&
			slot_state(&slots, &slots.slots[3]) == _slot_empty && decode_read(decode_saw_cancel, 3),
			"another decode kept, or one being made not cancelled");
		CHECK(slot_state(&slots, &slots.slots[5]) == _slot_ready && slots_budget_used(&slots) == 100,
			"the current one let go of, or the budget not given back: %lu", slots_budget_used(&slots));
		CHECK(!slots_make_room(&slots, 5), "room made again with nothing to let go of");
		thread_stop();
		slot_empty(&slots, &slots.slots[5]);
		return 0;
	}
	/* the thread stopped: its decode cancelled, the thread joined */
	CASE("stop")
	{
		decode_holds[1] = 1;
		thread_start();
		slot_ask(&slots, 1, FALSE);
		CHECK(state_within(1, _slot_decoding, 2000), "not decoding");
		thread_stop();
		CHECK(decode_read(decode_done, 1) && decode_read(decode_saw_cancel, 1), "the decode not cancelled as it stopped");
		slot_empty(&slots, &slots.slots[1]);
		return 0;
	}
	/* the game's thread asking, waiting and emptying while the thread scans
	and decodes, again and again (ThreadSanitizer's case) */
	CASE("churn")
	{
		long round;

		thread_start();
		for (round = 0; round < 300; round++)
		{
			short slot = (short)(round % MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO);
			short other = (short)((round + 3) % MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO);

			slot_wait(&slots, &slots.slots[slot]);
			slot_empty(&slots, &slots.slots[slot]);
			slot_ask(&slots, slot, (round % 7) == 0);
			slot_prefer(&slots, &slots.slots[slot], (unsigned long)round);
			if (slot_state(&slots, &slots.slots[other]) == _slot_ready)
			{
				slot_wait(&slots, &slots.slots[other]);
				slot_empty(&slots, &slots.slots[other]);
			}
		}
		thread_stop();
		for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
		{
			CHECK(slot_state(&slots, &slots.slots[index]) != _slot_decoding, "slot %d decoding after the stop", index);
			slot_empty(&slots, &slots.slots[index]);
		}
		CHECK(slots_budget_used(&slots) == 0, "the budget not given back: %lu", slots_budget_used(&slots));
		return 0;
	}
	return 2;
}

#include "diagnostic_trace.h"

#include <string.h>

static volatile unsigned int write_index;
static DiagnosticTraceEvent events[DIAGNOSTIC_TRACE_CAPACITY];
static uint32_t (*trace_clock)(void);

void diagnostic_trace_set_clock(uint32_t (*clock)(void))
{
	trace_clock = clock;
}

void diagnostic_trace_reset(void)
{
	write_index = 0;
	memset(events, 0, sizeof(events));
}

void diagnostic_trace_publish(uint8_t type, const uint8_t *data, int length)
{
	unsigned int index = __sync_fetch_and_add(&write_index, 1);
	DiagnosticTraceEvent *entry =
		&events[index % DIAGNOSTIC_TRACE_CAPACITY];
	unsigned int copy_length = length <= 0 ? 0U :
		(length > (int)sizeof(entry->data) ?
		 (unsigned int)sizeof(entry->data) : (unsigned int)length);
	entry->type = type;
	entry->length = length;
	entry->time_us = trace_clock ? trace_clock() : 0;
	if (copy_length && data)
		memcpy(entry->data, data, copy_length);
	__sync_synchronize();
	entry->sequence = index + 1;
}

const DiagnosticTraceEvent *diagnostic_trace_event(unsigned int index)
{
	return &events[index % DIAGNOSTIC_TRACE_CAPACITY];
}

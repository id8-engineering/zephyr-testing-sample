/*
 * SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Publishing: publishes the queued records on a thread of its own.
 *
 * The sample thread calls telemetry_publishing_trigger() after every sample.
 * That submits publish_work to publish_workq, and the publish thread then
 * publishes every queued record, oldest first, with
 * telemetry_publish_queued(). The publish thread has a lower
 * priority than the sample thread, so a publish that blocks does not delay
 * sampling.
 *
 * Every CONNECTION_INTERVAL_MS, the publish thread also calls
 * telemetry_maintain_connection(), so the publisher can look after its
 * connection between publishes and not only when a record is published.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <app/lib/publisher.h>
#include <app/lib/telemetry_queue.h>

#include "publishing.h"

LOG_MODULE_DECLARE(telemetry_app);

/* Stack and priority of the publish thread. The priority is lower than the
 * sample thread, so a publish that blocks does not delay sampling. The stack
 * is larger, since the MQTT publisher runs socket calls on this thread.
 */
#define PUBLISH_WORKQ_STACK_SIZE 2048
#define PUBLISH_WORKQ_PRIORITY   7

/* How often the publish thread calls telemetry_maintain_connection(). */
#define CONNECTION_INTERVAL_MS 200

static void publish_work_handler(struct k_work *work);
static void connection_work_handler(struct k_work *work);

/* Publish thread and its stack. Started by telemetry_publishing_start(). */
static struct k_work_q publish_workq;
static K_THREAD_STACK_DEFINE(publish_workq_stack, PUBLISH_WORKQ_STACK_SIZE);

/* Publishes the queued records. Runs on publish_workq thread. */
static K_WORK_DEFINE(publish_work, publish_work_handler);

/* Maintains the publisher's connection. Runs on publish_workq thread, so it
 * never runs at the same time as a publish.
 */
static K_WORK_DELAYABLE_DEFINE(connection_work, connection_work_handler);

/**
 * @brief Publish the queued records, oldest first.
 *
 * Runs on the publish_workq thread each time telemetry_publishing_trigger()
 * is called.
 *
 * If a publish fails, the record stays in the queue and publishing stops.
 * The record is tried again the next time this handler runs.
 */
static void publish_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	int err = telemetry_publish_queued();
	if (err < 0) {
		LOG_WRN("Publish failed (%d), record kept for the next try", err);
	}
}

/**
 * @brief Maintain the publisher's connection, then run again later.
 *
 * Runs on the publish_workq thread every CONNECTION_INTERVAL_MS. Work items
 * on one queue run one at a time, so while a publish is running, this waits
 * until it is done.
 */
static void connection_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	telemetry_maintain_connection();

	k_work_schedule_for_queue(&publish_workq, &connection_work, K_MSEC(CONNECTION_INTERVAL_MS));
}

int telemetry_publish_queued(void)
{
	struct telemetry_record record;
	int err;

	while (telemetry_queue_peek(&record) == 0) {
		err = telemetry_publish(&record);
		if (err < 0) {
			return err;
		}

		/* Fails with -ENOENT if the record was discarded while it was
		 * published. The next record is then still in the queue.
		 */
		(void)telemetry_queue_remove(record.seq);
	}

	return 0;
}

void telemetry_publishing_start(void)
{
	k_work_queue_start(&publish_workq, publish_workq_stack,
			   K_THREAD_STACK_SIZEOF(publish_workq_stack), PUBLISH_WORKQ_PRIORITY,
			   NULL);

	/* First run at once, so the connection is set up before the first
	 * sample.
	 */
	k_work_schedule_for_queue(&publish_workq, &connection_work, K_NO_WAIT);
}

void telemetry_publishing_trigger(void)
{
	/* Does nothing if a publish is already waiting. That publish also
	 * sends the new record.
	 */
	k_work_submit_to_queue(&publish_workq, &publish_work);
}

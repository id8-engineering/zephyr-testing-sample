/*
 * SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Unit tests for the MQTT publisher, without a running broker.
 *
 * The MQTT library and poll() are replaced by fakes below that act as the
 * broker. Each test decides how the fake broker behaves, for example
 * whether it answers a PUBLISH with a PUBACK, then publishes through
 * telemetry_publish_queued() and checks what is left in the queue.
 *
 * Time: on native_sim, tests do not run in real time. When the fake poll()
 * waits, simulated time jumps ahead at once, so timeouts and the reconnect
 * delay cost no real time.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <app/lib/telemetry_queue.h>

#include "publishing.h"

/* Included, not linked, so the tests can call its static functions and reset
 * its static state. Its Kconfig options are set in CMakeLists.txt.
 */
#include "publisher_mqtt.c"

/* Replies the fake broker has sent but mqtt_input() has not read yet. */
#define MAX_REPLIES 4

static struct mqtt_evt replies[MAX_REPLIES];
static int reply_count;

/* How the fake broker behaves and what it has seen. Reset before each test. */
static struct {
	/* Returned by mqtt_connect(). 0 = success. */
	int connect_result;
	/* Answer CONNECT with a CONNACK. */
	bool send_connack;
	/* Returned by mqtt_publish(). 0 = success. */
	int publish_result;
	/* Answer PUBLISH with a PUBACK. */
	bool send_puback;
	/* Make poll() report that the broker closed the connection. */
	bool hang_up;

	/* How many times mqtt_connect() was called. */
	int connect_count;
	/* Payload of the last PUBLISH, as a string. */
	char last_payload[TELEMETRY_JSON_MAX_LEN];
} broker;

/**
 * @brief Queue a reply from the fake broker for mqtt_input() to deliver.
 *
 * @param type       Event type, for example MQTT_EVT_PUBACK.
 * @param message_id Message ID, only used for PUBACK.
 */
static void broker_reply(enum mqtt_evt_type type, uint16_t message_id)
{
	zassert_true(reply_count < MAX_REPLIES, "Too many replies");

	replies[reply_count] = (struct mqtt_evt){
		.type = type,
		.param.puback.message_id = message_id,
	};
	reply_count++;
}

/* Fake mqtt_client_init(): clears the client like the real one. */
void mqtt_client_init(struct mqtt_client *client)
{
	memset(client, 0, sizeof(*client));
}

/* Fake inet_pton(): the address is never used, so any address is valid. */
int z_impl_zsock_inet_pton(net_sa_family_t family, const char *src, void *dst)
{
	ARG_UNUSED(family);
	ARG_UNUSED(src);
	ARG_UNUSED(dst);

	return 1;
}

/* Fake mqtt_connect(): answers with a CONNACK if the test wants one. */
int mqtt_connect(struct mqtt_client *client)
{
	ARG_UNUSED(client);

	broker.connect_count++;
	if (broker.connect_result != 0) {
		return broker.connect_result;
	}
	if (broker.send_connack) {
		broker_reply(MQTT_EVT_CONNACK, 0);
	}

	return 0;
}

/* Fake mqtt_publish(): saves the payload and answers with a PUBACK. */
int mqtt_publish(struct mqtt_client *client, const struct mqtt_publish_param *param)
{
	ARG_UNUSED(client);

	snprintf(broker.last_payload, sizeof(broker.last_payload), "%.*s",
		 (int)param->message.payload.len, param->message.payload.data);

	if (broker.publish_result != 0) {
		return broker.publish_result;
	}
	if (broker.send_puback) {
		broker_reply(MQTT_EVT_PUBACK, param->message_id);
	}

	return 0;
}

/*
 * Fake poll(): reports a hang-up if the test wants one, or data if the broker
 * has a reply waiting. Otherwise it sleeps for the timeout, like the real
 * one, so simulated time moves on.
 */
int z_impl_zvfs_poll(struct zvfs_pollfd *fds, int nfds, int poll_timeout)
{
	ARG_UNUSED(nfds);

	if (broker.hang_up) {
		fds->revents = ZSOCK_POLLHUP;
		return 1;
	}

	if (reply_count > 0) {
		fds->revents = ZSOCK_POLLIN;
		return 1;
	}

	k_msleep(poll_timeout);
	fds->revents = 0;
	return 0;
}

/* Fake mqtt_input(): delivers the oldest reply to the event handler. */
int mqtt_input(struct mqtt_client *client)
{
	struct mqtt_evt evt = replies[0];

	reply_count--;
	memmove(&replies[0], &replies[1], reply_count * sizeof(replies[0]));

	client->evt_cb(client, &evt);
	return 0;
}

/* Fake mqtt_live(): never time to ping. */
int mqtt_live(struct mqtt_client *client)
{
	ARG_UNUSED(client);

	return -EAGAIN;
}

/* Fake mqtt_abort(): drops unread replies and reports a disconnect. */
int mqtt_abort(struct mqtt_client *client)
{
	struct mqtt_evt evt = {.type = MQTT_EVT_DISCONNECT};

	reply_count = 0;
	client->evt_cb(client, &evt);
	return 0;
}

/**
 * @brief Runs before every test to start from a clean state.
 *
 * Makes the fake broker answer everything, clears the queue and resets the
 * publisher's state, so no test depends on the one before. client_init()
 * sets up broker_connection, so the functions can be tested one by one.
 *
 * @param fixture Not used.
 */
static void reset_before_each_test(void *fixture)
{
	ARG_UNUSED(fixture);

	memset(&broker, 0, sizeof(broker));
	broker.send_connack = true;
	broker.send_puback = true;
	reply_count = 0;

	state = (struct broker_state){0};
	next_connect_attempt_ms = 0;
	zassert_ok(client_init());

	telemetry_queue_reset();
}

ZTEST_SUITE(publisher_mqtt_test, NULL, NULL, reset_before_each_test, NULL, NULL);

/* JSON payload used by the tests that call publish_and_wait_for_ack(). */
#define PAYLOAD "{\"seq\":0}"

/**
 * @brief Pass one event to mqtt_evt_handler(), as the MQTT library does.
 *
 * @param type       Event type, for example MQTT_EVT_PUBACK.
 * @param result     Event result. 0 = success.
 * @param message_id Message ID, only used for PUBACK.
 */
static void handle_event(enum mqtt_evt_type type, int result, uint16_t message_id)
{
	const struct mqtt_evt evt = {
		.type = type,
		.result = result,
		.param.puback.message_id = message_id,
	};

	mqtt_evt_handler(&broker_connection, &evt);
}

/**
 * @brief Add a record with the given seq number directly to the queue.
 *
 * @param seq Seq number of the record.
 */
static void add_record(uint32_t seq)
{
	const struct telemetry_record record = {.seq = seq};

	zassert_ok(telemetry_queue_add(&record));
}

/* mqtt_evt_handler() */

/** @brief An accepted CONNACK should mark the publisher as connected. */
ZTEST(publisher_mqtt_test, test_connack_sets_connected)
{
	handle_event(MQTT_EVT_CONNACK, 0, 0);

	zassert_true(state.connected);
}

/**
 * @brief A refused CONNACK should leave the publisher disconnected.
 *
 * Result 5 is the broker's "not authorized" return code.
 */
ZTEST(publisher_mqtt_test, test_refused_connack_keeps_disconnected)
{
	handle_event(MQTT_EVT_CONNACK, 5, 0);

	zassert_false(state.connected);
}

/** @brief A DISCONNECT should mark the publisher as disconnected. */
ZTEST(publisher_mqtt_test, test_disconnect_clears_connected)
{
	state.connected = true;

	handle_event(MQTT_EVT_DISCONNECT, 0, 0);

	zassert_false(state.connected);
}

/** @brief A PUBACK with the awaited message ID should be accepted. */
ZTEST(publisher_mqtt_test, test_matching_puback_sets_received)
{
	state.awaiting_message_id = 42;

	handle_event(MQTT_EVT_PUBACK, 0, 42);

	zassert_true(state.puback_received);
}

/**
 * @brief A PUBACK with another message ID should be ignored.
 *
 * Otherwise a late or unrelated PUBACK could remove a record the broker has
 * not acknowledged.
 */
ZTEST(publisher_mqtt_test, test_unexpected_puback_is_ignored)
{
	state.awaiting_message_id = 42;

	handle_event(MQTT_EVT_PUBACK, 0, 43);

	zassert_false(state.puback_received);
}

/* process_input() */

/** @brief A reply from the broker should reach the event handler. */
ZTEST(publisher_mqtt_test, test_process_input_delivers_reply)
{
	broker_reply(MQTT_EVT_CONNACK, 0);

	process_input(POLL_INTERVAL_MS);

	zassert_true(state.connected);
}

/** @brief No reply before the timeout is not an error. */
ZTEST(publisher_mqtt_test, test_process_input_timeout_returns_0)
{
	zassert_ok(process_input(POLL_INTERVAL_MS));
}

/** @brief A connection closed by the broker should be reported as lost. */
ZTEST(publisher_mqtt_test, test_process_input_hang_up_returns_enotconn)
{
	broker.hang_up = true;

	zassert_equal(process_input(POLL_INTERVAL_MS), -ENOTCONN);
}

/* ensure_connected() */

/** @brief A broker that answers with CONNACK should be connected to. */
ZTEST(publisher_mqtt_test, test_ensure_connected_connects)
{
	zassert_ok(ensure_connected());
}

/** @brief An existing connection should be kept, not opened again. */
ZTEST(publisher_mqtt_test, test_ensure_connected_keeps_connection)
{
	state.connected = true;

	ensure_connected();

	zassert_equal(broker.connect_count, 0);
}

/** @brief No CONNACK in time should give up on the attempt. */
ZTEST(publisher_mqtt_test, test_ensure_connected_without_connack_times_out)
{
	broker.send_connack = false;

	zassert_equal(ensure_connected(), -ETIMEDOUT);
}

/** @brief A new attempt right after a failed one should wait for the delay. */
ZTEST(publisher_mqtt_test, test_ensure_connected_waits_for_delay)
{
	broker.connect_result = -ECONNREFUSED;
	ensure_connected();

	zassert_equal(ensure_connected(), -EAGAIN);
}

/**
 * @brief A new attempt should be made once the delay has passed.
 *
 * k_msleep() moves simulated time on, so the test does not wait for real.
 */
ZTEST(publisher_mqtt_test, test_ensure_connected_retries_after_delay)
{
	broker.connect_result = -ECONNREFUSED;
	ensure_connected();
	k_msleep(CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS);

	ensure_connected();

	zassert_equal(broker.connect_count, 2);
}

/* publish_and_wait_for_ack() */

/** @brief A matching PUBACK should count as published. */
ZTEST(publisher_mqtt_test, test_publish_with_puback_returns_0)
{
	zassert_ok(publish_and_wait_for_ack(PAYLOAD, strlen(PAYLOAD)));
}

/** @brief No PUBACK in time should not count as published. */
ZTEST(publisher_mqtt_test, test_publish_without_puback_times_out)
{
	broker.send_puback = false;

	zassert_equal(publish_and_wait_for_ack(PAYLOAD, strlen(PAYLOAD)), -ETIMEDOUT);
}

/** @brief An error from mqtt_publish() should be returned. */
ZTEST(publisher_mqtt_test, test_publish_returns_publish_error)
{
	broker.publish_result = -EIO;

	zassert_equal(publish_and_wait_for_ack(PAYLOAD, strlen(PAYLOAD)), -EIO);
}

/* telemetry_publish() */

/** @brief A NULL record should be rejected. */
ZTEST(publisher_mqtt_test, test_publish_null_returns_einval)
{
	zassert_equal(telemetry_publish(NULL), -EINVAL);
}

/* Records in the queue, published with telemetry_publish_queued() */

/** @brief A record should stay in the queue until its PUBACK arrives. */
ZTEST(publisher_mqtt_test, test_record_retained_without_puback)
{
	broker.send_puback = false;
	add_record(7);

	telemetry_publish_queued();

	zassert_equal(telemetry_queue_count(), 1);
}

/** @brief A matching PUBACK should remove the record from the queue. */
ZTEST(publisher_mqtt_test, test_matching_puback_removes_record)
{
	add_record(7);

	telemetry_publish_queued();

	zassert_equal(telemetry_queue_count(), 0);
}

/** @brief A record should stay in the queue if mqtt_publish() fails. */
ZTEST(publisher_mqtt_test, test_record_retained_on_publish_failure)
{
	broker.publish_result = -EIO;
	add_record(7);

	telemetry_publish_queued();

	zassert_equal(telemetry_queue_count(), 1);
}

/** @brief A record should stay in the queue if the connection is lost. */
ZTEST(publisher_mqtt_test, test_record_retained_on_disconnect)
{
	broker.hang_up = true;
	add_record(7);

	telemetry_publish_queued();

	zassert_equal(telemetry_queue_count(), 1);
}

/**
 * @brief After reconnecting, publishing should resume with the oldest record.
 *
 * The broker is down for the first publish, so both records stay queued.
 * Once it is back and the delay has passed, the first record published
 * should be the oldest. The broker does not answer it, so publishing stops
 * there and last_payload holds the first record sent.
 */
ZTEST(publisher_mqtt_test, test_reconnect_resumes_with_oldest_record)
{
	broker.connect_result = -ECONNREFUSED;
	add_record(1);
	add_record(2);
	telemetry_publish_queued();

	broker.connect_result = 0;
	broker.send_puback = false;
	k_msleep(CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS);
	telemetry_publish_queued();

	zassert_not_null(strstr(broker.last_payload, "\"seq\":1"));
}

/*
 * SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Unit tests for the MQTT publisher, without a running broker.
 *
 * The MQTT library and poll() are replaced by fakes below that act as the
 * broker. Each test decides how the fake broker behaves, for example
 * whether it answers a PUBLISH with a PUBACK, then calls one function of the
 * publisher, or publishes the queue, and checks one result.
 *
 * Time: on native_sim, tests do not run in real time. When the fake poll()
 * waits, simulated time jumps ahead at once, so timeouts and the reconnect
 * delay cost no real time.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <app/lib/telemetry_queue.h>

#include "publishing.h"

#include "publisher_mqtt.c"

/** @brief What the fake mqtt_connect() returns. 0 = success. */
static int connect_result;

/** @brief Whether the fake broker answers CONNECT with a CONNACK. */
static bool send_connack;

/** @brief What the fake mqtt_publish() returns. 0 = success. */
static int publish_result;

/** @brief Whether the fake broker answers PUBLISH with a PUBACK. */
static bool send_puback;

/** @brief Whether the fake broker answers with a PUBACK for another message ID. */
static bool wrong_puback_id;

/** @brief Whether the fake poll() reports that the broker closed the connection. */
static bool hang_up;

/** @brief Whether the fake poll() itself fails. */
static bool poll_fails;

/** @brief How many times the fake mqtt_connect() has been called. */
static int connect_count;

/** @brief JSON of the last PUBLISH. */
static char last_payload[TELEMETRY_JSON_MAX_LEN];

/** @brief Topic of the last PUBLISH. */
static char last_topic[64];

/** @brief QoS of the last PUBLISH. */
static uint8_t last_qos;

/** @brief Message ID of the last PUBLISH. */
static uint16_t last_message_id;

/** @brief Reply from the fake broker that mqtt_input() has not read yet. */
static struct mqtt_evt reply;

/** @brief Whether a reply is waiting to be read. */
static bool reply_waiting;

/**
 * @brief Let the fake broker send a reply.
 *
 * The reply waits until mqtt_input() reads it, like data in a socket.
 *
 * @param type       Event type, for example MQTT_EVT_PUBACK.
 * @param message_id Message ID, only used for PUBACK.
 */
static void broker_reply(enum mqtt_evt_type type, uint16_t message_id)
{
	reply = (struct mqtt_evt){
		.type = type,
		.param.puback.message_id = message_id,
	};
	reply_waiting = true;
}

/**
 * @brief Fake mqtt_client_init(), used instead of the real one.
 *
 * Clears the client like the real one, so every connect attempt starts from
 * a clean struct.
 *
 * @param client The client to clear.
 */
void mqtt_client_init(struct mqtt_client *client)
{
	memset(client, 0, sizeof(*client));
}

/**
 * @brief Fake inet_pton(), used instead of the real one.
 *
 * The address is never used, so any address is valid. zsock_inet_pton() is a
 * system call, so the function that is linked in is called
 * z_impl_zsock_inet_pton().
 *
 * @param family Not used.
 * @param src    Not used.
 * @param dst    Not used.
 *
 * @return 1, which means the address is valid.
 */
int z_impl_zsock_inet_pton(net_sa_family_t family, const char *src, void *dst)
{
	ARG_UNUSED(family);
	ARG_UNUSED(src);
	ARG_UNUSED(dst);

	return 1;
}

/**
 * @brief Fake mqtt_connect(), used instead of the real one.
 *
 * Counts the calls and answers with a CONNACK if connect_result is 0 and
 * send_connack is set, so a test can make connecting fail or let the broker
 * stay silent.
 *
 * @param client Not used.
 *
 * @return connect_result
 */
int mqtt_connect(struct mqtt_client *client)
{
	ARG_UNUSED(client);

	connect_count++;
	if (connect_result == 0 && send_connack) {
		broker_reply(MQTT_EVT_CONNACK, 0);
	}

	return connect_result;
}

/**
 * @brief Fake mqtt_publish(), used instead of the real one.
 *
 * Saves the JSON, topic, QoS and message ID of the PUBLISH. Answers with a
 * PUBACK if publish_result is 0 and send_puback is set, for another message
 * ID if wrong_puback_id is set.
 *
 * @param client Not used.
 * @param src    The PUBLISH to send.
 *
 * @return publish_result
 */
int mqtt_publish(struct mqtt_client *client, const struct mqtt_publish_param *src)
{
	ARG_UNUSED(client);

	memcpy(last_payload, src->message.payload.data, src->message.payload.len);
	last_payload[src->message.payload.len] = '\0';
	memcpy(last_topic, src->message.topic.topic.utf8, src->message.topic.topic.size);
	last_topic[src->message.topic.topic.size] = '\0';
	last_qos = src->message.topic.qos;
	last_message_id = src->message_id;

	if (publish_result == 0 && send_puback) {
		broker_reply(MQTT_EVT_PUBACK, src->message_id + (wrong_puback_id ? 1 : 0));
	}

	return publish_result;
}

/**
 * @brief Fake poll(), used instead of the real one.
 *
 * Fails if poll_fails is set, reports a hang-up if hang_up is set, or data
 * if a reply is waiting. Otherwise it sleeps for the timeout like the real
 * one, so simulated time moves on. zsock_poll() calls the system call
 * zvfs_poll(), so the function that is linked in is called
 * z_impl_zvfs_poll().
 *
 * @param dst          The socket to watch. Its revents is written.
 * @param nfds         Not used, always 1.
 * @param poll_timeout How long to sleep if nothing has arrived.
 *
 * @return 1 if something is reported, 0 on timeout, -1 on failure.
 */
int z_impl_zvfs_poll(struct zvfs_pollfd *dst, int nfds, int poll_timeout)
{
	ARG_UNUSED(nfds);

	if (poll_fails) {
		errno = EIO;
		return -1;
	}

	if (hang_up) {
		dst->revents = ZSOCK_POLLHUP;
		return 1;
	}

	if (reply_waiting) {
		dst->revents = ZSOCK_POLLIN;
		return 1;
	}

	k_msleep(poll_timeout);
	dst->revents = 0;
	return 0;
}

/**
 * @brief Fake mqtt_input(), used instead of the real one.
 *
 * Passes the waiting reply to the event handler, like the real one does
 * with a packet read from the socket.
 *
 * @param client The client whose event handler gets the reply.
 *
 * @return 0
 */
int mqtt_input(struct mqtt_client *client)
{
	reply_waiting = false;
	client->evt_cb(client, &reply);

	return 0;
}

/**
 * @brief Fake mqtt_live(), used instead of the real one.
 *
 * The real one sends a PINGREQ when the keep-alive time has passed. The
 * tests do not test keep-alive, and a PINGRESP from the fake broker could
 * overwrite a CONNACK or PUBACK waiting in reply. So it is never time to
 * ping, and process_input() carries on as if nothing happened.
 *
 * @param client Not used.
 *
 * @return -EAGAIN, which means it is never time to send a PINGREQ.
 */
int mqtt_live(struct mqtt_client *client)
{
	ARG_UNUSED(client);

	return -EAGAIN;
}

/**
 * @brief Fake mqtt_abort(), used instead of the real one.
 *
 * Drops the waiting reply, like closing the socket does, and reports a
 * disconnect to the event handler like the real one.
 *
 * @param client The client whose event handler gets the disconnect.
 *
 * @return 0
 */
int mqtt_abort(struct mqtt_client *client)
{
	const struct mqtt_evt disconnect = {.type = MQTT_EVT_DISCONNECT};

	reply_waiting = false;
	client->evt_cb(client, &disconnect);

	return 0;
}

/**
 * @brief Runs before every test to start from a clean state.
 *
 * The fake broker, the queue and the publisher's state are shared by all
 * tests, so whatever the test before leaves behind will show up in the next
 * test. This function makes the fake broker answer everything, clears the
 * queue and resets the publisher's state. client_init() sets up
 * broker_connection, so the functions can be tested one by one.
 *
 * @param fixture Test data from setup. Not used here since setup is NULL.
 */
static void reset_before_each_test(void *fixture)
{
	ARG_UNUSED(fixture);

	connect_result = 0;
	send_connack = true;
	publish_result = 0;
	send_puback = true;
	wrong_puback_id = false;
	hang_up = false;
	poll_fails = false;
	connect_count = 0;
	last_payload[0] = '\0';
	last_topic[0] = '\0';
	last_qos = 0;
	last_message_id = 0;
	reply_waiting = false;

	state = (struct broker_state){0};
	next_connect_attempt_ms = 0;
	message_id = 0;
	zassert_ok(client_init());

	telemetry_queue_reset();
}

/**
 * @brief ZTEST_SUITE(name, predicate, setup, before, after, teardown)
 *
 * @param name      Suite name, used by every ZTEST() below.
 * @param predicate Decides if the suite runs, NULL = always.
 * @param setup     Runs once before all tests.
 * @param before    Runs before each test, resets the fake broker and the queue.
 * @param after     Runs after each test.
 * @param teardown  Runs once after all tests.
 */
ZTEST_SUITE(publisher_mqtt_test, NULL, NULL, reset_before_each_test, NULL, NULL);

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

/**
 * @brief An accepted CONNACK should mark the publisher as connected.
 *
 * Result 0 means the broker accepted the connection.
 */
ZTEST(publisher_mqtt_test, test_evt_handler_connack_sets_connected)
{
	handle_event(MQTT_EVT_CONNACK, 0, 0);

	zassert_true(state.connected);
}

/**
 * @brief A refused CONNACK should leave the publisher disconnected.
 *
 * Result 5 is the broker's "not authorized" return code.
 */
ZTEST(publisher_mqtt_test, test_evt_handler_refused_connack_keeps_disconnected)
{
	handle_event(MQTT_EVT_CONNACK, 5, 0);

	zassert_false(state.connected);
}

/**
 * @brief A DISCONNECT should mark the publisher as disconnected.
 *
 * The publisher starts connected, so the next publish has to connect again.
 */
ZTEST(publisher_mqtt_test, test_evt_handler_disconnect_clears_connected)
{
	state.connected = true;

	handle_event(MQTT_EVT_DISCONNECT, 0, 0);

	zassert_false(state.connected);
}

/**
 * @brief A PUBACK with the awaited message ID should be accepted.
 *
 * The publisher waits for message ID 42 and the PUBACK is for 42.
 */
ZTEST(publisher_mqtt_test, test_evt_handler_matching_puback_sets_received)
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
ZTEST(publisher_mqtt_test, test_evt_handler_unexpected_puback_is_ignored)
{
	state.awaiting_message_id = 42;

	handle_event(MQTT_EVT_PUBACK, 0, 43);

	zassert_false(state.puback_received);
}

/**
 * @brief A PUBACK with an error result should be ignored.
 *
 * The message ID matches, but the library reports an error, so the broker
 * has not acknowledged the record.
 */
ZTEST(publisher_mqtt_test, test_evt_handler_puback_error_is_ignored)
{
	state.awaiting_message_id = 42;

	handle_event(MQTT_EVT_PUBACK, -EIO, 42);

	zassert_false(state.puback_received);
}

/* process_input() */

/**
 * @brief A connection closed by the broker should be reported as lost.
 *
 * The fake poll() reports POLLHUP, so process_input() should return
 * -ENOTCONN and mark the publisher as disconnected.
 */
ZTEST(publisher_mqtt_test, test_process_input_hang_up_returns_enotconn)
{
	state.connected = true;
	hang_up = true;

	zassert_equal(process_input(POLL_INTERVAL_MS), -ENOTCONN);

	zassert_false(state.connected);
}

/**
 * @brief A failing poll() should be reported as a lost connection.
 *
 * The socket can no longer be trusted, so process_input() should close it,
 * return -ENOTCONN and mark the publisher as disconnected.
 */
ZTEST(publisher_mqtt_test, test_process_input_poll_failure_returns_enotconn)
{
	state.connected = true;
	poll_fails = true;

	zassert_equal(process_input(POLL_INTERVAL_MS), -ENOTCONN);

	zassert_false(state.connected);
}

/* ensure_connected() */

/**
 * @brief An existing connection should be kept, not opened again.
 *
 * The publisher is already connected, so mqtt_connect() should not be
 * called.
 */
ZTEST(publisher_mqtt_test, test_ensure_connected_keeps_connection)
{
	state.connected = true;

	zassert_ok(ensure_connected());

	zassert_equal(connect_count, 0);
}

/**
 * @brief No CONNACK in time should give up on the attempt.
 *
 * The fake broker accepts the TCP connection but never sends a CONNACK.
 */
ZTEST(publisher_mqtt_test, test_ensure_connected_without_connack_returns_etimedout)
{
	send_connack = false;

	zassert_equal(ensure_connected(), -ETIMEDOUT);
}

/**
 * @brief A new attempt right after a failed one should wait for the delay.
 *
 * The broker is down, so the first attempt fails. The second attempt comes
 * before the reconnect delay has passed, so it should not be made.
 */
ZTEST(publisher_mqtt_test, test_ensure_connected_waits_for_delay)
{
	connect_result = -ECONNREFUSED;
	zassert_equal(ensure_connected(), -ECONNREFUSED);

	zassert_equal(ensure_connected(), -EAGAIN);

	zassert_equal(connect_count, 1);
}

/**
 * @brief A new attempt should be made once the delay has passed.
 *
 * k_msleep() moves simulated time on, so the test does not wait for real.
 */
ZTEST(publisher_mqtt_test, test_ensure_connected_retries_after_delay)
{
	connect_result = -ECONNREFUSED;
	zassert_equal(ensure_connected(), -ECONNREFUSED);
	k_msleep(CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS);

	zassert_equal(ensure_connected(), -ECONNREFUSED);

	zassert_equal(connect_count, 2);
}

/* telemetry_maintain_connection() */

/**
 * @brief Without a connection, it should connect.
 *
 * The fake broker answers with a CONNACK, so the publisher should be
 * connected afterwards, without any record being published.
 */
ZTEST(publisher_mqtt_test, test_maintain_connection_connects)
{
	telemetry_maintain_connection();

	zassert_true(state.connected);
	zassert_equal(connect_count, 1);
}

/**
 * @brief A broker that is down should not be retried before the delay.
 *
 * It is called every 200 ms, so without the delay a broker that is down
 * would be retried five times a second.
 */
ZTEST(publisher_mqtt_test, test_maintain_connection_waits_for_delay)
{
	connect_result = -ECONNREFUSED;
	telemetry_maintain_connection();

	telemetry_maintain_connection();

	zassert_equal(connect_count, 1);
}

/**
 * @brief A quiet connection should be kept.
 *
 * Nothing has arrived from the broker, so the publisher should stay
 * connected and not connect again.
 */
ZTEST(publisher_mqtt_test, test_maintain_connection_keeps_quiet_connection)
{
	state.connected = true;

	telemetry_maintain_connection();

	zassert_true(state.connected);
	zassert_equal(connect_count, 0);
}

/**
 * @brief Data from the broker should be read without a publish.
 *
 * The broker sends a DISCONNECT while nothing is published, so the
 * publisher should notice it at once and be disconnected.
 */
ZTEST(publisher_mqtt_test, test_maintain_connection_reads_broker_data)
{
	state.connected = true;
	broker_reply(MQTT_EVT_DISCONNECT, 0);

	telemetry_maintain_connection();

	zassert_false(state.connected);
}

/**
 * @brief A connection closed by the broker should be noticed without a
 * publish.
 *
 * The fake poll() reports POLLHUP, so the publisher should be disconnected
 * and connect again on the next call.
 */
ZTEST(publisher_mqtt_test, test_maintain_connection_notices_hang_up)
{
	state.connected = true;
	hang_up = true;

	telemetry_maintain_connection();

	zassert_false(state.connected);
}

/* telemetry_publish() */

/**
 * @brief Publishing NULL should return -EINVAL.
 *
 * The record is checked before the network is used, so no connect attempt
 * should be made.
 */
ZTEST(publisher_mqtt_test, test_publish_null_returns_einval)
{
	zassert_equal(telemetry_publish(NULL), -EINVAL);

	zassert_equal(connect_count, 0);
}

/**
 * @brief A record should be published as JSON.
 *
 * The payload of the PUBLISH should be exactly what the encoder produces
 * for the record.
 */
ZTEST(publisher_mqtt_test, test_publish_sends_record_as_json)
{
	const struct telemetry_record record = {
		.seq = 56,
		.uptime_ms = 1000,
		.temperature_mc = 21500,
		.humidity_mpct = 45000,
	};

	zassert_ok(telemetry_publish(&record));

	zassert_str_equal(
		last_payload,
		"{\"seq\":56,\"uptime_ms\":1000,\"temperature_mc\":21500,\"humidity_mpct\":45000}");
}

/**
 * @brief A record should be published with QoS 1 to the configured topic.
 *
 * QoS 1 is what makes the broker answer with a PUBACK.
 */
ZTEST(publisher_mqtt_test, test_publish_uses_qos_1_and_topic)
{
	const struct telemetry_record record = {.seq = 0};

	zassert_ok(telemetry_publish(&record));

	zassert_equal(last_qos, MQTT_QOS_1_AT_LEAST_ONCE);
	zassert_str_equal(last_topic, CONFIG_TELEMETRY_MQTT_TOPIC);
}

/**
 * @brief The message ID should skip 0 when it wraps around.
 *
 * MQTT does not allow message ID 0, so the PUBLISH after ID 65535 should
 * have ID 1.
 */
ZTEST(publisher_mqtt_test, test_publish_skips_message_id_0)
{
	const struct telemetry_record record = {.seq = 0};

	message_id = UINT16_MAX;

	zassert_ok(telemetry_publish(&record));

	zassert_equal(last_message_id, 1);
}

/* Records in the queue, published with telemetry_publish_queued() */

/**
 * @brief A record should stay in the queue until its PUBACK arrives.
 *
 * The fake broker never answers the PUBLISH, so the publisher gives up
 * after the acknowledgement timeout and the record should still be queued.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_without_puback_keeps_record)
{
	send_puback = false;
	add_record(7);

	zassert_equal(telemetry_publish_queued(), -ETIMEDOUT);

	zassert_equal(telemetry_queue_count(), 1U);
}

/**
 * @brief A matching PUBACK should remove the record from the queue.
 *
 * The fake broker answers the PUBLISH with a PUBACK for the same message
 * ID, so the queue should be empty afterwards.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_matching_puback_removes_record)
{
	add_record(7);

	zassert_ok(telemetry_publish_queued());

	zassert_equal(telemetry_queue_count(), 0U);
}

/**
 * @brief A PUBACK for another message ID should not remove the record.
 *
 * The fake broker answers with a PUBACK for the wrong message ID, so the
 * publisher keeps waiting until the timeout and the record should still be
 * queued.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_unexpected_puback_keeps_record)
{
	wrong_puback_id = true;
	add_record(7);

	zassert_equal(telemetry_publish_queued(), -ETIMEDOUT);

	zassert_equal(telemetry_queue_count(), 1U);
}

/**
 * @brief A record should stay in the queue if mqtt_publish() fails.
 *
 * The PUBLISH was never sent, so the record should be tried again later.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_publish_failure_keeps_record)
{
	publish_result = -EIO;
	add_record(7);

	zassert_equal(telemetry_publish_queued(), -EIO);

	zassert_equal(telemetry_queue_count(), 1U);
}

/**
 * @brief A record should stay in the queue if the connection is lost.
 *
 * The fake poll() reports that the broker closed the connection, so the
 * record should be tried again on a new connection.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_disconnect_keeps_record)
{
	hang_up = true;
	add_record(7);

	zassert_equal(telemetry_publish_queued(), -ENOTCONN);

	zassert_equal(telemetry_queue_count(), 1U);
}

/**
 * @brief After reconnecting, publishing should resume with the oldest record.
 *
 * The broker is down for the first publish, so both records stay queued.
 * Once it is back and the delay has passed, the first record published
 * should be the oldest. The broker does not answer it, so publishing stops
 * there and last_payload holds the first record sent. add_record() only
 * sets the seq number, so the other fields are 0.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_after_reconnect_sends_oldest_first)
{
	connect_result = -ECONNREFUSED;
	add_record(1);
	add_record(2);
	zassert_equal(telemetry_publish_queued(), -ECONNREFUSED);

	connect_result = 0;
	send_puback = false;
	k_msleep(CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS);
	zassert_equal(telemetry_publish_queued(), -ETIMEDOUT);

	zassert_str_equal(last_payload,
			  "{\"seq\":1,\"uptime_ms\":0,\"temperature_mc\":0,\"humidity_mpct\":0}");
}

/**
 * @brief After reconnecting, every buffered record should be published.
 *
 * The broker is down for the first publish, so both records stay queued.
 * Once it is back and the delay has passed, both should be published and
 * the queue should be empty.
 */
ZTEST(publisher_mqtt_test, test_publish_queued_after_reconnect_empties_queue)
{
	connect_result = -ECONNREFUSED;
	add_record(1);
	add_record(2);
	zassert_equal(telemetry_publish_queued(), -ECONNREFUSED);

	connect_result = 0;
	k_msleep(CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS);

	zassert_ok(telemetry_publish_queued());

	zassert_equal(telemetry_queue_count(), 0U);
}

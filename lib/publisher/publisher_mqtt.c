/*
 * SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * MQTT publisher: publishes telemetry records as JSON to an MQTT broker with
 * QoS 1.
 *
 * telemetry_publish() connects to the broker if needed, publishes the record
 * and waits for the matching PUBACK. It returns 0 only then, so publishing.c
 * keeps a record that is not acknowledged in the queue and publishes it
 * again later. A conversation with the broker has four phases:
 *
 *   1. Connect            open a TCP connection to the broker
 *   2. CONNECT & CONNACK  send CONNECT, receive CONNACK
 *   3. Publish            send PUBLISH, receive PUBACK with the same message ID
 *   4. Keep alive         send PINGREQ when idle, receive PINGRESP
 *
 * The broker's replies do not come back as return values. They arrive later
 * on the socket, and mqtt_input() reports them to mqtt_evt_handler().
 *
 * Between publishes, telemetry_maintain_connection() looks after the
 * connection: it reconnects, reads the socket and sends PINGREQ in time.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/mqtt.h>
#include <zephyr/net/socket.h>

#include <app/lib/publisher.h>

LOG_MODULE_REGISTER(publisher_mqtt, LOG_LEVEL_INF);

/* How long each process_input() call waits for a reply before the loop
 * checks the timeout again. poll() returns as soon as data arrives.
 */
#define POLL_INTERVAL_MS 100

/* How long to wait for CONNACK after connecting and for PUBACK after
 * publishing. If it expires, the record stays in the queue and is published
 * again later.
 */
#define ACK_TIMEOUT_MS 2000

/* Size of each of the receive and transmit buffers of the MQTT client. */
#define MQTT_BUFFER_SIZE 256

/**
 * @brief Connection to the broker.
 *
 * Holds everything the MQTT library needs: where the broker is, the client
 * ID, the buffers, the event handler and the library's own state such as
 * the socket. Every MQTT call takes only a pointer to it, and the library
 * keeps using it between calls.
 */
static struct mqtt_client broker_connection;

/* Broker IPv4 address and port. broker_connection only points to it. */
static struct net_sockaddr_in broker_address;

/* Buffers the MQTT library decodes received packets in and builds packets
 * to send in.
 */
static uint8_t rx_buf[MQTT_BUFFER_SIZE];
static uint8_t tx_buf[MQTT_BUFFER_SIZE];

/**
 * @brief What we know about the broker from its replies.
 *
 * Written by mqtt_evt_handler(), read by ensure_connected() and
 * publish_and_wait_for_ack().
 */
struct broker_state {
	/* True while connected to the broker. */
	bool connected;
	/* Message ID of the PUBLISH we are waiting for a PUBACK for. */
	uint16_t awaiting_message_id;
	/* Set when the PUBACK for awaiting_message_id arrives. */
	bool puback_received;
};

static struct broker_state state;

/* Uptime when the next connect attempt is allowed. Starts at 0, so the first
 * attempt goes ahead at once.
 */
static int64_t next_connect_attempt_ms;

/* Message ID of the last PUBLISH. MQTT does not allow ID 0, so it is skipped
 * when the counter wraps around.
 */
static uint16_t message_id;

/**
 * @brief Update state from an event reported by the MQTT library.
 *
 * Called from inside mqtt_input() and mqtt_abort(). A PUBACK only counts if
 * its message ID matches state.awaiting_message_id, so an unexpected PUBACK
 * can never remove the wrong record. DISCONNECT is also reported by the
 * library itself when the socket fails.
 */
static void mqtt_evt_handler(struct mqtt_client *const client, const struct mqtt_evt *src)
{
	ARG_UNUSED(client);

	switch (src->type) {
	case MQTT_EVT_CONNACK:
		if (src->result != 0) {
			LOG_ERR("Broker refused connection (%d)", src->result);
			break;
		}
		state.connected = true;
		LOG_INF("Connected to broker");
		break;

	case MQTT_EVT_DISCONNECT:
		state.connected = false;
		LOG_WRN("Disconnected from broker (%d)", src->result);
		break;

	case MQTT_EVT_PUBACK:
		if (src->result != 0) {
			LOG_ERR("PUBACK error (%d)", src->result);
			break;
		}
		if (src->param.puback.message_id != state.awaiting_message_id) {
			LOG_WRN("Ignoring PUBACK with unexpected message ID %u (awaiting %u)",
				src->param.puback.message_id, state.awaiting_message_id);
			break;
		}
		state.puback_received = true;
		LOG_DBG("PUBACK received for message ID %u", src->param.puback.message_id);
		break;

	default:
		/* PINGRESP and others need no action. */
		break;
	}
}

/**
 * @brief Set up broker_connection and broker_address from Kconfig.
 *
 * mqtt_connect() only gets &broker_connection, so everything the library
 * needs must be filled in first. Called before every connect attempt, so
 * each attempt starts from a clean struct.
 */
static int client_init(void)
{
	/* Clears broker_connection and sets the library's defaults, such as
	 * keep-alive. Must come first, since it overwrites every field set below.
	 */
	mqtt_client_init(&broker_connection);

	broker_address.sin_family = NET_AF_INET;
	broker_address.sin_port = net_htons(CONFIG_TELEMETRY_MQTT_BROKER_PORT);
	if (zsock_inet_pton(NET_AF_INET, CONFIG_TELEMETRY_MQTT_BROKER_ADDR,
			    &broker_address.sin_addr) != 1) {
		LOG_ERR("Invalid broker address: %s", CONFIG_TELEMETRY_MQTT_BROKER_ADDR);
		return -EINVAL;
	}

	broker_connection.broker = &broker_address;
	broker_connection.evt_cb = mqtt_evt_handler;
	/* The Kconfig option is a string literal, such as "zts-device". The
	 * library stores strings as a pointer to bytes plus a length, since MQTT
	 * sends them that way, without a terminating '\0'.
	 *
	 * The cast only changes the pointer type from
	 * char * to uint8_t * to avoid NUL TERMINATOR.
	 */
	broker_connection.client_id.utf8 = (uint8_t *)CONFIG_TELEMETRY_MQTT_CLIENT_ID;
	broker_connection.client_id.size = strlen(CONFIG_TELEMETRY_MQTT_CLIENT_ID);
	broker_connection.protocol_version = MQTT_VERSION_3_1_1;
	broker_connection.transport.type = MQTT_TRANSPORT_NON_SECURE;

	broker_connection.rx_buf = rx_buf;
	broker_connection.rx_buf_size = sizeof(rx_buf);
	broker_connection.tx_buf = tx_buf;
	broker_connection.tx_buf_size = sizeof(tx_buf);

	return 0;
}

/**
 * @brief Wait for data from the broker and let the library process it.
 *
 * Waits at most timeout_ms for data on the socket. If data arrives,
 * mqtt_input() reads one packet and calls mqtt_evt_handler(), which updates
 * state. The caller looks at state afterwards to see what arrived. Then
 * mqtt_live() sends a PINGREQ if it is time, so keep-alive only works if
 * this is called more often than the keep-alive time.
 * telemetry_maintain_connection() calls it regularly for that.
 *
 * Returns 0 while the connection is alive, whether data arrived or not, and
 * -ENOTCONN when it is lost.
 */
static int process_input(int timeout_ms)
{
	struct zsock_pollfd fds = {
		.fd = broker_connection.transport.tcp.sock,
		.events = ZSOCK_POLLIN,
	};

	/* 0 on timeout is not an error: nothing has arrived yet. */
	int err = zsock_poll(&fds, 1, timeout_ms);
	if (err < 0) {
		/* The socket can no longer be trusted. Close it, so the next
		 * publish connects again.
		 */
		LOG_ERR("poll failed (%d)", -errno);
		mqtt_abort(&broker_connection);
		return -ENOTCONN;
	}

	if (err > 0) {
		/* Error flags are reported even though only POLLIN is asked
		 * for.
		 */
		const char *reason = NULL;

		if (fds.revents & ZSOCK_POLLHUP) {
			reason = "POLLHUP (closed by broker)";
		} else if (fds.revents & ZSOCK_POLLERR) {
			reason = "POLLERR (socket error)";
		} else if (fds.revents & ZSOCK_POLLNVAL) {
			reason = "POLLNVAL (invalid socket)";
		} else if (!(fds.revents & ZSOCK_POLLIN)) {
			LOG_WRN("Unknown poll events 0x%x", fds.revents);
		}

		/* mqtt_abort() closes the socket and resets the library, so the
		 * next connect starts clean. It also reports MQTT_EVT_DISCONNECT,
		 * which clears state.connected.
		 */
		if (reason != NULL) {
			LOG_WRN("Connection to broker lost: %s", reason);
			mqtt_abort(&broker_connection);
			return -ENOTCONN;
		}

		if (fds.revents & ZSOCK_POLLIN) {
			err = mqtt_input(&broker_connection);
			if (err < 0) {
				/* The library has closed the socket and
				 * reported MQTT_EVT_DISCONNECT to the handler.
				 */
				LOG_WRN("Receiving from broker failed (%d)", err);
				return -ENOTCONN;
			}
		}
	}

	/* Runs even after a timeout, since a quiet connection is exactly when
	 * the broker needs a PINGREQ. -EAGAIN means it was not time yet.
	 */
	err = mqtt_live(&broker_connection);
	if (err < 0 && err != -EAGAIN) {
		LOG_ERR("Keep-alive failed (%d)", err);
		return -ENOTCONN;
	}

	return 0;
}

/**
 * @brief Connect to the broker unless already connected (phases 1 and 2).
 *
 * Every publish and every telemetry_maintain_connection() call this first,
 * so the publisher recovers on its own when the broker comes back. Returns -EAGAIN until
 * CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS has passed since the last attempt,
 * so a broker that is down is not retried in a tight loop. If no CONNACK
 * arrives within ACK_TIMEOUT_MS, the connection is
 * closed and -ETIMEDOUT returned.
 */
static int ensure_connected(void)
{
	if (state.connected) {
		return 0;
	}

	if (k_uptime_get() < next_connect_attempt_ms) {
		return -EAGAIN;
	}
	next_connect_attempt_ms = k_uptime_get() + CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS;

	int err = client_init();
	if (err < 0) {
		return err;
	}

	/* Phase 1: open the TCP connection and send CONNECT. Fails at once,
	 * usually with -ECONNREFUSED, if the broker is down.
	 */
	LOG_INF("Connecting to %s:%d", CONFIG_TELEMETRY_MQTT_BROKER_ADDR,
		CONFIG_TELEMETRY_MQTT_BROKER_PORT);
	err = mqtt_connect(&broker_connection);
	if (err < 0) {
		LOG_WRN("Connecting to broker failed (%d)", err);
		return err;
	}

	/* Phase 2: wait for CONNACK. The event handler sets state.connected
	 * when it arrives.
	 */
	int64_t deadline_ms = k_uptime_get() + ACK_TIMEOUT_MS;
	while (!state.connected) {
		if (k_uptime_get() > deadline_ms) {
			LOG_WRN("No CONNACK from broker in time");
			mqtt_abort(&broker_connection);
			return -ETIMEDOUT;
		}

		err = process_input(POLL_INTERVAL_MS);
		if (err < 0) {
			return err;
		}
	}

	return 0;
}

/**
 * @brief Publish src with QoS 1 and wait for its PUBACK (phase 3).
 *
 * mqtt_publish() returning 0 only means the packet was sent. Only the PUBACK
 * with the same message ID proves the broker has it, so this waits for it
 * and returns 0 only then.
 *
 * If no PUBACK arrives within ACK_TIMEOUT_MS, the
 * connection is closed and -ETIMEDOUT returned, so the record is published
 * again on a fresh connection. The broker may then get it twice: QoS 1
 * delivers at least once, and the seq number lets a subscriber spot the
 * duplicate.
 */
static int publish_and_wait_for_ack(const char *src, size_t len)
{
	message_id++;
	if (message_id == 0) {
		message_id = 1;
	}

	/* Tell the event handler which PUBACK to wait for, before sending. */
	state.awaiting_message_id = message_id;
	state.puback_received = false;

	struct mqtt_publish_param param = {
		.message.topic.topic.utf8 = (uint8_t *)CONFIG_TELEMETRY_MQTT_TOPIC,
		.message.topic.topic.size = strlen(CONFIG_TELEMETRY_MQTT_TOPIC),
		.message.topic.qos = MQTT_QOS_1_AT_LEAST_ONCE,
		.message.payload.data = (uint8_t *)src,
		.message.payload.len = len,
		.message_id = message_id,
	};

	int err = mqtt_publish(&broker_connection, &param);
	if (err < 0) {
		LOG_WRN("Publishing failed (%d)", err);
		return err;
	}
	LOG_INF("Published message ID %u, waiting for PUBACK", message_id);

	/* The event handler sets state.puback_received when the matching
	 * PUBACK arrives.
	 */
	int64_t deadline_ms = k_uptime_get() + ACK_TIMEOUT_MS;
	while (!state.puback_received) {
		if (k_uptime_get() > deadline_ms) {
			/* The connection is probably broken. Close it, so the
			 * record is published again on a fresh connection.
			 */
			LOG_WRN("No PUBACK for message ID %u in time", message_id);
			mqtt_abort(&broker_connection);
			return -ETIMEDOUT;
		}

		err = process_input(POLL_INTERVAL_MS);
		if (err < 0) {
			return err;
		}
	}

	return 0;
}

/* Called regularly by publishing.c on the publish thread, the same thread as
 * telemetry_publish(), so the two never run at the same time and need no
 * locks. This keeps the socket looked after between publishes: a lost
 * connection is noticed at once, mqtt_live() sends PINGREQ in time however
 * long the sample interval is, and the connection is restored before the
 * next publish needs it.
 */
void telemetry_maintain_connection(void)
{
	if (!state.connected) {
		/* Returns -EAGAIN until the reconnect delay has passed, so a
		 * broker that is down is not retried on every call.
		 */
		(void)ensure_connected();
		return;
	}

	/* Timeout 0: only check the socket, do not wait. */
	(void)process_input(0);
}

/* publishing.c removes the record only if this returns 0, so any error,
 * including -EAGAIN while waiting to reconnect, keeps it queued for the next
 * try.
 */
int telemetry_publish(const struct telemetry_record *record)
{
	char buffer[TELEMETRY_JSON_MAX_LEN];

	/* Encode first, so a bad record fails before touching the network. Also
	 * returns -EINVAL if record is NULL.
	 */
	int err = telemetry_encode_record(record, buffer, sizeof(buffer));
	if (err < 0) {
		LOG_ERR("Encoding record failed (%d)", err);
		return err;
	}

	err = ensure_connected();
	if (err < 0) {
		return err;
	}

	return publish_and_wait_for_ack(buffer, strlen(buffer));
}

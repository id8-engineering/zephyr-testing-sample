# MQTT Integration Test

The integration test runs the application against a real Mosquitto broker on
the development computer. It checks that the application publishes valid
JSON records with QoS 1, keeps the records in its queue while the broker is
down, discards the oldest ones when the queue is full and publishes the rest
in order after it has reconnected.

The test is the Twister scenario `zephyr_testing_sample.telemetry_mqtt.native_sim`
in [app/sample.yaml](../app/sample.yaml). Twister builds and starts the
application, and the pytest test in
[app/pytest/test_mqtt.py](../app/pytest/test_mqtt.py) does the rest.

## Prerequisites

Set up the workspace as described in the [README](../README.md) and install
Mosquitto:

```shell
sudo apt install mosquitto mosquitto-clients
```

## Run the test

Run from `~/zts-workspace/zephyr-testing-sample`:

```shell
west twister -p native_sim -T app -s zephyr_testing_sample.telemetry_mqtt.native_sim
```

Twister reports whether the test passed or failed.

On Ubuntu, run the test from a normal terminal. The terminal in VS Code
installed as a snap is not allowed to stop the broker, because of the AppArmor
profile for Mosquitto.

## What the test does

1. Starts `mosquitto` on port 18883 and `mosquitto_sub` on the topic
   `zts/telemetry`. Port 18883 keeps the test away from a broker that is
   already running on 1883.
2. Starts the application, which publishes a record every 200 ms and retries
   a lost broker every 2 seconds instead of the defaults.
3. Waits for a PUBACK, then stops the broker until the queue of 16 records is
   full.
4. Starts the broker again right after a failed connection attempt and waits
   until the application has reconnected.
5. Checks the received records: all fields present, sequence numbers starting
   at 0, in order, and exactly one gap where records were discarded.

## Logs

Twister writes the logs to `twister-out/`. The scenario directory contains:

| File | Content |
|---|---|
| `build.log` | Build output |
| `handler.log` | Application output |
| `twister_harness.log` | pytest output, including the application, broker and subscriber output when the test fails |

The first failed check in `twister_harness.log` tells which part failed:

| Failure | Likely cause |
|---|---|
| `Did not find line "PUBACK received"` | Broker not running or not reachable, or no QoS 1 publishing |
| `Did not find line "Queue full"` | The application did not buffer records while the broker was down |
| `Did not find line "Connected to broker"` | The application did not reconnect after the broker restart |
| An assertion on the records | Wrong JSON, records out of order or lost |

# SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
# SPDX-License-Identifier: Apache-2.0

"""MQTT integration test.

Runs the application against a local Mosquitto broker on the port it was
built with, stops the broker for a while and checks that the application
reconnects, publishes the buffered records in order and discards the oldest
ones when the queue is full.
"""

import json
import subprocess
import time


def read_port(app):
    """Read the broker port the application was built with.

    Each scenario uses its own port, so they can run at the same time.
    """
    for line in open(app.device_config.build_dir / "zephyr" / ".config"):
        if line.startswith("CONFIG_TELEMETRY_MQTT_BROKER_PORT="):
            return line.split("=")[1].strip()


def start(command):
    """Start a program, like typing the command in a terminal."""
    program = subprocess.Popen(command.split(), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(1)
    return program


def stop(program):
    """Stop a program, like pressing Ctrl+C, and return what it printed."""
    program.terminate()
    output = program.communicate()[0]
    print(output)
    return output


def test_mqtt(unlaunched_dut):
    # Twister has built the application. It starts when we call app.launch().
    app = unlaunched_dut
    port = read_port(app)
    broker_command = "mosquitto -p " + port + " -v"
    subscriber_command = "mosquitto_sub -p " + port + " -t zts/telemetry -q 1"

    try:
        broker = start(broker_command)
        subscriber = start(subscriber_command)
        app.launch()
        app.readlines_until(regex="PUBACK received", timeout=10)

        # Stop the broker. The application keeps the records in its queue
        # until the queue is full.
        received = stop(subscriber)
        stop(broker)
        app.readlines_until(regex="Queue full", timeout=10)

        # Start the broker again right after a failed connection attempt, so
        # it is ready before the application tries again.
        app.readlines_until(regex="Connecting to broker failed", timeout=10)
        broker = start(broker_command)
        subscriber = start(subscriber_command)
        app.readlines_until(regex="Connected to broker", timeout=10)
        time.sleep(5)

        received = received + stop(subscriber)
        stop(broker)
    finally:
        # Make sure nothing is left running if the test fails.
        subprocess.run(["pkill", "-f", subscriber_command])
        subprocess.run(["pkill", "-f", broker_command])

    seqs = []
    for line in received.splitlines():
        record = json.loads(line)
        assert list(record) == ["seq", "uptime_ms", "temperature_mc", "humidity_mpct"]
        # QoS 1 may deliver the same record twice, keep only one.
        if record["seq"] not in seqs:
            seqs.append(record["seq"])

    assert seqs[0] == 0
    assert seqs == sorted(seqs), "records out of order"

    # The records discarded while the broker was down leave exactly one gap.
    gaps = 0
    for i in range(1, len(seqs)):
        if seqs[i] != seqs[i - 1] + 1:
            gaps = gaps + 1
    assert gaps == 1

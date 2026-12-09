# SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
# SPDX-License-Identifier: Apache-2.0

"""MQTT integration test.

Runs the application against a local Mosquitto broker on port 18883, stops
the broker for a while and checks that the application reconnects, publishes
the buffered records in order and discards the oldest ones when the queue is
full.
"""

import json
import subprocess
import time

BROKER = "mosquitto -p 18883 -v"
SUBSCRIBER = "mosquitto_sub -p 18883 -t zts/telemetry -q 1"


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

    try:
        broker = start(BROKER)
        subscriber = start(SUBSCRIBER)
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
        broker = start(BROKER)
        subscriber = start(SUBSCRIBER)
        app.readlines_until(regex="Connected to broker", timeout=10)
        time.sleep(5)

        received = received + stop(subscriber)
        stop(broker)
    finally:
        # Make sure nothing is left running if the test fails.
        subprocess.run(["pkill", "-f", "mosquitto_sub -p 18883"])
        subprocess.run(["pkill", "-f", "mosquitto -p 18883"])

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

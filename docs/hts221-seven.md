# Reading the HTS221 on Seven

How to run the application on the ID8 Seven nRF9151 board with the HTS221
temperature and humidity sensor on a
[MikroElektronika Temp&Hum Click](https://www.mikroe.com/temphum-click).

## Hardware

- Seven nRF9151 board
- Temp&Hum Click in mikroBUS socket 1
- A debug probe supported by `probe-rs`, for example a SEGGER J-Link
- A USB-to-serial adapter on the console UART (115200 baud)

## How it works

The [`mikroe_temp_hum_click`](https://docs.zephyrproject.org/latest/boards/shields/mikroe_temp_hum_click/doc/index.html)
shield adds the HTS221 to the I²C bus of mikroBUS socket 1 in devicetree.
When the HTS221 is in devicetree, Kconfig selects the HTS221 environment
instead of the fake one. The rest of the application is the same.

## Build, flash and run

Run from `~/zts-workspace/zephyr-testing-sample`.

Build:

```shell
west build -p always -b seven/nrf9151 app -- -DSHIELD=mikroe_temp_hum_click
```

Flash:

```shell
west flash
```

Open the console and reset the board:

```shell
picocom -b 115200 /dev/ttyUSB0
```

Expected output, one record every 10 seconds:

>```
><inf> environment_hts221: HTS221 hts221@5f is ready
><inf> publisher_log: {"seq":0,"uptime_ms":1,"temperature_mc":27125,"humidity_mpct":26500}
><inf> publisher_log: {"seq":1,"uptime_ms":10001,"temperature_mc":27000,"humidity_mpct":25500}
>```

If the sensor does not answer, the log shows `HTS221 hts221@5f is not ready`
and no records are published.

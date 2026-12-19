# PY32 host interface — kernel hwmon driver

Binds the PY32 register file (I2C slave, 7-bit address `0x50`) to a Linux
hwmon device, so the values show up in `sensors` and under
`/sys/class/hwmon/` instead of going through a Python script.

Read-only. Parameters and commands stay in `test/tres_host.py`; putting a
write path in the kernel buys nothing here (see "Why read-only" below).

## 1. Find the right I2C node in your DTS

Do not guess the unit address. The live system tells you:

```sh
readlink -f /sys/bus/i2c/devices/i2c-3/of_node
# -> /sys/firmware/devicetree/base/soc@0/i2c@a8c000
```

The last path component is the node you want. On SDM845 it is a GENI I2C
controller (`qcom,sdm845-geni-i2c`), and the label in the board DTS is usually
`&i2c3`, `&i2c11`, etc. — check your `.dts` for the matching unit address.

Confirm the bus is really the one the PY32 sits on before touching the DTS:

```sh
i2ctransfer -y 3 w2@0x50 0x00 0x14 r1@0x50    # must print 0x06
```

If that prints `0x06`, the wiring and the address are right and the rest is
just plumbing.

## 2. Device tree node

```dts
&i2c3 {
	status = "okay";
	clock-frequency = <100000>;

	py32: sensor-controller@50 {
		compatible = "tres,py32-hostif";
		reg = <0x50>;
	};
};
```

Three notes:

- **No `interrupts` property.** There is no alert line from the PY32 to the
  SoC — `Core/INC/gpio.h` only carries the I2C pins (PA2/PA3) plus power,
  reset and key control. Everything is polled.
- `clock-frequency` belongs to the controller, not to this node. 100 kHz is
  what the firmware is exercised at; the slave ISR runs once per byte and has
  plenty of headroom at that rate, but 400 kHz has not been measured — raise it
  only after watching `0x0016 RX_OVERRUN` and the error counters stay at zero.
- `tres` is not a registered DT vendor prefix. For a private tree that is
  harmless; if this ever goes upstream, add it to
  `Documentation/devicetree/bindings/vendor-prefixes.yaml` and write a binding
  under `Documentation/devicetree/bindings/hwmon/`.

## 3. Build and load

```sh
cd host
make -C /lib/modules/$(uname -r)/build M=$PWD modules
sudo insmod py32-hostif.ko
dmesg | tail -3
```

Expected:

```
py32-hostif 3-0050: PY32 UID 00112233445566778899aabb
```

`3-0050` means bus 3, address 0x50 — the client was instantiated from the DT
node. If the module loads but no `hwmon` device appears, check `dmesg` for a
version mismatch: the driver refuses anything that does not answer `0x06` at
`0x0014`.

## 4. Verify

```sh
sensors
```

```
py32-i2c-3-50
Adapter: i2c-3
fan:         2410 RPM
cold:       +18.250 C
hot:        +31.750 C
dewpoint:   +11.125 C
```

The labels (`cold` / `hot` / `dewpoint` / `fan`) come from the driver's
`read_string` callback; without them `sensors` would print bare `temp1..3`.

Or directly:

```sh
for f in /sys/class/hwmon/hwmon*/name; do
	[ "$(cat $f)" = py32 ] && echo "$(dirname $f)"
done
```

Units line up by construction: the firmware reports milli-degC as `int32`, and
hwmon's `temp*_input` is milli-degC. No scaling, no rounding, no `* 1000`
sprinkled through userspace.

## Why read-only

Three things make a write path in the kernel a bad trade:

1. **No completion interrupt.** `SAVE_PARAMS` and friends are fire-and-forget:
   the driver would have to poll `0x0015 COMPLETED` from a workqueue, which is
   the same loop userspace already runs — just harder to debug.
2. **`SAVE_PARAMS` blocks the slave.** `NvParams_Save()` erases and programs
   flash with interrupts disabled (~12 ms worst case). An F1-style I2C slave
   does not clear ADDR until its ISR reads SR1/SR2, so it holds SCL low for
   that window, or NACKs. Any kernel write path has to treat `-ETIMEDOUT` and
   `-ENXIO` as routine, which is fine for a retry loop and awkward everywhere
   else.
3. **Nothing needs it.** Parameters are configured once and rarely touched;
   a shell script doing it explicitly is better than a sysfs file that may or
   may not have taken effect.

Reads have none of these problems, and they are the 90 % case.

## What this does not cover yet

- `0x0032 TECFLAGS` (over-temp / over-current / stall / sensor bits) is not
  mapped. It is not per-channel, so it does not fit hwmon's alarm model
  cleanly. If it is wanted, the honest shape is `temp1_crit_alarm` plus a
  `temp1_fault`, or a small debugfs file with the decoded bits.
- `0x0030 BOOTSTATE` / `0x0031 BOOTRETRY` / `0x0035 TECDUTY` are state
  machine internals, not sensors. debugfs, if at all.
- `0x0100..0x01A7` is the parameter table (42 slots x 4 bytes). Out of scope.

## Known build caveats

- Written against the 6.x hwmon API (`probe(struct i2c_client *)`,
  `dev_err_probe`, `HWMON_CHANNEL_INFO`). On a 4.19/5.4 vendor kernel:
  `probe` takes a second `const struct i2c_device_id *` argument,
  `dev_err_probe` does not exist, and `HWMON_CHANNEL_INFO` must be replaced by
  the older `hwmon_channel_info` static initialisers.
- The module must be built against **the exact kernel that will load it**:
  `vermagic` covers the version string and the compiler version.
- **Not compiled against real kernel headers.** This was written on a machine
  with no SDM845 kernel tree. What was checked: the file type-checks clean
  (`-W4`, zero errors) against a stub of the kernel API whose signatures mirror
  the real ones, so wrong argument counts and typos are caught; the six
  register offsets were diffed against `Core/INC/tres_i2c_slave.h`
  (0x0014/0x0024/0x0036/0x0038/0x003C/0x0040 — all match); and the 16-bit
  address protocol against `test/tres_i2c_probe.py`. What was not checked: any
  behaviour, and whether your kernel's exact API matches. The first real
  `make` happens on your box.

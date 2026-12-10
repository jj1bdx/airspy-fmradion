# SpyServer Configuration Tips: `device_serial` and `initial_gain`

Dec 11, 2026 · @Kenji Rikitake

## Overview

This note explains two settings in `spyserver.config` whose meaning differs by device type: `device_serial`, which selects the device, and `initial_gain`, which sets the gain when the device starts. The behavior described here is that of SpyServer 2.0.1922 on Linux (aarch64) with libairspy 1.0.12, libairspyhf 1.8.1 and librtlsdr 2.0.1. Other versions may behave differently.

Function names refer to the public headers of the device libraries: `airspy.h`, `airspyhf.h` and `rtl-sdr.h`.

## Libraries that SpyServer loads

SpyServer loads the device libraries at run time by their unversioned names: `libairspy.so`, `libairspyhf.so`, `librtlsdr.so` (and `libaor_iq.so` for AOR receivers). The dynamic linker finds them through its cache (`/etc/ld.so.cache`). The gain behavior below depends on the library version, so make sure that SpyServer loads the version you expect.

A common problem: libairspy and libairspyhf are built from source into `/usr/local/lib`, and older copies from the distribution packages are also in `/lib/<arch>-linux-gnu`. The files in `/etc/ld.so.conf.d/` are read in alphabetical order, and the first library found wins. On Debian, `/usr/local/lib` is listed in `libc.conf`, which is read after `aarch64-linux-gnu.conf`, so the older system libraries are loaded.

To put `/usr/local/lib` first:

```
echo /usr/local/lib | sudo tee /etc/ld.so.conf.d/00-usr-local.conf
sudo ldconfig
```

To check:

```
ldconfig -p | grep -E 'libairspy(hf)?\.so '    # /usr/local/lib must be listed first
LD_DEBUG=libs spyserver spyserver.config 2>&1 | grep 'calling init'
```

Listing `/usr/local/lib` twice (in `00-usr-local.conf` and `libc.conf`) does no harm.

## `device_serial`

### Airspy R2, Mini and HF+

`device_serial` is the 64-bit serial number of the device, written in hexadecimal, as in the comments of the sample `spyserver.config` (for example `0x0123456789ABCDEF`). This format applies only to Airspy devices.

### RTL-SDR: an index, not a serial number

For an RTL-SDR, `device_serial` is not a serial number. SpyServer passes it to `rtlsdr_open()` as the device index (0, 1, 2, ...), the same numbering that `rtl_test` and `rtl_eeprom -d N` use. The value is truncated to 32 bits.

The value is always read as hexadecimal. A `0x` or `0X` prefix is optional and changes nothing:

| `device_serial` value  | Device opened   |
|------------------------|-----------------|
| `0` (or commented out) | index 0         |
| `1` or `0x1`           | index 1         |
| `A` or `0xA`           | index 10        |
| `10`                   | index 16        |

Example:

```
device_type = RTL-SDR
device_serial = 0x1      # opens RTL-SDR index 1
```

`device_type` must be `RTL-SDR` (or `Auto`).

SpyServer cannot select an RTL-SDR by the serial number stored in its EEPROM (the serial that `rtlsdr_get_device_usb_strings()` returns). This matters when more than one dongle is attached:

- The index follows the USB enumeration order, which can change after a reboot or when a dongle moves to another port.
- Many dongles share the factory serial `00000001`. Such dongles can be told apart only by their enumeration order. To find which dongle has which index, unplug one and list the devices again (`rtl_test` lists them with their indexes).

To select a dongle reliably:

1. Install the tools (`sudo apt install rtl-sdr` on Debian).
2. Give each dongle a unique serial, for example `rtl_eeprom -d 1 -s 00000002`, then unplug and replug it.
3. Before starting SpyServer, look up the index of the wanted serial (`rtlsdr_get_index_by_serial()`, or the list that `rtl_test` prints) and write that index to `device_serial`, for example from a wrapper script.

## `initial_gain`

### Common rules

- SpyServer applies `initial_gain` each time the device wakes up for a client ("Device was sleeping. Wake up!" in the log): it opens the device and then sets the gain.
- The value is a gain index, read as an unsigned integer and kept modulo 256: 256 acts as 0, and -1 as 255.
- If the key is missing or cannot be parsed, the gain index is 5.
- Clients see this value as the gain in `CLIENT_SYNC` when they connect, even when the device ignores it (see RTL-SDR below).
- SpyServer does not check the range. What an out-of-range value does depends on the device.

| Device | Library call | Meaning of `initial_gain` | `MaximumGainIndex` reported to clients | Out-of-range value |
|---|---|---|---|---|
| Airspy R2/Mini (`AirspyOne`) | `airspy_set_linearity_gain(dev, g)` | linearity gain index | 21 | libairspy clamps it to 21 |
| Airspy HF+ (`AirspyHF+`) | `airspyhf_set_att(dev, steps[N-1-g])` | inverse attenuation index | N-1 | `g >= N` gives the least attenuation |
| RTL-SDR, quadrature sampling | `rtlsdr_set_tuner_gain(dev, gains[g])` | index into the tuner gain list | N (one more than the largest valid index) | `g >= N` is ignored |
| RTL-SDR, direct sampling | none | ignored | 0 | ignored |

N is the number of attenuation steps (HF+) or tuner gains (RTL-SDR).

### Airspy R2 and Mini

`initial_gain` is the linearity gain index for `airspy_set_linearity_gain()`, 0 to 21. libairspy sets the LNA, mixer and VGA gains from its linearity table and turns off the LNA and mixer AGC. A value above 21 acts as 21. SpyServer reports `MaximumGainIndex` 21.

### Airspy HF+

When the device opens, SpyServer turns off the HF AGC (`airspyhf_set_hf_agc(dev, 0)`) and reads the attenuation steps with `airspyhf_get_att_steps()`. `initial_gain` then selects an attenuation step in reverse order, so a higher index means less attenuation:

- With N steps, index g selects `steps[N-1-g]` and calls `airspyhf_set_att()` with it. An index of N or more selects `steps[0]`, the least attenuation.
- `airspyhf.h` documents the attenuation as 0 to 48 dB in 6 dB steps (N = 9). Index g then gives `48 - 6*g` dB of attenuation for g = 0 to 8, and 0 dB for any larger value. The step table comes from the device, so a device with other steps gives other values.
- SpyServer reports `MaximumGainIndex` N-1 (8 with 9 steps).

Observed through SpyServer with airspy-fmradion (`doc/spyserver-protocol.md`, "Gain values"): each index step changed the IQ level by 6.0 dB, and a server set to gain 10 gave the same level as index 8.

Two other keys affect the HF+ front end:

- `hfp_preamp`: when greater than 0, SpyServer calls `airspyhf_set_hf_lna(dev, v)`. With 0 or without the key, the LNA keeps the library default.
- `enable_bias_tee`: when nonzero, SpyServer calls `airspyhf_set_bias_tee()`.

### RTL-SDR

`rtl_sampling_mode` decides how `initial_gain` is used:

- **Quadrature sampling (`rtl_sampling_mode = 0`).** SpyServer reads the tuner gain list with `rtlsdr_get_tuner_gains()` (N gains, in tenths of a dB). Index g sets `gains[g]` with `rtlsdr_set_tuner_gain()`. If g is N or more, SpyServer makes no call, and the tuner keeps the gain that librtlsdr set when the device opened.
- **Direct sampling (`rtl_sampling_mode` nonzero).** SpyServer calls `rtlsdr_set_direct_sampling()` with the mode and loads no gain list. `initial_gain` is ignored, and `MaximumGainIndex` is 0.

In quadrature mode SpyServer reports `MaximumGainIndex` N, not N-1. The largest index it reports is therefore not a valid gain: a client that requests it is ignored like any other out-of-range index. Use N-1 for the highest gain.

Example: the R820T and R820T2 tuners have 29 gains, from 0.0 to 49.6 dB:

| Index | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |
|---|---|---|---|---|---|---|---|---|---|---|
| Gain (dB) | 0.0 | 0.9 | 1.4 | 2.7 | 3.7 | 7.7 | 8.7 | 12.5 | 14.4 | 15.7 |

| Index | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 | 19 |
|---|---|---|---|---|---|---|---|---|---|---|
| Gain (dB) | 16.6 | 19.7 | 20.7 | 22.9 | 25.4 | 28.0 | 29.7 | 32.8 | 33.8 | 36.4 |

| Index | 20 | 21 | 22 | 23 | 24 | 25 | 26 | 27 | 28 |
|---|---|---|---|---|---|---|---|---|---|
| Gain (dB) | 37.2 | 38.6 | 40.2 | 42.1 | 43.4 | 43.9 | 44.5 | 48.0 | 49.6 |

So `initial_gain = 7` gives 12.5 dB, `initial_gain = 28` gives the maximum of 49.6 dB, and `initial_gain = 29` (the reported `MaximumGainIndex`) leaves the gain at the librtlsdr default. Other tuners have other lists; `rtl_test` prints the list of the attached tuner.

## Summary of recommendations

- Check which `libairspy.so` and `libairspyhf.so` SpyServer loads, and put `/usr/local/lib` first if you built them from source.
- For an RTL-SDR, write the device index in hexadecimal to `device_serial`, and give each dongle a unique EEPROM serial if more than one is attached.
- Set `initial_gain` explicitly; without it the gain index is 5.
- Keep `initial_gain` within range: 0 to 21 for Airspy R2/Mini, 0 to N-1 for HF+ (8 with the documented steps), and 0 to N-1 for RTL-SDR (28 for an R820T). On an RTL-SDR an out-of-range value leaves the gain at the librtlsdr default while clients still see the configured index.

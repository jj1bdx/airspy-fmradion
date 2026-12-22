# Installing the latest libvolk

## Incompatible versions

*Do not use the following versions*:

* 3.1.0 (due to NaN problem, use 3.1.1 and later)

## Suggested compatible versions

Use the following versions of VOLK aka libvolk:

* 2.5.2
* 3.1.2
* 3.2.0
* 3.3.0
  - neon implementation revised on 3.3.0
  - recalculate volk_profile

## For macOS: use Homebrew

```sh
brew install volk
```

## For Linux

* See [libvolk README.md](https://github.com/gnuradio/volk#readme).
* You need to install python3-mako as: `sudo apt install python3-mako` or `pip3 install mako`
 
## After installation

Do the full benchmark by `volk_profile -b -p .`. Use the result at `~/.volk/volk_config` for optimizing the execution.

```shell
volk_profile -b -p .
cp ./volk_config ~/.volk/
```

See `doc/volk_config_data` for the example `volk_config` files.

## ARM: precision of `volk_32fc_magnitude_32f`

The `neon` implementation of `volk_32fc_magnitude_32f` computes the square
root from the NEON reciprocal square root and reciprocal estimate
instructions (`vrsqrteq_f32` and `vrecpeq_f32`), without a refinement step.
The result has about 8 bits of precision. airspy-fmradion uses this kernel
for the AM envelope detector and for the tap magnitudes of the FM multipath
filter (IPNLMS gains). The `neonv8` implementation (64-bit ARM) uses
`vsqrtq_f32` and is accurate.

Check the `volk_32fc_magnitude_32f` line of `~/.volk/volk_config`. If it
selects `neon`, change both entries to `generic` (or to `neonv8` on 64-bit
ARM), for example:

```
volk_32fc_magnitude_32f neonv8 neonv8
```

`doc/volk_config_data/volk_config.pi4b.txt` was generated in 2019, has no
`neonv8` entries, and selects `neon` for this kernel.
Regenerate the profile with VOLK 3.3.0 on a 64-bit OS instead of copying it.

## For your own build of libvolk

See `jj1bdx-dev` branch of [jj1bdx fork of libvolk](https://github.com/jj1bdx/libvolk).

[End of memorandum]

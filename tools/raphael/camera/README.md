# Raphael Camera on iOS 18

The root workflow sets `RENEGADE_RAPHAEL_CAMERA_ICON=1` for iOS 18. The staged
`com.apple.camera` bundle has `SBAppTags = [still-camera]` but Raphael reports
`still-camera = false`. Remove this one tag only when it is the entire list
and the bundle and executable match. This does not change camera permissions,
the global capability cache, other apps or the recorder service. Set the same
variable for a local `renegade root` or `renegade update`. Omitting it leaves
the existing plist alone, including changes made by a previous build.

The registration list runs on first boot. Updating an already registered app
on a live device requires a separate registration of `/Applications/Camera.app`
with `sweetuicache`, after backing up the original plist. Do not clear the
whole icon layout. The boot image alone does not install this change.

## Checks

From the repo root, with an iPhoneOS SDK (`SDKROOT` or Xcode):

```sh
sh tools/raphael/camera/build.sh out-camera
python3 -B -m unittest discover -s tools/renegade/tests -p test_camera_icon.py -v
python3 -B -m unittest discover -s tools/raphael/camera -v
```

The build creates two arm64 diagnostics, not services. Neither launches
Camera or starts a session. Run `camera-check` only on the intended phone.

- `camera-check visibility`: checks the saved SpringBoard state for this
  identifier, system capability answers and LaunchServices metadata. A page
  is 1-based, 0 means not in the page lists, and -1 means unknown. The page
  may include a folder. No other app identifiers are printed.
- `camera-check inputs`: queries AVFoundation video devices and the default
  input. Exit 5 means no connected input. Exit 2, 3 or 4 means the query did
  not complete normally. Device counts do not establish preview or photo capture.

On the tested Raphael build the icon reappeared but the video input count
remained zero. The SM8150 camera data path and an iOS capture provider are
still needed. Do not enable `StartRecorderServer` as a substitute for a driver.

## Sensor evidence

Run `python3 -B tools/raphael/camera/camx.py /path/to/modules/*.bin` on local
Raphael CamX V1.3.1 sensor modules. The default report contains counts and
fingerprints of ordered writes. `--tables` is for private local inspection;
do not check the binaries or their register lists into the repository.

The seven VoltageOS module configurations match two historical Raphael
Android kernel logs reporting successful probes at all four slots. The logs
use the shifted write address (e.g. `0x34`), not the 7-bit CCI address. The
recovery DTB supplies routing, not sensor identity. Neither source tells us
whether the current XNU boot can communicate with any sensor.

| Port | Sensor | CCI/master | PHY | 7-bit address | ID register | Expected ID |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | IMX586 | 0/0 | 0 | `0x1a` | `0x0016` | `0x0586` |
| 1 | OV8856 | 0/1 | 2 | `0x36` | `0x300b` | `0x885a` |
| 2 | S5K3T2 | 0/0 | 1 | `0x56` | `0x0000` | `0x3142` |
| 3 | S5K3L6 | 1/0 | 3 | `0x10` | `0x0000` | `0x30c6` |

## Kernel preflight

Patch 0314 adds a **read-only** `kern.raphael_camera` snapshot. It does
nothing during boot. On a Raphael development kernel built with this patch,
the boot argument `raphael_cam=1` permits a root `sysctl kern.raphael_camera`
read. Other boards and missing or different arguments return `ENOTSUP`.
An older kernel will not know this sysctl. No camera power, pin changes,
sensor I/O or DMA are performed by the handler.

- `id_read=0 expected=0586` is a target, **not** an observed chip ID.
- `gcc_ahb` and `gcc_xo` are raw branch values. The six pin pairs show the
  low ten TLMM configuration bits and low two I/O bits, in hexadecimal.
- `vrm_mask` bits 0..3 indicate distinct command database resources `ldoa17`,
  `bobc1`, `smpa5`, `smpc8` in an existing mapping. Even `f` does not mean
  the rails are on. Unavailable mappings or aliased resources yield zero.

`raphael_imx586.h` implements the fixed ID transaction and power sequencing
against callbacks. There is no live backend or active probe entry point.
The tests emulate individual clock edges and errors and compile with arm64
stubs; they are not a kernel build or a hardware test. A real backend must
coordinate RPMh TCS use with Wi-Fi, share supply votes and CCI0 master 0
with port 2, and restore all acquired resources. Never use a supplier's
register table or drive a pin merely because the preflight read succeeded.

## First frame checks

`camera-raw10` reads two existing, headerless IMX586 mode 1 buffers. This is
also a standalone host tool (`cc -O2 tools/raphael/camera/raw10.c -o camera-raw10`).
Supply the measured virtual channel, data type and byte stride, then two
complete buffers from the same stream. For example, for tightly packed rows:

```sh
./camera-raw10 0 0x2b 5000 first.raw second.raw
```

Mode 1 targets 4000x3000 at 30.01 fps. VC0 carries both image DT `0x2b`
and auxiliary DT `0x34` (992x1488). Filter on both VC and DT at the receiver.
Only packed RAW10 with a stride of 5000..8192 bytes is accepted; include
the final row's padding. The tool ignores padding in statistics and never
writes an image. Exit 2 means invalid metadata, 3 invalid or incomplete
buffers, 4 a flat buffer and 5 identical image samples. Exit 0 means only
that both buffers have variation and differ. Headerless files cannot prove
their origin, sequence, actual format, or a working iOS preview.

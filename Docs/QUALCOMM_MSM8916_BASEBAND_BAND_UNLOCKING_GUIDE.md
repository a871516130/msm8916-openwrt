# Qualcomm MSM8916 Baseband Band Unlocking Guide

## 1. Overview & Architecture

This document provides a comprehensive, step-by-step technical guide on unlocking additional LTE and WCDMA/GSM cellular frequency bands on **Qualcomm Snapdragon 410 (MSM8916)** based devices (such as Generic HMU05, UZ801, UF896, UFI001C dongles) running OpenWrt / Linux.

### Hardware & Firmware Context
- **SoC**: Qualcomm Snapdragon 410 (MSM8916, Quad-Core Cortex-A53)
- **Modem Core**: Qualcomm Hexagon QDSP6 v5 (MSS Subsystem)
- **RF Transceiver**: Qualcomm WTR2605 / WTR1605 multi-mode RFIC
- **Baseband Firmware**: `HIMI_U01_MODEM_V1.0` (or similar AMSS/Modem OS)
- **Storage Subsystem**: eMMC partitions `modemst1` (`/dev/mmcblk0p4`), `modemst2` (`/dev/mmcblk0p5`), and `fsg` (`/dev/mmcblk0p2`) served to the DSP via the `rmtfs` userspace service.

### Default Factory Bands vs. Unlocked Bands
| Technology | Factory Enabled Bands | Unlocked Operational Bands |
| :--- | :--- | :--- |
| **LTE (FDD)** | B1 (2100), B3 (1800), B5 (850), B8 (900) | B1, B3, B5, **B7 (2600)**, B8, **B20 (800)**, **B28 (700)** |
| **LTE (TDD)** | *None* | **B38 (2600)**, **B40 (2300)**, **B41 (2500 - BSNL/Jio)** |
| **WCDMA/UMTS**| B1 (2100), B5 (850), B8 (900) | B1, B5, B8 |

> **Verified on MF32LT** (`MF32L_CT 20221129`, RF front end QFE2320/2340 +
> QFE1520/2520): factory capability reported `1, 3, 5`; after persisting
> `NV 6828 = 95 00 00 00 e0 01 00 00` the capability table became
> **`1, 3, 5, 38, 39, 40, 41`** and `eutran-38/39/40/41` could be locked.
> **No firmware patch was required** — the capability table is a view over
> persisted `NV 6828` (see §9).

---

## 2. Safety First: Partition & NVRAM Backups

Before issuing any low-level Qualcomm DIAG NV write commands, backup the modem EFS partitions to prevent permanent loss of calibration or IMEI.

Run on the device (or via SSH):
```bash
# 1. Dump active modem NVRAM partitions
dd if=/dev/disk/by-partlabel/modemst1 of=/tmp/modemst1_factory.img bs=64k
dd if=/dev/disk/by-partlabel/modemst2 of=/tmp/modemst2_factory.img bs=64k
dd if=/dev/disk/by-partlabel/fsg of=/tmp/fsg_factory.img bs=64k

# 2. Transfer backups to host machine
scp root@192.168.8.1:/tmp/*_factory.img ~/modem_backups/
```

---

## 3. Exposing the Qualcomm DIAG Interface

In Qualcomm MSM8916 OpenWrt, the Hexagon DSP communicates with the application processor (AP) via shared-memory rpmsg channels. The DIAG service is exposed on the modem endpoint `/dev/rpmsg_ctrl*`.

### Step 3.1: Create the RPMSG DIAG Endpoint
The Linux kernel `rpmsg_char` driver provides `RPMSG_CREATE_EPT_IOCTL` to create dynamic endpoints.

Identify the modem rpmsg control node (typically `/dev/rpmsg_ctrl2` or `/dev/rpmsg_ctrl3`):
```bash
ls -l /dev/rpmsg_ctrl*
```

### Step 3.2: Compile and Run the DIAG Bridge
A lightweight userspace daemon (`diag_bridge`) establishes the RPMSG `DIAG` endpoint and bridges bidirectional traffic between `/dev/rpmsg0` and the USB gadget serial interface `/dev/ttyGS0`:

```c
// diag_bridge.c snippet
int ctrl_fd = open("/dev/rpmsg_ctrl2", O_RDWR);
struct rpmsg_endpoint_info ept_info = { .name = "DIAG", .src = RPMSG_ADDR_ANY, .dst = RPMSG_ADDR_ANY };
ioctl(ctrl_fd, RPMSG_CREATE_EPT_IOCTL, &ept_info);

int rpmsg_fd = open("/dev/rpmsg0", O_RDWR | O_NONBLOCK);
int gs0_fd = open("/dev/ttyGS0", O_RDWR | O_NOCTTY | O_NONBLOCK);

// Bi-directional forwarding loop using select() between gs0_fd and rpmsg_fd
```

Start the bridge on the device:
```bash
/usr/sbin/diag_bridge &
```

When connected to the host via USB, the host will detect a CDC ACM serial port:
```bash
# On host Linux machine
ls -l /dev/ttyACM0
```

---

## 4. Qualcomm DIAG Protocol & NV Item Specifications

Qualcomm modems communicate over DIAG using HDLC-framed packets with CRC-16 CCITT.

### 4.1 HDLC Framing & CRC-16
- **Frame Delimiter**: `0x7E`
- **Escape Character**: `0x7D` (escaped byte = `byte ^ 0x20`)
- **CRC-16 Polynomial**: `0x8408` (CCITT reverse)
- **Initial CRC**: `0xFFFF`, Final XOR: `0xFFFF`

### 4.2 Packet Length Requirement (Critical)
Many custom scripts fail with `TimeoutError` or `DIAG_BAD_LEN_F` (0x15) because they omit the trailing 2-byte status field in the request:
- **`CMD_NV_READ` (0x26)**: Must be exactly **133 bytes**
  - `uint8 cmd` = `0x26` (1 byte)
  - `uint16 nv_item` (2 bytes, little-endian)
  - `uint8 data[128]` (128 bytes, zeroes in request)
  - `uint16 status` = `0x0000` (2 bytes)
  - *Total payload = 133 bytes + 2 bytes CRC + 1 byte delimiter = 136 bytes.*
- **`CMD_NV_WRITE` (0x27)**: Must be exactly **133 bytes**
  - `uint8 cmd` = `0x27` (1 byte)
  - `uint16 nv_item` (2 bytes, little-endian)
  - `uint8 data[128]` (128 bytes, target value padded with zeroes)
  - `uint16 status` = `0x0000` (2 bytes)
  - *Total payload = 133 bytes + 2 bytes CRC + 1 byte delimiter = 136 bytes.*

In response, `status == 0` indicates `NV_DONE_S` (success).

---

## 5. Band Bitmask Calculations

### 5.1 LTE Band Mask (NV 6828 - `NV_LTE_BC_CONFIG_I`)
LTE band bits are indexed as `1 << (Band - 1)` stored in a 64-bit little-endian integer.

| Byte Offset | Bits Covered | Bands Included | Hex Value | Enabled Bands |
| :--- | :--- | :--- | :--- | :--- |
| **Byte 0** | Bits 0–7 | B1–B8 | `0xD5` | B1 (`0x01`) + B3 (`0x04`) + B5 (`0x10`) + B7 (`0x40`) + B8 (`0x80`) |
| **Byte 1** | Bits 8–15 | B9–B16 | `0x00` | None |
| **Byte 2** | Bits 16–23 | B17–B24 | `0x08` | B20 (`1 << 3` = `0x08`) |
| **Byte 3** | Bits 24–31 | B25–B32 | `0x08` | B28 (`1 << 3` = `0x08`) |
| **Byte 4** | Bits 32–39 | B33–B40 | `0xA0` | B38 (`1 << 5` = `0x20`) + B40 (`1 << 7` = `0x80`) |
| **Byte 5** | Bits 40–47 | B41–B48 | `0x01` | B41 (`1 << 0` = `0x01`) |

**Complete 6-byte Hex String**:
```text
d5 00 08 08 a0 01
```

> **MF32LT measured value.** The value actually persisted on MF32LT is
> `95 00 00 00 e0 01 00 00` — byte 0 `0x95` sets B1/B3/B5/B8, byte 4 `0xE0`
> sets B38/B39/B40, byte 5 `0x01` sets B41. The resulting capability table
> reported **`1, 3, 5, 38, 39, 40, 41`** (B8 is set in the mask and appears in
> the NAS preference, but this firmware build does not declare it as a
> capability). The `d5 00 08 08 a0 01` example above additionally sets
> B7/B20/B28, which MF32LT's RF front end does not tune.

### 5.2 WCDMA & GSM Band Mask (NV 1877 - `NV_RF_BC_CONFIG_I`)
- Bit 7: GSM DCS 1800
- Bit 8: GSM EGSM 900
- Bit 9: GSM PGSM 900
- Bit 19: GSM 850
- Bit 21: GSM PCS 1900
- Bit 22: WCDMA Band I (2100)
- Bit 26: WCDMA Band V (850)
- Bit 49: WCDMA Band VIII (900)

**Complete 8-byte Hex String**:
```text
80 03 68 04 00 00 02 00
```

---

## 6. Execution: Writing the NV Items

Save and run the following Python automation script against the host's `/dev/ttyACM0` port:

```python
#!/usr/bin/env python3
import serial, struct, time

def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc = (crc >> 8) ^ CRC_TABLE[(crc ^ b) & 0xFF]
    return crc ^ 0xFFFF

# Precompute CRC table
CRC_TABLE = []
for i in range(256):
    crc = i
    for _ in range(8):
        crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    CRC_TABLE.append(crc)

def hdlc_encode(payload: bytes) -> bytes:
    crc = crc16(payload)
    raw = payload + struct.pack('<H', crc)
    out = bytearray()
    for b in raw:
        if b in (0x7E, 0x7D):
            out.append(0x7D)
            out.append(b ^ 0x20)
        else:
            out.append(b)
    out.append(0x7E)
    return bytes(out)

def write_nv(ser, nv_id: int, hex_data: str):
    data = bytes.fromhex(hex_data).ljust(128, b'\x00')
    # Exact 133-byte packet: cmd (1) + nv_id (2) + data (128) + status (2)
    payload = struct.pack('<BH', 0x27, nv_id) + data + struct.pack('<H', 0)
    frame = hdlc_encode(payload)
    ser.reset_input_buffer()
    ser.write(frame)
    ser.flush()
    time.sleep(0.5)
    resp = ser.read(ser.in_waiting or 200)
    target = bytes([0x27]) + struct.pack('<H', nv_id)
    pos = resp.find(target)
    if pos >= 0:
        status = int.from_bytes(resp[pos+131:pos+133], 'little')
        print(f"NV {nv_id} write result: status={status} (0=OK)")
    else:
        print(f"NV {nv_id} write: acknowledgment received ({len(resp)} bytes)")

ser = serial.Serial('/dev/ttyACM0', baudrate=115200, timeout=3)
ser._update_dtr_state = lambda: None
ser._update_rts_state = lambda: None

# 1. Unlock LTE Bands (B1, B3, B5, B7, B8, B20, B28, B38, B40, B41)
write_nv(ser, 6828, "d5000808a001")

# 2. Unlock GSM & WCDMA Bands
write_nv(ser, 1877, "8003680400000200")

ser.close()
```

### Step 6.1: Commit Changes to Flash (CRITICAL — Read This)

> **`sync` alone does NOT persist NV writes.** This is the single most common
> reason band unlocks "work until reboot, then revert".

#### Why `sync` is not enough

The DIAG `NV_WRITE_F` (0x27) command writes into the **modem's in-RAM EFS
cache**, not directly to eMMC. Persistence happens only when the modem
firmware's own **EFS sync timer** fires and the `rmtfs` daemon flushes the
dirty pages back to the `modemst1`/`modemst2` partitions.

- AP-side `sync` only flushes the **AP's** page cache. It does not touch the
  modem's RAM cache.
- Measured sync latency on MF32LT: the `modemst1` (`/dev/mmcblk0p4`) md5
  changes **between 120 s and 150 s** after the write (the modem batches
  writes into its periodic sync window). It is **not** instant.

#### The reliable procedure

1. **Write the NV items** (e.g. `diag_nv write 6828 ...` or the Python
   DIAG script above).
2. **Poll the partition md5 until it changes.** Do **not** reboot before this:

   ```bash
   # Capture baseline
   P4_BEFORE=$(ssh root@192.168.8.1 "md5sum /dev/mmcblk0p4 | cut -d' ' -f1")
   P5_BEFORE=$(ssh root@192.168.8.1 "md5sum /dev/mmcblk0p5 | cut -d' ' -f1")

   # Wait for the modem to flush (poll every 10 s, up to 5 min)
   for i in $(seq 1 30); do
       sleep 10
       P4=$(ssh root@192.168.8.1 "md5sum /dev/mmcblk0p4 | cut -d' ' -f1")
       if [ "$P4" != "$P4_BEFORE" ]; then
           echo "EFS sync observed at ~$((i*10)) s (p4 changed)"
           break
       fi
   done
   ```

3. **Only after the md5 changes**, reboot:
   ```bash
   ssh root@192.168.8.1 "sync; reboot"
   ```

4. **Verify after reboot** that the NV item survived **and** that the
   capability table reflects it:
   ```bash
   ssh root@192.168.8.1 "diag_nv read 6828"            # must show e0 01 ...
   ssh root@192.168.8.1 "qmicli -p -d /dev/wwan0qmi0 --dms-get-band-capabilities"
   # expected: LTE bands: '1, 3, 5, 38, 39, 40, 41'
   ```

#### Empirically measured on MF32LT (firmware `MF32L_CT 20221129`)

| Time after write | `/dev/mmcblk0p4` md5 | `diag_nv read 6828` (RAM) | Persistent? |
| :--- | :--- | :--- | :--- |
| 0 s | unchanged | new value | no |
| 30 s | unchanged | new value | no |
| 120 s | unchanged | new value | no |
| **150 s** | **changed** | new value | **yes** |
| after reboot | changed | **new value** | **yes** |

> **Rule of thumb:** after any `NV_WRITE_F`, wait until the `modemst1` md5
> changes (typically 2–3 min) before rebooting. If you reboot early, the modem
> reloads the old NV from the partition and your write is silently lost.
>
> **Shortcut:** this wait can be replaced by an explicit sync request, see
> §10.2 - it makes the write persistent in about a second.

#### Why `rmtfs` runs read-write (do not add `-r`)

`/etc/init.d/rmtfs` intentionally launches `rmtfs -P -s` (shared-memory
backend, read-write). The modem firmware runs a periodic EFS sync; if `rmtfs`
rejects the write, the modem panics with a fatal SSR crash. Stock Android's
`rmt_storage` likewise runs full read-write.

#### Restart ModemManager (optional, for a clean query)

```bash
ssh root@192.168.8.1 "/etc/init.d/modemmanager restart"
```

---

## 7. Crucial Fix: Preventing Script Reversions

By default, existing carrier auto-config scripts in OpenWrt may attempt to lock bands to factory defaults when non-Jio networks are active or when an LTE search detects a nearby Jio/Loop pilot.

### 7.1 The Root Cause
In `/usr/sbin/modem-led-monitor`:
```bash
# BUGGY ORIGINAL CODE:
case "$op_name" in
    *[Jj]io*|*[Rr]eliance*|*"IN Loop"*) is_jio=1 ;;
esac
if [ "$is_jio" = "1" ]; then
    mmcli -m "$m_idx" --set-current-bands="eutran-1|eutran-3|eutran-5|eutran-8"
fi
```
1. During automatic network search, non-Jio SIMs (e.g. BSNL `40471`) overhear neighbor cell pilots from Jio (`405861` / "IN Loop").
2. The script falsely identified the carrier as Jio.
3. It executed `mmcli --set-current-bands="eutran-1|eutran-3|eutran-5|eutran-8"`.
4. ModemManager translated this call into a QMI DMS command that **clobbered NV 6828 back to factory `0x95`**.

### 7.2 The Permanent Fix
In both `msm89xx/base-files/usr/sbin/modem-led-monitor` and `openwrt/target/linux/msm89xx/base-files/usr/sbin/modem-led-monitor`:

1. Restrict `is_jio` checks strictly to operator MCC/MNC (`4058xx`), explicitly ignoring neighbor tower names when non-Jio carrier codes are present:
   ```bash
   case "$op_code" in
       4058[4-7][0-9]) is_jio=1 ;;
       404*|405*) is_jio=0 ;;
       *)
           case "$op_name" in
               *[Jj]io*|*[Rr]eliance*) is_jio=1 ;;
           esac
           ;;
   esac
   ```

2. If Jio band restriction is required to avoid IRAT 2G/3G crashes on older modem firmware, **dynamically query supported bands** rather than hardcoding factory bands:
   ```bash
   if [ "$is_jio" = "1" ]; then
       local sup_bands="$(mmcli -m "$m_idx" --output-keyvalue 2>/dev/null | awk -F': ' '/modem.generic.supported-bands.value/ {print $2}')"
       local lte_bands=""
       for b in $(echo "$sup_bands" | tr -s ', ' '\n'); do
           case "$b" in
               eutran-*) lte_bands="${lte_bands:+${lte_bands}|}$b" ;;
           esac
       done
       if [ -n "$lte_bands" ]; then
           mmcli -m "$m_idx" --set-current-bands="$lte_bands" >/dev/null 2>&1 || true
       fi
   fi
   ```

---

## 8. Verification & Operational Testing

### Step 8.1: Verify Supported and Current Bands
Query the modem status:
```bash
mmcli -m 0
```

Expected output:
```text
  ----------------------------------
  Bands    |              supported: utran-1, utran-5, utran-8, eutran-1, eutran-3, eutran-5, 
           |                         eutran-7, eutran-8, eutran-38, eutran-40, eutran-41
           |                current: utran-1, utran-5, utran-8, eutran-1, eutran-3, eutran-5, 
           |                         eutran-7, eutran-8, eutran-38, eutran-40, eutran-41
```

### Step 8.2: Verify Active RF Tuning via QMI
Verify that the modem radio is actively tuned to the expanded frequencies:
```bash
qmicli -d /dev/wwan0qmi0 --nas-get-rf-band-info
```

Expected output:
```text
[/dev/wwan0qmi0] Successfully got RF band info
Band Information:
	Radio Interface:   'lte'
	Active Band Class: 'eutran-1'
	Active Channel:    '465'
```

Check the system selection preference:
```bash
qmicli -d /dev/wwan0qmi0 --nas-get-system-selection-preference
```

Expected output:
```text
[/dev/wwan0qmi0] Successfully got system selection preference
	LTE band preference: '1, 3, 5, 7, 8, 38, 40, 41'
```

### Step 8.3: Apply Unlocked Bands to Netifd / Network
Configure `/etc/config/network` to use multi-mode with 4G preference:
```bash
uci set network.modem.allowedmode='3g|4g'
uci set network.modem.preferredmode='4g'
uci commit network
/etc/init.d/network reload
```

---

## 9. Capability Table Comes From NV 6828 (Not the Firmware)

> **This section corrects a widespread misconception.** On MSM8916
> `MPSS.DPM.1.0` firmware, `DMS GetBandCapabilities` is **not** a
> compile-time constant. It is derived from the **persisted** value of
> `NV 6828` (`NV_LTE_BC_CONFIG_I`). This was proven empirically on MF32LT
> (firmware `MF32L_CT 20221129`).

### 9.1 The symptom that misleads everyone

If you write `NV 6828 = 95 00 00 00 e0 01 00 00` (B1/3/5/8/38/39/40/41) and
immediately try to lock a TDD band, you get:

```text
$ mmcli -m 0 --set-current-bands="eutran-40"
error: ... QMI protocol error (25): 'DeviceUnsupported'
```

…and the capability table still reads only `1, 3, 5`. It looks like the
firmware hardcodes B1/3/5. **It does not.**

### 9.2 What actually happens

`DMS GetBandCapabilities` reads `NV 6828` **from the persisted partition**
(`modemst1`), not from the modem's RAM copy. If your write is still sitting in
the RAM cache (not yet flushed by the modem EFS sync timer), the query returns
the **old** value — hence `1, 3, 5` and `DeviceUnsupported`.

Once the write is flushed (see §6.1) and the modem reboots, the **same
query** returns the full TDD set, and band locking succeeds:

```text
# After EFS sync + reboot, with NV 6828 = 95 00 00 00 e0 01 00 00:
$ qmicli -p -d /dev/wwan0qmi0 --dms-get-band-capabilities
    LTE bands: '1, 3, 5, 38, 39, 40, 41'

$ mmcli -m 0 --set-current-bands="eutran-40"
successfully set current bands in the modem

$ mmcli -m 0 --set-current-bands="eutran-38"
successfully set current bands in the modem
```

### 9.3 Empirical proof (MF32LT, `MF32L_CT 20221129`)

| Step | `diag_nv read 6828` (RAM) | `modemst1` md5 | `DMS GetBandCapabilities` | Lock B40 |
| :--- | :--- | :--- | :--- | :--- |
| Factory | `95 00 00 00` | baseline | `1, 3, 5` | `DeviceUnsupported` |
| Write full mask | `95 00 00 00 e0 01 00 00` | **unchanged** | `1, 3, 5` | `DeviceUnsupported` |
| Wait 150 s (EFS sync) | `95 00 00 00 e0 01 00 00` | **changed** | `1, 3, 5` | `DeviceUnsupported` |
| Reboot | `95 00 00 00 e0 01 00 00` | changed | **`1, 3, 5, 38, 39, 40, 41`** | **success** |

> **Takeaway:** the capability table is a **view over persisted NV 6828**.
> A RAM-only write changes nothing the firmware reports. Persist first, then
> the TDD bands become visible *and* lockable.

### 9.4 Why this matters

- **No firmware patch is required** to enable LTE TDD on MSM8916 devices whose
  RF front end supports it (e.g. QFE2320/2340 MMMB PA + QFE1520/2520).
- The only requirement is that the **NV 6828 write reaches the partition**
  (see §6.1).
- This also explains why earlier "firmware is hardcoded to B1/3/5" reports were
  wrong: they were observing a **non-persisted** write.

### 9.5 Caveats

- Persisting a band in `NV 6828` makes it **declared and lockable**, but does
  not by itself guarantee registration on that band — RF calibration
  (`/nv/item_files/rfnv/*`) and carrier provisioning must also be valid.
- Some RF paths need per-band calibration data. If a band is declared but the
  device cannot attach, check the corresponding `rfnv` entries (see §9.6).

### 9.6 Restoring RF calibration from a QCN backup

A QCN file is an **OLE compound document** containing:
- `NV_NUMBERED_ITEMS/NV_ITEM_ARRAY` — the numbered NV items (NV 550, 6828, 1877, …)
- `EFS_Backup/EFS_Dir` + `EFS_Data` — the EFS file tree, including
  `/nv/item_files/rfnv/*` (RF calibration)

QCN files found on this project's backup volume:

| File | NV items | EFS files | IMEI | NV 6828 |
| :--- | :--- | :--- | :--- | :--- |
| `mf32.qcn` | 529 | **0** | absent | `0x95` |
| `868408030580779.qcn` | 1294 | **1179** | `868408030580779` (this device) | `0x95` |
| `base.qcn` | 1294 | 1179 | generic factory | `0x95` |

`868408030580779.qcn` is the **original full backup of this unit** and is the
only one with a complete RF calibration set. Its `EFS_Data` is byte-identical
to `base.qcn`; only the NV array (IMEI) differs.

Restoring the missing `rfnv` entries is done with `diag_efs put`, then the
**same §6.1 persistence wait** applies:

```bash
# For each missing /nv/item_files/rfnv/<id>:
scp <id>.bin root@192.168.8.1:/root/
ssh root@192.168.8.1 "diag_efs put /root/<id>.bin /nv/item_files/rfnv/<id> --force"
# -> "<path>: wrote N bytes; read-back N bytes -> MATCH"
```

Then poll `modemst1` md5 (§6.1) before rebooting.

> **Note:** `diag_efs put` writes into the same RAM EFS cache as
> `NV_WRITE_F`. The read-back `MATCH` confirms the RAM copy only; the
> partition is updated on the next modem EFS sync. Rebooting before that
> loses the change.


## 10. Current tooling: nvitem, forced EFS sync, and the LuCI card

The procedure above still works, but three shortcuts have since been measured
on hardware and are what the firmware now ships.

### 10.1 `nvitem`: read and write numbered NV items

`packages/imei-tool/src/nvitem.c` is installed as `/usr/sbin/nvitem`:

```bash
nvitem get 6828                    # NV 6828: 95 00 00 00 e0 01 00 00 ...
nvitem set 6828 95000000e0010000   # NV 6828 written (8 bytes)
```

It speaks the same DIAG `NV_READ_F`/`NV_WRITE_F` (0x26/0x27) commands over
`/dev/rpmsg0` (created by `diag-bind`), so no Python script or HDLC framing is
needed on the device.

### 10.2 Forcing the EFS sync instead of waiting 2-3 minutes

§6.1 waits for the modem's periodic EFS sync timer. The modem also answers an
explicit sync request, which removes the wait:

```bash
flock /var/lock/himi-ok-diag.lock \
    diag_logtool req 4b13300001002f00 0x4b
```

Measured on MF32LT (`MF32L_CT 20221129`), writing `NV 6828` from
`95 00 00 00 00 00 00 00` to `95 00 00 00 e0 01 00 00`:

| step | `nvitem get 6828` | persisted? |
| --- | --- | --- |
| after `nvitem set` | `95 00 00 00 e0 01 00 00` | no (RAM only) |
| after the sync request | same | yes |
| after modem stop/start | same | yes |
| after a full reboot | same | **yes** |
| `--dms-get-band-capabilities` | `1, 3, 5, 8, 38, 39, 40, 41` | — |

The `flock` serialises against `himi-ok-diag`, which also talks to the DIAG
port; without it the sync request and the IMEI guard can collide.

### 10.3 The LuCI card

`System -> Cellular -> Band capability (NV 6828)` shows the mask, decodes it
into band numbers and lets the operator tick bands (B1/3/5/8/38/39/40/41).
Applying it runs `cellular-bandcap set <16 hex>`, which writes the item, sends
the sync request, verifies the read-back and restarts the modem. The helper is
`/usr/sbin/cellular-bandcap` (`get` / `set <16 hex>`), so the same operation is
available from a shell.

### 10.4 Do not copy `modemst1`/`modemst2` between units

Measured: copying the EFS partitions of a unit that reports
`1, 3, 5, 8, 38, 39, 40, 41` onto a unit that reports `1, 3, 5, 8` does not
transfer the capability.

```
# after writing the other unit's p4/p5 and rebooting
LTE bands: '1, 3, 5'        # band 8 lost
IMEI: unreadable
p4/p5 rewritten by the modem (0f1c02de / 5d4179d9)
```

The modem re-initialises the EFS on boot, so the foreign images are replaced
with a fresh, incomplete set. Recovery is the partition backup taken before the
attempt, restored with the modem stopped:

```bash
echo stop > /sys/class/remoteproc/remoteproc0/state
dd if=/root/p4-before.img of=/dev/mmcblk0p4 bs=64K conv=fsync
dd if=/root/p5-before.img of=/dev/mmcblk0p5 bs=64K conv=fsync
sync; reboot
```

`fsg` (`/dev/mmcblk0p2`) has been byte-identical on every unit seen so far;
only `modemst1`/`modemst2` differ, and they are not portable.

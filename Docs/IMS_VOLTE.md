# IMS registration and VoLTE on MSM8916 sticks

What it takes to get a Qualcomm MSM8916 modem stick registered on IMS and
making VoLTE calls under OpenWrt, and what we learned on the way (October and
November 2026). Two boards were worked on:

| Board | Modem build | RF | Result |
| --- | --- | --- | --- |
| UFI003 MB V02 | `MPSS.DPM.2.0.2.c1-00178` | WTR4905 | **Works**: IMS registered, MO/MT VoLTE calls, call waiting, audio to a BT headset and SIP phones. Section 6.2 covers what happens when only its `/lib/firmware` is swapped onto an mf32lt |
| a compatible modem profile (HiMI) | `MPSS.DPM.1.0.c7-00193` | WTR1605 | **Not working**: IMS stack present, never asks for the IMS PDN |
| mf32lt | `MF32L_CT 20221129` | WTR1605 | **Not working**: IMS stack present; PDC activation crash-loops the modem (see 6.1) |

The rest of the call stack (audio, Bluetooth, Asterisk) is in
[UFI003_VOICE.md](UFI003_VOICE.md); the watchdog interplay is in
[Modem Stability/MODEM_BEARER_WATCHDOG.md](Modem%20Stability/MODEM_BEARER_WATCHDOG.md).
This page is about IMS and VoLTE itself.

Short version:

- The modem runs IMS itself (SIP, registration, VoLTE call manager, RTP,
  IPsec). Linux never sees SIP or RTP. Linux has to: enable IMS in the modem
  EFS, give the modem an `ims` PDN when it asks for one (hybrid mode), and
  open the DSP's VoLTE voice session for audio.
- VoLTE needs a modem whose **MCFG carrier configuration has the IMS
  items**. On a DPM.2.0.2 modem (UFI003) the `a compatible modem profile` MCFG from the modem
  partition has them; five EFS items on top are enough. Moving the DPM.2.0.2
  firmware onto an mf32lt needs its `modem_pr` tree as well, which lives in the
  modem partition, not in `/lib/firmware` (6.2).
- On a DPM.1.0 modem (a compatible modem profile and other WTR1605 sticks) there is no
  matching IMS configuration; donor MBNs from DPM.2.0.2 crash it. Treat
  DPM.1.0 sticks as "no VoLTE" until someone finds what gates the PDN
  request; on mf32lt even loading and activating a config through the PDC
  crash-loops the modem (see 6.1).

## 1. Architecture

```
          operator IMS core (P-CSCF)
                 ▲ SIP / RTP over the ims PDN (IPv6)
 modem ──────────┼──────────────────────────────────────────────┐
 │  IMS stack: registration, SIP, qipcall (VoLTE calls), RTP     │
 │     │ hybrid mode: "please bring up the ims PDN"              │
 │     ▼ QMI service 770 (IMS data connection, client side)      │
 │  Q6 DSP: VoLTE voice session (vocoder) ──▶ AFE ports          │
 └─────┼────────────────────────────────────────────────────────┘
       │ QRTR
 Linux ▼
   imsdcm (serves QMI 770) ──▶ ModemManager: bearer apn=ims ipv4v6
   ModemManager voice (QMI VOICE): dial / answer / hold / waiting
   voicectl: opens the VoLTE (or CS) DSP session, mixer routes
```

- **Modem-side IMS.** The DPM firmware contains Qualcomm's full IMS client
  (`modem_proc/ims`: registration manager, SIP over UDP/TCP, P-CSCF
  discovery via PCO/DHCP/ISIM, IPsec, `qipcall`, `qvp_rtp` with AMR). It
  reads its settings from EFS items under `/nv/item_files/ims/`, normally
  provided by the active MCFG (carrier configuration).
- **Internal vs hybrid.** In internal mode the IMS stack opens the `ims` PDN
  with the modem's own data services. In hybrid mode
  (`ims_hybrid_enable` = 1) it asks an AP-side **IMS data connection
  service** (QMI service 770, "DCM") to do it. This is what Android's
  `imsdatadaemon` / postmarketOS `81voltd` serve. On the UFI003 we use hybrid
  mode with our own `imsdcm`, so the bearer goes through ModemManager and
  netifd sees it.
- **Call control** stays in ModemManager (QMI VOICE). A VoLTE call looks
  like any other call to ModemManager.
- **Audio.** VoLTE voice is decoded in the DSP, on its own **VoLTE voice
  session**. A VoLTE call has audio only on the VoLTE session (the CS
  session records silence), a CS call only on the CS session.

## 2. UFI003 recipe (DPM.2.0.2)

### 2.1 Modem profile

Use the generic ROW MCFG referenced by `volte-setup`; it must include IMS
support and the settings required by the target network. Keep network-specific
profile data device-local and out of shared configuration or documentation.

### 2.2 EFS items

| EFS item | Value | Source |
| --- | --- | --- |
| `/nv/item_files/ims/IMS_enable` | `01` | written |
| `/nv/item_files/ims/ims_operation_mode` | `02` | from a compatible modem profile |
| `/nv/item_files/ims/ims_hybrid_enable` | `01` (AP provides the PDN) | written |
| `/nv/item_files/ims/qp_ims_reg_config` | 405 bytes; APN `ims` at offset 2 | a compatible modem profile leaves the APN empty; written |
| `/nv/item_files/modem/mmode/voice_domain_pref` | `03` (IMS preferred), **exactly 1 byte** | written |

The `voice_domain_pref` size matters. The ROW MCFG leaves a 2-byte item;
with it the modem registers IMS for **SMS only** (IMS registered, voice
service unavailable, calls on 3G).

`volte-setup` (package `ufi-voice`) does all of it:

```sh
volte-setup status            # MCFG, the items, IMS registration, SMS/voice service
volte-setup apply --restart   # write what differs, sync the EFS, restart the modem
```

How it works, in case it has to be done by hand:

- EFS access goes over DIAG with `diag_efs` (package `diag-logtool`),
  always under `flock /var/lock/himi-ok-diag.lock`, the same lock as the
  NV 2500 guard. Two DIAG users at once hang `/dev/diag` writes.
- **EFS writes live in the modem's RAM copy** until the modem syncs EFS to
  `modemst1/2` through `rmt_storage`. A reboot within ~15 minutes of a write
  loses it. `volte-setup` forces a sync with the DIAG EFS2 sync request:
  `flock $LOCK diag_logtool req 4b13300001002f00 0x4b`.
- The modem reads the items when it starts: restart it afterwards
  (`echo stop`/`echo start` to the `4080000.remoteproc` remoteproc's
  `state`, or reboot).
- `qp_ims_reg_config` patch: if the item is 405 bytes and bytes 2-4 are
  zero, insert `69 6d 73` ("ims") at offset 2 and keep the rest. If the item
  is missing or has another size, the right MCFG is not active; do not
  write one from scratch.

### 2.3 Verify

```sh
qmicli -d qrtr://0 --imsa-get-ims-registration-status   # Status: 'registered'
qmicli -d qrtr://0 --imsa-get-ims-services-status       # Voice service: available
mmcli -m any --list-bearers                             # one bearer has apn ims
logread -e imsdcm                                       # start/stop requests, address
```

Registered with only the SMS service available means `voice_domain_pref` is
wrong (§2.2). Registered and voice available, but calls still go out on 3G,
means the audio/session side picked CS (§5).

Use `qmicli` on `qrtr://0` sparingly from scripts: every call takes a QMI
client id. A polling loop has exhausted client ids before
(`ClientIdsExhausted`).

## 3. imsdcm: the AP side of the IMS data connection

`/usr/sbin/imsdcm` (Python, procd service `imsdcm`, enabled by
`ufivoice.main.volte`) serves QMI service 770 version 1 instance 0 over
`AF_QIPCRTR`. The message layout follows postmarketOS OpenIMSD's `81voltd`
(`imsd.qmi`).

### 3.1 Protocol, as this modem uses it

| Message | Direction | What we do |
| --- | --- | --- |
| 0x20 start connection (APN, IP family) | modem → AP | `mmcli --create-bearer apn=ims,ip-type=ipv4v6` + connect. Response TLVs 0x10 (local handle, u8), 0x11 (connection handle), 0x12 (subscription). Then indication 0x20 with the address in TLV 0x11 `{u32 family, u8 len, string}` |
| connection down | AP → modem | indication 0x20 with result error 13 and no address |
| 0x21 stop connection | modem → AP | response TLV 0x10 = 0xfa, TLV 0x11 echoes the handle; tear the bearer down, then **report it down**: without the down indication the modem never asks again |
| 0x23 and the rest | modem → AP | plain success, no action |

- The modem's stop request carries a handle (`local=1`) that **does not
  match** the handle the AP returned. Do not map it to the active connection
  by handle.
- The P-CSCF address comes to the modem in the network's PCO; the AP does
  not have to pass it.

### 3.2 Start-up order

The order is what made the UFI003 register reliably:

1. **Wait for LTE (PS) attach.** If the service is published before the
   attach, the modem only sends 0x23 and never 0x20.
2. **Wait for the WAN interface** (`ufivoice.main.wan_iface`, default
   `modem`) to be up, plus 10 s. At boot `qcom-carrier-autocfg` deletes every
   bearer while the WAN comes up; an IMS bearer made before that vanishes
   under the modem, which then stops asking.
3. Wait for the attach again.
4. Delete leftover `ims` bearers.
5. Publish service 770.

### 3.3 Keeping it alive

- Connections are kept in `/tmp/imsdcm.state`. A new instance reports the
  old ones down to the modem first, so the modem asks again.
- A watchdog every 15 s:
  - a bearer that disappeared is reported down at once;
  - **a ModemManager modem path change** (modem restart/SSR) makes `imsdcm`
    exit; procd starts a fresh instance that goes through §3.2. After an SSR
    the modem asks for the PDN while ModemManager has no modem yet, gets an
    error and stops asking, so a restart of the service is needed;
  - idle (no connection and IMS not registered) for `ims_kick_after` seconds
    (180) → exit and restart. The limit doubles each time it does not help
    (`/tmp/imsdcm.kick`, up to 3600 s), e.g. on a network without VoLTE.
- A failed connect forgets the bearer, so the next request creates a new
  one.
- A connection that went away is dropped from the table at once. A stale
  entry made the old watchdog believe IMS had its PDN: IMS stayed down and
  calls fell back to 3G.
- The socket loop uses `select()`. A blocking `recvfrom()` holds the QRTR
  socket lock and blocks the indications sent from the watchdog thread.
- The early IMS "kick" (`--set-power-state-low` and back) made ModemManager
  disable the modem; it was replaced by the service restart above.
- Manual recovery if IMS stays down after a modem crash:
  `/etc/init.d/imsdcm restart`.

### 3.4 ModemManager and netifd

- OpenWrt's dispatcher `/usr/lib/ModemManager/connection.d/10-report-down`
  restarts the WAN interface on **any** bearer disconnect. Restarting the
  interface disconnects every bearer, IMS included, which disconnects again:
  a reconnect loop. `ufi-voice` installs an override in
  `/etc/ModemManager/connection.d/10-report-down` that ignores the `ims`
  bearer and bearers of other interfaces.
- The `ims` bearer is not a netifd interface; nothing routes over it on the
  Linux side. The modem carries SIP/RTP itself.
- The internet bearer (netifd `modem`) and the `ims` bearer are separate
  PDNs. The ims PDN works with a voice-only SIM that has no data service.

## 4. Network-specific configuration

IMS registration depends on the service provider's provisioning. Keep
network-specific APN and proxy settings in local device configuration rather
than in a shared image or source tree. The `ims` APN name used by the modem
is a generic default; do not replace it unless the network requires a
different value. Supplementary call features may also vary by service.

## 5. Calls over VoLTE

- **Session choice:** `ufivoice.main.session 'auto'` = VoLTE session while
  IMS is registered, CS otherwise. Wrong session = silence.
- **Clean uplink to SIP phones:** in `host` mode the DSP's vocproc TX input is
  the unused BT SCO port. Its noise went into VoLTE calls word by word (the
  codec's DTX gates it). `Voice Tx Mute` (host_tx_mute, default 1) mutes it;
  the in-call playback is mixed in after the mute.
- **Incoming calls** need a registered QMI VOICE client (ModemManager is
  one); an AT-only dialer never confirms the call setup.
- **Call waiting** with the same number: ModemManager merged a waiting call
  into the active one by number (patch 100 in the overlay fixes it).
  Linphone answers 486 to a second call from the same address, so the bridge
  offers it as `<number>~2`.
- With IMS unregistered (no LTE, network without VoLTE, PDN down) calls fall
  back to CSFB/3G and still work.

## 6. Modem profile compatibility

Modem firmware generations can use different profile formats and EFS layouts.
A profile or EFS item from another device should not be copied blindly: check
that it matches the modem firmware and intended service, and preserve a
recoverable backup before making device-local changes.

### 6.1 Measured: PDC activation crashes a DPM.1.0 modem

Tested on mf32lt (`MF32L_CT 20221129  1  [Sep 09 2015 10:00:00]`, WTR1605,
DPM.1.0 generation) with a CHN-UNICOM SIM. On this generation the PDC route is
not "activation stays pending", it is fatal:

- `--pdc-list-configs=software` reports `Total configurations: 0`. The EFS has
  only the four bookkeeping items (`mcfg_autoselect_by_uim` = 05,
  `mcfg_def_config_hw_version`, `mcfg_def_config_sw_version`,
  `mcfg_last_autoselect_iccid`); there is no `mcfg_sw/` tree and no `.mbn`.
- Loading the repository's own generic config does work, and is the first time
  a configuration ever appears:

  ```
  file: /usr/share/qcom-carrier-autocfg/mcfg/generic/common/row/gen_3gpp/mcfg_sw.mbn
  size: 24772 B   sha1: 8ba00efd8d33cdb19e930d194d71df567064abc9
  qmicli -p -d /dev/wwan0qmi0 --pdc-load-config=<file>   # 256 B x 97 chunks

  Total configurations: 1
    Description: Gen_3GPP   Type: software   Size: 24772
    Status: Inactive       Version: 0x2010809
    ID: 8B:A0:0E:FD:8D:33:CD:B1:9E:93:0D:19:4D:71:DF:56:70:64:AB:C9
  ```

  The ID equals the file SHA-1, so the PDC really received the whole file. (The
  256-byte chunking needs `002-qmicli-pdc-chunk-256.patch` in the libqmi
  package; the default chunk size is larger than this modem accepts.)
- Activation kills the modem. `--pdc-activate-config=software,<id>` answers
  `Successfully requested config activation`, the QMI endpoint drops, and the
  modem restarts into a crash loop:

  ```
  qcom-q6v5-mss 4080000.remoteproc: fatal error received: mcfg_utils.c:186:
  ```

  Each cycle keeps QMI up for under a second, so the activation cannot be
  undone in place: every `--pdc-deactivate-config` attempt fails with
  `endpoint hangup` or `No such file or directory`.
- Recovery: `echo stop > /sys/class/remoteproc/remoteproc0/state`, restore
  `fsg`/`modemst1`/`modemst2` raw images to `mmcblk0p2`/`p4`/`p5`, `sync`,
  reboot. Verify the md5 of the three partitions against the backup. Afterwards
  `Total configurations` is back to 0 and the modem registers normally.

Implication: on DPM.1.0 firmware the MCFG path is broken at the activation
step itself, so no MBN helps - not a carrier MBN, not the generic ROW config,
and not an edit of `voice_domain_pref` (that item does not exist in any MCFG
we could inspect either; the default lives in modem code). This is the concrete
form of "donor MBNs from DPM.2.0.2 crash it" above. What remains is AP-side
IMS/SIP over the data bearer, a public SIP trunk, or no VoLTE.

### 6.2 Firmware generations, and why a swapped set did not boot

All of these sticks are MSM8916. The `M8936` that appears in the build ID is
the Qualcomm build configuration name, not the hardware; it does not tell you
whether a set will run. What matters is the shard layout: every set below
ships the same 21 shards (`b00-b06, b08, b09, b12-b18, b21-b23, b25, b26`)
with an 8284-byte `modem.mdt` and a 230 272-byte `mba.mbn`.

| Firmware set | Build ID | Modem generation |
| --- | --- | --- |
| openstick-mf32, -ufi003, -ufi001b/c, -w001, -wf2, -qrzl903 | `MPSS.DPM.2.0.2.c1-00178-M8936FAAAANUZM-1_20161104_023832` | DPM.2.0.2 |
| dragonboard | `MPSS.DPM.2.0.2.c1.23-...-M8936FAAAANUZM` | DPM.2.0.2 |
| mf32lt (stock) | `MPSS.DPM.1.0.C7-00193-M8916EAAAANVZM-1_20150909_103440` | DPM.1.0 |
| openstick-mf601, -jz02v10, -ufi103s | `MPSS.DPM.1.0.c7-00193-M8916EAAAANVZM` | DPM.1.0 |
| openstick-sp970 / v10 / v11 | `MPSS.DPM.1.0.c7-00145-M8916EAAAANVZM` | DPM.1.0 |
| openstick-uz801 | `MPSS.DPM.1.0.r6-00002-M8916EAAAANVZM` | DPM.1.0 |
| wt86047 / wt88047 | `MPSS.DPM.1.0.1.c1-00126-M8936FAAAANUZM` | DPM.1.0 |

Swapping only `/lib/firmware` (the UFI003 DPM.2.0.2 set, `echo stop > .../remoteproc0/state`
first) is enough to change the reported revision — `UFI003_CT 20211210  1  [Nov 04 2016]` —
but the modem does not come up:

```
qcom-q6v5-mss 4080000.remoteproc: Booting fw image mba.mbn, size 234176
qcom-q6v5-mss 4080000.remoteproc: MBA booted without debug policy, loading mpss
--dms-get-operating-mode   -> offline
--dms-set-operating-mode=online -> QMI protocol error (52): 'DeviceNotReady'
--imsa-*                   -> InvalidServiceType
```

The shard set was complete and matched the layout above, so the load itself is
not the problem. The likely cause is that a DPM.2.0.2 modem also expects **its
own `modem_pr/mcfg` tree**, which lives inside the modem partition (the FAT16
`modem.bin`, `image/` + `modem_pr/`), and only `/lib/firmware` was replaced.
That tree is not in `/lib/firmware` and Linux does not load it; writing a
different FAT16 image to `mmcblk0p3` alone changes nothing either. Both halves
have to come from the same package, and that combination has not been tried
yet.

Either way the swap is destructive: it rewrote EFS, dropped the signal from
100 % to 7-10 %, and left the modem `searching` until `fsg`/`modemst1`/`modemst2`
were restored from backup.

Current state on MSM8916:

| Route | State |
| --- | --- |
| DPM.2.0.2 firmware | boots only as far as `DeviceNotReady`; untested with a matching `modem_pr` tree |
| IMS on the DPM.1.0 modem | no `imsa`/`ims` QMI service (`InvalidServiceType`) |
| PDC + carrier MBN | activation never commits, crash-loops (6.1) |
| CSFB to 2G/3G | the networks here are LTE only |

A second round shows the firmware itself is fine on this SoC. With the UFI003
modem partition (which carries the `modem_pr` MCFG tree) written to
`mmcblk0p3` **and** the UFI003 shards in `/lib/firmware`, the modem boots far
enough to answer AT:

```
ATI -> Manufacturer: QUALCOMM INCORPORATED   Model: 4094
       Revision: UFI003_CT 20211210  1  [Nov 04 2016 02:00:00]
       SVN: 01   IMEI: ...
AT+CREG? -> ERROR
AT+CSQ?  -> ERROR
AT+CPIN? -> +CME ERROR: SIM not inserted
```

So the firmware is MSM8916-compatible; the `M8936` in the build ID is a build
configuration name, not the SoC. But the NAS never comes up: `/dev/wwan0qmi0`
is never created and ModemManager reports no modem. That run had **no SIM**,
and `mcfg_autoselect_by_uim` is 05 (select by UIM), so the MCFG selection has
no IMSI to key on. This combination has to be retried with a SIM in the slot;
without one the experiment cannot distinguish "wrong tree" from "nothing to
select".

### 6.3 What the carrier configuration tree actually contains

The UFI003 MB V02 EDL package carries the full `modem_pr/mcfg/configs/mcfg_sw`
tree (3.8 MB, inside the FAT16 `modem.bin` partition, under `image/`). Worth
knowing before planning a VoLTE attempt:

- `china/cmcc`: 19 variants, including `csfb/dsds/volte_co` (49 888 B)
- `china/ct`: 14 variants (`3g`, `cg`, `srlte`, `srte`, `svlte`)
- `china/cu`: 4 variants, **all `csfb`** (drds 13 028 B, dsda 12 852 B,
  dsds 26 588 B, ss 19 132 B)
- the only VoLTE configs in the whole tree: `china/cmcc/csfb/dsds/volte_co`,
  `na/att/volte`, `na/tmo/volte_co`, `na/verizon/hvolte`

By string count, `cu/csfb/ss/commerci` has no `voice_domain_pref`,
`IMS_enable`, `ims_operation_mode`, `ims_hybrid_enable`, `qp_ims_reg_config`
and no `MMTEL`; `cmcc/csfb/dsds/volte_co` has all of them. So with a
CHN-UNICOM SIM this tree offers no VoLTE configuration at all, whatever modem
generation is running; the combination that works is the China Mobile one.

### 6.4 A China Unicom VoLTE profile exists outside this tree

`sbaresearch/mbn-mcfg-tools` mirrors Google Pixel MBN dumps. Under
`mbn/Google_MBN/20191005/…SDM670/mcfg_sw/generic/China/CU/Commercial/VoLTE/mcfg_sw.mbn`
there is a genuine China Unicom VoLTE profile, 45 956 B:

| check | result |
| --- | --- |
| format | ELF (normal MBN container) |
| `voice_domain_pref` | present |
| `IMS_enable` / `ims_operation_mode` | present |
| `qp_ims_reg_config` | present |
| APN string | `3gnet` |
| `46001` / `46000` | none - selection is by directory, not by PLMN inside the file |

So the four `china/cu/csfb/*/commerci/mcfg_sw.mbn` entries can be replaced with
this file and the UIM autoselect will hand a 46001 SIM a VoLTE profile. That
only helps once the firmware side (6.2) is up.

### 6.5 UFI003 firmware on an M8916 stick: boots, exposes IMS, then self-resets

With an eSIM present (`46001`, USIM ready, registration denied because the
eSIM is not provisioned) the UFI003 firmware plus the UFI003 modem partition
behaves like this on the mf32lt stick:

| step | result |
| --- | --- |
| QMI device | appears (`/dev/wwan0qmi0`), `Revision: UFI003_CT 20211210` |
| operating mode | `offline`; `--dms-set-operating-mode=online` -> `DeviceNotReady` |
| `--imsa-*` | `InvalidServiceType` (no EFS items yet) |
| `--pdc-list-configs=platform` | 0 - the `modem_pr` tree in `mmcblk0p3` is never read |
| after writing the four EFS items (6.1) | `--imsa-get-ims-registration-status` stops returning `InvalidServiceType` and answers `not-registered`; `--imsa-get-ims-services-status` lists SMS, Voice, Video Telephony, UE to TAS and Video Share (all `unavailable`) |
| `--pdc-load-config` with the Unicom MBN | succeeds (`Description: VoLTE-CU`, 45 956 B); `--pdc-activate-config` answers success and stays `Pending`, also across a reboot |

So the DPM.2.0.2 IMS stack is present and is gated by EFS, not by MCFG.
The blocker is that the modem never comes online. It is in a reset loop:

```
qcom-q6v5-mss 4080000.remoteproc: fatal error received: sys_m.c:603:
THIS IS INTENTIONAL RESET, NO RAMDUMP EXPECTED, smp2p write ret =
```

one reset every 20-60 s. Stopping the userspace watchdogs
(`modem-bearer-watchdog`, `cellular-data`, `mmcli -M`), removing the four EFS
items, or putting the stock modem partition back does not stop it. With the
stock firmware and stock partition the same stick has zero resets and runs
online, so this is the DPM.2.0.2 image resetting itself on this hardware, and
there is no ramdump to look at. Restoring stock (p3 + `/lib/firmware`) is the
only recovery.

## 7. Safety and privacy

- **Back up EFS before writes**: `modemst1`, `modemst2` (and `fsg`) as raw
  partition images. A bad MCFG activation can crash-loop the modem before QMI
  is up; only a partition restore fixes it.
- Do not activate MBNs from another modem generation.
- Keep the NV 2500 HiMI_OK guard (HiMI firmware) and its DIAG lock; space
  DIAG requests (`sleep 1`, timeouts).
- Never flash modem/firmware partitions casually; IMS needs none of that on
  the UFI003.
- EFS dumps, MCFG state (`mcfg_last_autoselect_iccid`), QMI/IMS logs and
  Asterisk logs contain the IMEI, IMSI, ICCID, phone number, IPv6 interface
  ids and P-CSCF addresses. Keep them on the device or in private storage;
  mask them in anything shared.

## 8. References

- postmarketOS OpenIMSD (`81voltd`, `qcom-imsd`): https://www.openimsd.de/pages/architecture.html
- MCFG MBN format: fenrir-naru/mbn_utils
- MCFG parsing/packing and per-carrier MBN collections (including
  `china/cu/commerci/volte`): https://github.com/sbaresearch/mbn-mcfg-tools,
  https://github.com/JohnBel/QualcommMBNs
- ASUS MSM8916 VoLTE MBNs: TheMuppets `proprietary_vendor_asus`,
  `8916_volte_modem/modem_pr/mcfg/configs/mcfg_sw/`
- This repo: `packages/ufi-voice` (`imsdcm`, `volte-setup`, `10-report-down`),
  `packages/diag-logtool`, `msm89xx/patches/873`–`875`,
  [UFI003_VOICE.md](UFI003_VOICE.md), [UFI003_MB_V02.md](UFI003_MB_V02.md)

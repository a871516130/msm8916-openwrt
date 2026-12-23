> 📖 **Full build & flashing guide →** <https://github.com/akbar-npj/msm8916-openwrt/wiki/Build-and-Flashing-Reference>

## v25.12.6-r11 (2026-12-24) — built from `main`

- 🗑 **The modem-native VoLTE stack is gone.** Every path to operator voice on an
  `MPSS.DPM.1.0` baseband was measured and each one is closed: the firmware carries the
  IMS code (`CPDPRATHandlerVoLTE`, `VolteAutoConfig`) but no carrier MCFG ships with it,
  loading one works (`Total configurations: 0 → 1`) and **activating it crash-loops the
  modem** (`mcfg_utils.c:186`, recovered only by rewriting `fsg`/`modemst1`/`modemst2`),
  and the default voice domain cannot be changed from the AP side (`voice_domain_pref`
  is ignored by the firmware, absent from both the EFS and the MCFG blocks). `ufi-voice`,
  `luci-app-ufi-voice` and the three kernel patches that wired the q6voice sound card
  (873 / 875 / 880) are removed, along with `KernelPackage/sound-msm8916-voice` and the
  now-dead `CONFIG_SND_SOC_QDSP6_Q6VOICE` plumbing. No board ships a voice sound card
  any more; the DSP voice session simply never had a call to serve.

- 📵 **SMS is removed as well, because neither transport works on this baseband.**
  NAS/CS is dead twice over: the CS domain is permanently `detached` (LTE-only, no SGs,
  and no 2G/3G to fall back to), so `mmcli --send` returns `QMI protocol error (47)`
  and raw `AT+CMGS` returns `+CMS ERROR: 500` even though the message store reports
  free slots. IMS SMS does work — `SIP/2.0 200 OK over IPsec`, three messages received
  and one sent with `202 + rp_ack` — but only when the IMS PDN takes the *primary*
  PDP, which means `ifdown modem` and no internet for as long as it runs; on the
  secondary netdev the P-CSCF never answers because BAM-DMUX exposes exactly one QMI
  endpoint. Shipping a SMS page that can only show an empty list and an error toast is
  worse than not shipping it, so `luci-app-sms-manager` is dropped too.

- 🎧 **The Bluetooth page loses its `Voice (Handsfree)` block.** With `hfp-ag` gone there
  is nothing to report: the HFP line, the voice-service line and the call-headset line
  are deleted from the device view and `audio_capability` / `audio` disappear from the
  rpcd status object. The section is now just `Connected Audio Devices`.

- 📦 **Smaller images.** 167 package files leave the tree, and no board pulls the voice
  module, `alsa-utils` or the two LuCI apps any more. Historical notes on the voice
  experiments stay in `Docs/UFI003_VOICE.md` and `Docs/IMS_VOLTE.md` as a record of what
  was tried, including the PDC crash that makes the DPM.1.0 path a dead end.

## v25.12.6-r10 (2026-11-24) — built from `main`

- 🆕 **New board: HM-MIFIB-V18** (`mifid`) — a battery MiFi with a 1.8" ST7735R LCD on SPI5,
  a PM8916 MPP backlight and SIM-rail GPIO hogs. It ships a framebuffer status dashboard
  (signal, battery, SIM/SMS/call tiles and popups) with a LuCI editor; the LuCI page is gated
  on the framebuffer, so boards without an LCD do not show it. The VoLTE stack is enabled on
  this image by default, and the modem's A2 power domain is pinned so the quiesce race that
  dropped the bearer on the V12 cannot fire on this board.

- 🔋 **Battery charge-limit logging.** The charge-limit monitor now logs every state transition
  (waiting / hold / charge / idle / unplugged) instead of only once at startup, and a stop or
  restart while holding restores the real charge current instead of capturing the 90 mA hold
  floor. The fix is in the shared `luci-app-battery` package, so it applies to every battery
  board, including **HM-MIFIB-V12** and HM-MIFIB-V18.

- 📶 **Wi-Fi station recovery.** A station that wedged in the 4-way handshake took nine minutes
  to come back; it is now re-armed in about 30 seconds, `DELETE_BSS` is retried and its handle
  dropped when it fails, and handshake-timeout reloads are counted so the recovery can tell a
  stubborn AP from a dead driver. A new default-on **probe-TX recovery** keeps the WCN3620 TX
  path alive with a periodic on-channel active scan — the only lever that clears the TX-path
  stall — and runs detached so a wedged scan cannot freeze the watchdog.

- 📞 **Calls were silent in both directions on a weak 4G signal.** The voice daemon chose the
  DSP voice session from the IMS registration state rather than the call's actual radio access.
  When a call fell back to 3G while IMS still reported registered, it was routed into a VoLTE
  session and no audio passed. The carrier RAT policy is now data-driven and configurable: the
  affected carrier is held on LTE, other carriers keep 3G/4G fallback, and a global UCI override
  lets you choose per device. Verified end-to-end with a real call — LTE throughout, audio both
  ways.

- 🎧 **One spurious error at the end of every call.** The DSP returns status `1` for a clean
  playback STOP, which the driver logged as `q6voice ... command 0x11239 failed with error 1`.
  The benign STOP status is now treated as success; call teardown is clean.

- 🌐 **IPv4 policy routing is enabled.** `IP_ADVANCED_ROUTER`, `IP_MULTIPLE_TABLES` and
  `IP_MROUTE_MULTIPLE_TABLES` are on, fixing builds that relied on multiple routing tables
  (#149).

- 🔀 **IPv6-only carriers get native IPv4 via CLAT (464XLAT).** Bearers that come up without an
  IPv4 address now get a NAT64/IPv4 translation path, so IPv4-only apps keep working.

- 📡 **The VoLTE/IMS stack ships on `jz0145` too**, alongside the main-stack improvements: the
  IMS service is published before LTE attach and IMS bearers are preserved across modem
  handoffs.

- 🗂️ **Carrier provisioning provisions the modem's default profile and refreshes the LTE attach
  context**, and activates the carrier MCFG so the modem runs its IMS stack.

- 🧰 **Also**: the publish-kmod workflow now resolves and bumps the package that actually owns
  each kmod (so published kmod versions no longer go stale); a stale modem index is re-resolved
  in `msm89xx-scripts`; the new-board generator produces correct DTS nodes and registration; a
  per-unit baseband identity recorder and manifests are added; and the shared LCD base-files
  changes carry board markers so the board-profile gate stays accurate.

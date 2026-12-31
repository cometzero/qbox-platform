# QBox Apollo Platform

## RSE provisioning on QVP

The v2.3 Baremetal launcher starts QBox in CM with virgin TP mode on
a cache miss. The RSE firmware consumes the combined message at SRAM1
offset `0x20000`. SAM holds its configuration request on DMA-350 input 4
until the DMA controller acknowledges it. The LCM handles secure
provisioning reset, TCI selection, key zero counts and CM to DM to SE
transitions. The integrity checker computes or compares zero counts
through the RSE router for the supported SRAM and OTP windows.

The launcher stops this pass after BL2 decryption, validates the UART
sequence and OTP layout, then starts a fresh SE boot. This exercises the
development TCI flow. It does not qualify PCI provisioning, hardware
entropy, physical OTP programming or reset timing.

## Safety Island firmware handoff

In the full system, RSE BL2 populates CL0 and CL1 LLRAM before release.
Each local `addrtr` exposes the first 8 MiB of the corresponding 16 MiB
host memory. The target accepts offsets and the translator clips DMI
grants and invalidations to the local window.

| Cluster | RSE host base | Local base |
| --- | --- | --- |
| CL0 | `0x4000120000000` | `0x120000000` |
| CL1 | `0x4000140000000` | `0x140000000` |

The PPUs release the cores without overwriting the authenticated bytes.
Only direct Zephyr boot creates a private CL1 memory and file loader.
The full-system runner still checks the Zephyr ELF against its binary and
sets RVBAR from its entry point. Firmware updates must preserve that entry
address until the platform supports selecting RVBAR from the active image.

## Zena CSS v2.3 Cfg2 guest device tree

Linux and TF-A HW_CONFIG use the same four-core `apollo-qvp.dtb`.
Cfg2 CMU1 (SCMI) and CMU2 (HIPC) expose a 64 KiB SSC/RSC block before
each PBX/MBX on both sides. The AP uses `0x40030000/0x40060000` and
`0x400c0000/0x400f0000` respectively, matching FVP. The ATU windows and
SPI pairs 112/113 and 120/121 are unchanged. QVP retains its 1000 ms
SCMI timeout. The SMMU event interrupt uses SPI 68 (INTID 100,
rising edge), matching Cfg2 FVP. PMCG uses SPI 64. The second DRAM bank
starts at `0x880000000` and spans 22 GiB. The default Linux command line
limits total memory to 4064 MiB.

The QVP board DTS enables the GPEX host at `0x43b50000`. All 16-bit PCI
Requester IDs map directly to SMMU StreamIDs and ITS DeviceIDs. The
loopback EPC and NVMe use the
default DTB with their respective launch options. GPIO, I2C, SPI, audio,
DMA controller and extra UART tests still require a custom device tree.
MPAM remains outside the PMU implementation.

## Cfg2 performance monitoring

- Cortex-A720AE uses per-CPU A64 retirement events in MTTCG. The PMU
  overflow PPI uses INTID 23. SPEv1.0 uses INTID 21 and writes 64-byte
  records for non-secure execution. The model covers common scalar and
  SIMD loads and stores and branches. SPE records do not carry
  synthetic cache miss or latency values.
- A64 L1D accesses and refills (0x04 and 0x03) use per-core 64 KiB
  four-way tags. With DSU monitoring enabled, misses in the private
  512 KiB eight-way L2 reach the shared 4 MiB 16-way L3. The cluster
  PMU counts L3 accesses and refills (0x2b and 0x2a). The cluster owner
  AP CPU 0 drives SPI 184 on enabled DSU counter overflow. An
  individual CPU power cycle clears only its private tags. A system
  reset clears the DSU registers, shared tags and interrupt output.
  Common scalar and SIMD loads/stores and DC ZVA update LRU tags
  for the first 64-byte virtual line while counting. This omits
  physical aliases, coherence, prefetch and cache timing.
- The SystemC MMU-720AE backend provides a TCU and five TBU PMCG
  banks with 32 counters each, a global StreamID filter and SPI 64.
  PCIe LTI00 uses TBU 2. The TCU sees one request per TBU transfer.
  The other four inputs are exercised by `mmu720ae-pmcg-tests`.
  The QVP sysbus UFS controller bypasses the PCIe SMMU.
- The AP view of `host_cmn_cyprus` at `0x100000000` exposes discovery
  and PMU registers. SPI 17 signals overflow. The DTC clock is 1 GHz
  in simulated time. HN-S cache events use direct-mapped 4 MiB tags
  on successful TLM transfers. QBox sends a zero-length DMI request
  for each peripheral DMA mapping. A grant allocates only the line
  containing the start address. CPU DMI accesses and subsequent
  accesses through an existing mapping bypass the tags. The counts
  cannot measure bytes transferred or completed DMA operations.

## SoC, virtual platform and board composition

`apollo-qvp-saturn-v.lua` is the canonical full-system entry. The previous
`apollo-qvp.lua` forwards to it. `apollo-qvp-linux.lua` selects the AP-only
profile with explicit firmware substitutes.

- `soc/apollo.lua` owns complete SoC construction and domain wiring.
  `soc.default_config()` supplies independent model defaults; `soc.create()`
  produces the hardware descriptor without VP/board imports or host input.
  Addresses and IRQ constants remain local to their hardware modules.
- CPU modules own the minimum QEMU instances needed by CPU/device models.
  Hardware reset belongs to each domain's `system.lua` and the fabric reset
  list. Essential QEMU reset adapters belong to SoC hardware as well.
- `vp/composition.lua` configures model choices, invokes SoC construction, then
  applies domain overrides. VP owns QEMU execution policy, loaders, host
  backends, diagnostics, acceleration, virtual/test devices and reset workarounds.
  It does not repeat hardware assembly.
- `vp/profiles/full-system.lua` attaches board, backend and debug services.
  `vp/profiles/linux-direct.lua` applies AP-only firmware substitutes.
- `board/saturn-v.lua` attaches EEPROMs, PCA9539, TPS6594 and their I2C buses.
  EEPROM reset participation is attached with board population.

A standalone descriptor can be generated directly:

```lua
local soc = dofile("path/to/apollo/soc/apollo.lua")
local config = soc.default_config()
platform = soc.create(config)
```

The default contains 16 AP CPUs, RSE and both SI clusters. It selects SystemC
flash/crypto, disables optional DMI and trace, and has no firmware loaders,
host files or board devices. SI entry zero is an unprogrammed model value,
not a qualified silicon reset vector. Descriptor construction does not imply
firmware boot or board completeness; execution profiles supply those inputs.
`config.options` exposes supported model choices. VP changes those choices before
construction and applies execution-only properties afterwards. RSE local placement
is derived from its flash/crypto choices; complete SoC creation requires AP CPUs.

Includes are source-relative literal `dofile` paths. Modules return local tables
or functions; only the fully composed `platform` is exported globally to QBox.
File hierarchy does not add CCI containers: `platform.ap_cpu_0` and the existing
nested `platform.rse_cpu_pass` paths remain unchanged. Reset fanout order, address
views and constructor priorities are preserved. Native Lua evaluation failures
must stop startup before CCI export.

Board population preserves the current QVP setup. Saturn-V schematic fidelity
is unverified. SI PMIC host transport is explicitly a VP extension. Native audio
adaptation runs after AP address routing to preserve the current descriptor and
model socket contract; it is isolated in `vp/backends/audio.lua`.

The workspace `doc/soc_plan/` documents ownership, style, migration and validation.

AP compute and SI CL0/CL1 are incrementally moving hardware definitions into
the Lua module that consumes them. Single-owner addresses, window sizes and
AP IRQ values are file-local `UPPER_SNAKE_CASE` constants next to the device
construction code. AP `_SPI` values retain their zero-based SPI socket numbers;
CPU `_INTID` values retain architectural PPI numbers.

SI IRQ constants live with each consuming CPU, device or VP extension.
SPI constants are architectural INTID minus 32; PPI constants retain INTIDs.
CL1 and AP no longer obtain IRQ helpers through CL0. The former common route
table and startup validation are removed. `tests/test_apollo_soc_layout.py`
checks actual composed connections, GIC ownership, SPI bounds/duplicates and
CPU PPIs, including external vMCU configurations and negative mutations.
This is test-time validation, not a replacement startup validator.

System management uses `system.lua` for PPU/SCR/reset and the shared CSS
counter, `interconnect.lua` for its three ATUs, `memory.lua` for shared SRAM
and AP/RSE pointer-access memory, and `io_peri.lua` for GPIO. Its cold reset
adapter is attached by SoC composition.
MHU definitions remain in `rse_si_mailbox.lua`, `ap_si_mailbox.lua` and
`ap_rse_mailbox.lua`. Each file owns its local address/IRQ constants;
`constants.lua` and the unused, inaccurate `ownership` table are removed.
The aggregator preserves object definition order. AP/SI routing finalization,
mailbox reset properties and the single CSS counter provider remain unchanged.

RSE uses `cpu.lua`, `system.lua`, `security.lua`, `memory.lua`, `boot.lua`,
`io_peri.lua` and `interconnect.lua`, composed by `rse.lua`. Hardware constants
are local to each consuming file; shared values are temporarily duplicated.
Option-dependent VM size and VM1 base are calculated during creation.
`system.lua` owns timers, mailboxes and SYS/RSS versus AON reset assembly.
SoC owns required QEMU device reset adapters.
Boot ROM and flash devices live in the SoC `boot.lua`; firmware image loading
and diagnostics remain in `vp/rse/boot.lua`. Existing CCI paths are unchanged.

AP compute uses CPU, system, safety (FMU/SBIST), memory, boot, I/O, PCIe and
interconnect modules. `system.lua` owns GIC/ITS, SMMU/TBU, timers, watchdogs
and SID, with separate definition functions preserving composition order.
`map.lua` is removed; each consumer owns its constants, with temporary
copies for shared values. Active GIC geometry follows the configured CPU count.
CPU reset and common fanouts are assembled by the SoC system and fabric modules.
`interconnect.lua` replaces `address_view.lua` and still connects the final AP
view after RoS and system management exist. Mailbox/PPU ownership and global
reset targets are unchanged. VP code retains firmware loading and test devices.

SI CL0 combines GIC/multiview, timer/watchdog, SCR/system ID and PLL definitions
in `system.lua`. SMCF monitors belong to `safety.lua`; power, mailbox, memory,
CPU, I/O and interconnect remain separate. `hardware.lua` is removed and each
consumer declares its constants, retaining shared address arithmetic locally.
The protected CPU path, GIC view priorities and PPU load/reset timing are preserved.
The domain aggregator constructs host windows before the cluster hardware.
Firmware loading and PMIC/vMCU execution extensions remain under `vp/`.

The SMD SMCF MGI and the four AP-cluster MGIs each sample twelve unsigned
8-bit monitor values. The Apollo FVP supplies synthetic sensor data for this
profile. QVP generates reproducible raw monitor inputs from `source_seed` or
accepts three packed 32-bit words through the `sample_words` CCI parameter.
The model schedules samples against a fixed 125 MHz reference clock.
The QVP firmware programs 8,000,000 cycles (64 ms) per sample. It waits
for the first AP boot-core ON after ATU setup, then follows SYSTOP.
The `host_smcf_mgi-sampling` test checks the DMA and IRQ deadlines in
SystemC simulation time.
On system reset the five MGIs stop sampling, mask and clear pending
interrupts, and invalidate incomplete DMA frames before the SI GIC reset
request. Completed DMA writes remain in SRAM. AP-only reset leaves these
SI-owned monitors running.

| Monitor | DMA route to SMD SRAM | SI CL0 interrupt ID |
| --- | --- | --- |
| SMD | SMD Expansion ATU, SRAM offset `0x2000` | 288 |
| AP cluster `i` | AP ATU, SRAM offset `i * 0x100` | 360, 362, 364, 366 |

Firmware programs each MGI's period, write address, DMA header, and interrupt
mask. The MGI writes the end count after the payload. The SCP reads the
completed sample through its SI ATU window and computes the SCMI telemetry
values in its own service. The model covers functional sampling and delivery.
Physical sensors, PMU-derived activity counts and monitor conversion latency
require independent models.

SI CL1 keeps CPU, system, power, mailbox, memory, I/O and interconnect modules.
`system.lua` owns the GIC distributor/redistributors; `vp/si_cl1/reset.lua`
finalizes the ordered SI execution reset. PPU definitions stay in `power.lua` and
CL0-controlled PPU definitions stay with CL0. `hardware.lua` is removed;
constants belong to consumers. The SI CL1 HIPC bridge belongs to
`interconnect.lua`. Four-core topology, IRQ bindings, reset order and
VP firmware loading are unchanged.

## PSCI 종료 시 AP 전원 정책

Apollo QVP TF-A는 system-off/reset/reset2의 primary CPU와 종료 SGI를 받은
secondary CPU에서 `plat_css_prepare_cpu_shutdown()`을 호출한다. 이 hook은
SCMI core OFF를 요청하고 cluster는 RUN으로 유지한다. SCP의
`graceful_core_off`가 먼저 PPU OFF_LOCK을 준비하고, CPU의 최종 powerdown
WFI 후 static OFF로 완료한다. primary는 SCMI 응답을 받은 뒤 system request를
보낼 수 있으므로 RSE 종료 알림 및 reset 경로가 유지된다.
SCMI core OFF는 비동기 요청이므로 PD event enqueue만으로 준비 완료를 판단하지
않는다. enqueue 성공 후 Apollo의 `scmi_pd_prepare_async_response()`가 secure
PSCI/AP core/core-only OFF 요청을 arm하고 나서 성공 응답을 보낸다. enqueue
실패 시 PPU를 변경하지 않으며 CPU_ON, suspend, cluster/system OFF와 다른
agent의 요청은 기존 처리를 유지한다.
AP cluster/core PPU의 INTID 260–279는 SCP의 SI GIC View1 소유권 목록에
포함되어야 한다. 이 매핑이 없으면 PPU ISR의 DYNAMIC_MIN이 발생해도 View1의
GIC enable/routing 설정이 적용되지 않아 OFF 완료 및 후속 CPU_ON이 막힌다.
SCP는 해당 IRQ에서 기존 OFF 완료 처리를 수행하며 polling 우회는 사용하지 않는다.
현재 TF-A의 `HW_ASSISTED_COHERENCY=1`에서는 core CPU_SUSPEND가 SCMI core
OFF를 전송하지 않는다. 비-HAC 구성의 suspend 인코딩도 SLEEP(2)이므로
terminal OFF(0) hook과 구분된다. `cpuidle.off=1` 이미지에서의 부팅/hotplug는
깊은 CPU idle의 guest runtime 검증을 대신하지 않는다.

종료에 dynamic idle OFF만 사용하면 남아 있는 GIC wake가 cold loader 없이
CPU reset을 해제할 수 있다. trusted mailbox가 이미 0이면 BL2가 재진입하여
`mmap_add_region_ctx` ASSERT를 일으킨다. 검증 시 Linux `Power down` 및 RSE
`System shutdown complete`뿐 아니라 AP PPU OFF와 이후 `warm-resume` 부재를
확인해야 한다. 이 계약은 AP 코어의 기능적 종료이며 PMIC rail-off 또는
전체 SoC의 물리적 전원 차단을 입증하지 않는다.

`QBOX_APOLLO_AP_PPU_TRACE_OFF_LOCK=true`는 켜진 AP 코어에 OFF_LOCK을
설정한 시점부터 리셋 해제까지 해당 PPU의 접근과 신호를 기록한다.
이미 꺼진 코어를 클러스터 유휴 전환 중 잠그는 경우는 추적을 시작하지 않는다.
잠금 해제 쓰기의 `pwsr` 값은 쓰기를 처리한 직후의 모델 상태다.
추가 MMIO 읽기는 발생하지 않는다.
코어별 기록 한도는 `QBOX_RDASPEN_HOST_PPU_TRACE_LIMIT`을 사용한다.
전체 PPU 추적은 기존 `QBOX_RDASPEN_HOST_PPU_TRACE=true`로 선택한다.

2026-11-05 AutoSD full-system 검증에서 4 CPU 부팅, 기본 health, CPU1
offline/online 및 정상 poweroff가 통과했다. AP0–3 각각 OFF_LOCK → powerdown →
reset assert → DYNAMIC_MIN IRQ ack → static OFF readback → unlock 순서를
확인했고 이후 warm-resume/reset release와 BL2 ASSERT는 없었다. platform
manifest SHA256은 `7857c89c81361bcac7996430fd6e3f1bca3f3a9a8550abcf75fa07aea510c1a0`이다.
workspace의 `build/qbox-apollo-qvp/autosd-yocto-rpm-validation/` 아래
`poweroff-final-ppu-review.json`에 CPU별 원본 trace 행과 판정을 기록했다.
같은 firmware로 WD04도 통과했다. 실제 WS0 → WS1 → reset-clear 후 AP boot
epoch가 1에서 2로 바뀌고 새 Linux `boot_id`, health 및 HIPC 3/3 복구를
확인했다. host process와 RSE/SI boot epoch는 유지됐으며 SI0 watchdog IRQ도
다시 활성화됐다. 결과는 workspace의
`build/qbox-apollo-qvp/autosd-yocto-rpm-validation-checks/watchdog-wd04-704d6a0da9d441dc86b7dd61c9aed7b1.json`이다.
일반 Reboot도 새 boot epoch 3 및 readiness PASS를 확인했다
(job `4cd92aca15e741538fc6baae0956e038`). 깊은 idle runtime 검증은 `NOT_RUN`이다.

## Optional external TC397 UART

Set `QBOX_APOLLO_VMCU_UART_ENDPOINT=127.0.0.1:44001` to connect AP DW UART2
(`0x301c0000`, GIC SPI 332 / INTID 364) to an independently launched vMCU
emulator. The endpoint must be IPv4 loopback with a decimal port in `1..65535`;
an empty or malformed value fails Lua configuration. Leave the variable unset
to retain the default UART2/3 loopback. AP CPUs must be enabled.

The same option applies to `apollo-qvp-saturn-v.lua` and the AP-only
`apollo-qvp-linux.lua`. `vp/options/vmcu.lua` validates the option;
`vp/backends/vmcu.lua` binds `platform.ap_dw_uart_2.backend_socket` to
`platform.vmcu_uart_socket.biflow_socket`. The existing `char_backend_socket`
connects as a TCP client (`server=false`, `nowait=true`, `sigquit=false`).
UART3 uses a write-only `/dev/null` file backend with an empty `read_file`, so
it remains bound without growing a log or injecting an EOF byte. UART0/1,
their DMA requests, PL011 consoles and audio remain unchanged.
The aggregate Apollo build includes `char_backend_socket`.

Start TC397 with a corresponding QEMU chardev, for example:

```bash
qemu-system-tricore -M KIT_AURIX_TC397B_TRB -display none -monitor none \
  -kernel vmcu.elf \
  -chardev socket,id=vmcu,host=127.0.0.1,port=44001,server=on,wait=off \
  -serial chardev:vmcu
```

For the workspace Zephyr vMCU application, serial0 is the binary AP link and
serial1 (ASCLIN1) is the shell. The root `run_qbox_yocto.sh --bsp` launcher starts
both emulators and connects serial1 to an interactive tmux pane. The launcher
uses a private unsigned BSP UKI copy to enable the AP peer through the
`apollo.vmcu=1` boot argument. With `--no-vmcu`, UART2/3 remain available for
loopback tests without a peer process. Details and validation are in the
workspace `doc/vmcu/zephyr-implementation.md`.

Run QBox with the endpoint variable in its environment after starting that
listener. This is a byte transport between independently timed processes.
The backend drops transmit bytes while disconnected; no startup, restart or
delivery guarantee is implied. Firmware must frame messages, validate them,
and detect missing heartbeats. AP reset does not flush TCP/backend ingress;
protocol epochs must reject stale frames after reboot. Reconnect, latency and fault recovery require
runtime tests. No CAN, SIL Kit, physical UART timing or PMIC control is added
by this option. UART2/3 loopback tests must run with the option unset.

The `apollo-vmcu-config` CTest evaluates both complete Lua profiles, rejects
invalid endpoints/conflicting bindings, and checks that all unrelated
descriptor fields remain unchanged. It is configuration evidence; runtime
traffic and heartbeat results belong in the workspace `doc/vmcu/` records.

## Optional SI CL0 safety UART and independent vMCU GPIO

The Saturn-V full-system profile accepts two additional distinct loopback TCP
endpoints. They are independent of the AP management UART and require no AP
CPU to be running. The SI PL011 and PL061 remain mapped with endpoints unset,
because SCP accesses their registers on every boot. The UART then uses a sink
without input and the GPIO retains board pull defaults. No external socket or
reset-driving adapter is instantiated without its endpoint.

| Environment variable | QVP device | SI interrupt | TC397 side |
| --- | --- | --- | --- |
| `QBOX_APOLLO_VMCU_SAFETY_ENDPOINT` | PL011 `0x2a820000`, 64 KiB | INTID 41, SPI 9, View1 | ASCLIN2, third QEMU serial backend |
| `QBOX_APOLLO_VMCU_GPIO_ENDPOINT` | PL061 `0x2a830000`, 64 KiB | INTID 42, SPI 10, View1 | PORT0 independent GPIO chardev |

These addresses/interrupts are QVP extensions, not physical RD-Aspen assignments.
`vp/extensions/si-cl0-vmcu.lua` owns their wiring. The existing SI console at
`0x2a400000`, PMIC I2C at `0x2a800000`, and PMIC fault GPIO at `0x2a810000`
retain their existing ownership. Safety firmware reports the existing SI CL0
PFDI monitoring result over the safety UART; the QBox model does not manufacture
an AP health decision. Both new interrupt sources support a driver using IRQs;
the initial SCP safety application polls them.

| PL061 pin | Direction from SoC | Signal | Board default |
| --- | --- | --- | --- |
| 0 | Output | `SOC_ERROR`, safety firmware toggles while ready | Low |
| 1 | Output | `SOC_PWR_REQ` | Low |
| 2 | Output | `IST_DONE_N` | High, inactive |
| 3 | Input | `SOC_RESET_N` | High, reset inactive |
| 4 | Input | `MCU_SOC_WAKE` | Low |

`vmcu_gpio_bridge` translates the independent chardev's fixed eight-byte
snapshots into real PL061 signal sockets. Frames contain `G P`, version 1,
direction `I` (QBox to MCU) or `O` (MCU to QBox), LE16 levels, and LE16
drive/valid mask. QBox owns mask `0x07`; MCU owns mask `0x18`. MCU undriven pins
use the board pull defaults, so TC397 reset-time `OUT=0` with floating IOCR
cannot reset Apollo. Out-of-contract masks and malformed frames do not renew
the transport lease; receive framing uses at most seven retained bytes.

Snapshots repeat every 100 ms of host time and follow local changes. QBox also
responds to valid MCU snapshots to restore its levels after reconnect. After
one second without a valid MCU snapshot, QBox releases MCU drive and restores
reset-inactive/wake-low defaults. The existing socket backend has no connection
notification: this is bounded transport-loss recovery, not immediate physical
disconnect detection. Independent emulator clocks and host polling do not
model electrical timing or synchronized simulation time.

`SOC_RESET_N` is inverted once at the board bridge into the dedicated
`host_reset_ctrl.vmcu_reset` input. The reset arbiter ORs it with existing AP
reset sources and records the external-reset syndrome. Its existing AP cold
reset fanout leaves SI CL0, SI CL1, PMIC and the external MCU running. Releasing
the MCU request cannot clear another asserted reset source. The SCP vMCU service
accepts a rising wake edge after a verified AP-core-only shutdown and uses the
existing RSE BL2 reload, AP context reset and watchdog rearm path. SYSTOP, SI,
RSE, PMIC and the MCU remain running. SC7, rail sequencing and physical
power-state parity are not implemented. Full-system resets reset the added UART/PL061; AP-only
resets preserve this SI safety channel.

Focused checks are `vmcu_gpio_bridge-tests`, `zena_reset_ctrl-tests` and
`apollo-vmcu-config`. They exercise inactive startup, fragmented framing,
drive ownership, reset/wake levels, transport timeout/reconnect, wired-OR reset
ownership, Lua maps and PMIC/console preservation. Whole-system runtime evidence
is recorded separately in the workspace `doc/vmcu/` documents.

The workspace `./run_qbox_yocto.sh --bsp --sil-kit` option starts the external
TC397 Zephyr application, a native SIL Kit CAN participant and a vehicle restbus
participant. The TC397 M_CAN model provides message RAM, filters, RX/TX FIFOs
and interrupts to the real Zephyr driver. CAN frames cross a bounded socket
transport; transmission completion comes from the SIL Kit acknowledgement.
Neither SIL Kit nor TriCore is linked into the Apollo QBox process. The default
profile does not require the SIL Kit SDK. This asynchronous simple-CAN profile
does not model physical ACK, bus arbitration timing or synchronized FTTI.

The MCU can query the SI-owned TPS6594 rail settings and live fault status over
the safety UART, request AP recovery, and arm graceful AP shutdown. The AP UART
peer drains its response before invoking Linux poweroff/PSCI. SI confirms all
AP core power domains are off before driving IST_DONE_N low; SOC_PWR_REQ stays
high until wake. PMIC readback does not establish rail gating or measured voltage.
See `../../../../../doc/vmcu/can-and-services.md` for commands and runtime evidence.

## AutoSD monitor and optional QMP

AutoSD launchers accept `--monitor-port PORT` and bind the monitor to IPv4
loopback. The AP-only profile exposes status with runtime mutation disabled;
full-system injection requires the explicit `--runtime-injection` option.
The launch manifest records domain CPU/instance paths and a separate runtime
manifest verifies the listening process using Linux socket inodes and process
start times. An occupied port is an error, not an existing session to adopt.

`--qmp` adds one QMP component per present domain (AP, or RSE/SI CL0/SI CL1/AP).
The launcher creates a private mode-0700 directory with short unique Unix socket
paths. Components bind their actual QemuInstance and own the Unix client;
dashboard queries use the monitor biflow, e.g.
`platform.si_cl1_qmp.qmp_socket.qmp_socket_router`.
QMP is opt-in and does not qualify global pause, coherent register snapshots,
or hardware timing fidelity. Read-only command allowlisting belongs to the
dashboard adapter. The manifest records expected biflows; clients must discover
their runtime presence before reporting availability.

## Yocto unit tests

The native provider enables tests by default. Its `do_check` task builds and
runs only qbox-platform tests after `do_compile`, before
`do_install`; compilation errors and test failures stop the recipe.

```bash
./yocto_build.sh --keep-conf qbox-apollo-qvp-native
./yocto_build.sh --keep-conf qbox-apollo-qvp-native -c check
```

Platform coverage includes the registered SystemC component, UART,
four-CPU timer, and core-selection configuration tests. The legacy
`tests/components/CMakeLists.txt` also names old core-test copies; those
are not added alongside the authoritative core suites. Platform-owned
tests use the root CMake list, including the renamed `apollo-*` UART tests.
The Yocto recipe defaults `QBOX_CORE_TEST_DIRS` to empty, so core suites
are not configured, built, or run unless explicitly selected. The standalone
CMake default remains `components`, `sync`, `utils`, and `qbox`. When enabled
through Yocto, CPU tests are restricted to `aarch64`. Existing feature/platform gates still apply: Python binder is
disabled, DMI-reset firmware and display tests are macOS-only, and the
legacy synchronization `checker` executable has no registered CTest.

The Yocto CPU matrix defaults to `multithread-freerunning`, 1/2/4 CPUs, and
`quantum_keeper` (`QBOX_ENABLE_MCIPS_TESTS = "OFF"`). Individually registered
CPU regression tests retain their own scheduling parameters. Standalone QBox
keeps its original multi-architecture/multi-policy defaults. To select suites
and test names, set these recipe-scoped values in `build/conf/local.conf`:

```bitbake
QBOX_CORE_TEST_DIRS:pn-qbox-apollo-qvp-native = "components/i2c components/spi"
QBOX_CORE_TEST_REGEX:pn-qbox-apollo-qvp-native = "^(dw-apb-i2c-tests|dw-apb-ssi-tests)$"
```

For component coverage plus AArch64 CPU tests, including different CPU counts:

```bitbake
QBOX_CORE_TEST_DIRS:pn-qbox-apollo-qvp-native = "components sync utils qbox"
QBOX_CPU_TEST_ARCHS:pn-qbox-apollo-qvp-native = "aarch64"
QBOX_CPU_TEST_SYNC_POLICY_COMBINATION:pn-qbox-apollo-qvp-native = "multithread-freerunning"
QBOX_CPU_TEST_NUM_CPU_COMBINATION:pn-qbox-apollo-qvp-native = "1 2 4"
QBOX_ENABLE_MCIPS_TESTS:pn-qbox-apollo-qvp-native = "OFF"
QBOX_CORE_TEST_REGEX:pn-qbox-apollo-qvp-native = ".*"
```

These are space-separated BitBake lists (semicolon-separated for direct
CMake configuration). Adding synchronization policies or enabling MCIPS
expands the CPU matrix; it is not covered by the default-profile result.

The native recipe excludes cases measured at **5 seconds or longer** in the
default profile. The initial 2026-09-09 timing measurement excluded 26 slow
core cases (the router cache benchmark and 25 CPU cases). Subsequent repeat
testing also quarantined `aarch64-managed-uart-fifo-closed-writer` and
`aarch64-managed-timer-wfi-timer-wake` for intermittent post-simulation hangs.
The historical 2026-09-09 selection was 55 platform and 60 core tests,
including 11 AArch64 CPU cases. When these core suites are enabled, the
28 excluded cases remain configured and compiled;
exclusion is not a fix or a PASS. PL061's asynchronous-reset test race was
fixed and that test remains enabled.

`QBOX_CORE_TEST_SLOW_REGEX` and `QBOX_CORE_TEST_UNSTABLE_REGEX` separately
record slow and unstable cases. `QBOX_CORE_TEST_EXCLUDE_REGEX` combines both
by default and can explicitly override the entire exclusion policy;
`QBOX_APOLLO_UNIT_TEST_EXCLUDE_REGEX` is available for platform exclusions
(empty by default). The recipe records matching cases in
`qbox-core-unit-tests.excluded.list`. To deliberately include all core tests
for diagnosis, first select the core directories as above, then set:

```bitbake
QBOX_CORE_TEST_EXCLUDE_REGEX:pn-qbox-apollo-qvp-native = ""
```

Timing is host/profile-dependent, so changed configurations need a new
measurement. `QBOX_APOLLO_UNIT_TEST_TIMEOUT` defaults to 5 seconds for tests
without an explicit CTest `TIMEOUT`; it is not a replacement for the
measured exclusion list, nor an override of per-test timeouts.
Long-timeout repeat diagnostics and quarantine evidence are documented in
the workspace's `doc/qbox/unit-test-stability-2026-09-09.md`.

Directories are relative to `qbox/tests/` and control configuration and
compilation. The CTest regular expression controls execution only within
those directories; it does not filter platform tests. Invalid directories
or a regex matching no tests fail the build. An empty directory list
explicitly disables core tests. `QBOX_APOLLO_RUN_UNIT_TESTS = "0"` disables
all provider unit tests.

The task writes separate `qbox-platform-unit-tests` and
`qbox-core-unit-tests` `.list`, `.log`, and JUnit `.xml` files into the recipe
`temp/` directory alongside `log.do_check`. A stamped task may be skipped;
to force a repeat, initialize the build environment and run
`bitbake qbox-apollo-qvp-native -c check -f`.

## Runtime

### Direct Linux profile

The workspace `./run_qbox_linux.sh` launches `apollo-qvp-linux.lua` with the
deployed Apollo kernel and the Yocto root filesystem.
The product profile mounts the writable `rootfs` partition of the WIC
(`/dev/vda2`) without an initramfs. Use `--copy-disk` to preserve the deploy
image. The default product command line adds `cpuidle.off=1` because direct
PSCI lacks the DT's power-down states. Explicit `--bootargs` are passed through.
`./run_qbox_linux.sh --bsp` boots the BSP initramfs and attaches
 `nexios-bsp-initramfs-apollo-qvp.wic` as `/dev/vda` (boot and misc partitions).
The root remains the initramfs; the BSP WIC is not a product root filesystem.
`--rootfs PATH` overrides the disk source for either mode.
AutoSD uses the full-system `run_qbox_autosd.sh` launcher. This direct Linux
profile supports only product and BSP boot, with Linux entry `0x80200000`.
The BSP path runs the original `/init` without an init overlay. Selftest failures enter
the original `nexios-bsp-failed#` UART shell and remain FAIL in `bsp_selftest`;
they do not prevent an AP boot smoke PASS. Network/SSH setup is not reached
on that failure path.
The tmux console uses a 70% upper UART pane and two equal lower panes for
the QBox log and an interactive host shell. Click a pane to select it; F12
stops QBox and closes the session. Its private key table preserves other
sessions' key bindings. `--headless --exit-after-pass
--timeout 180` provides a bounded boot smoke test. Outputs and the exact
launch plan are retained under `build/qbox-apollo-qvp/linux-*`.
`--headless` also prints live UART output; `--timeout` stops the emulator
in either tmux or headless mode. `linux-uart.log` retains the console and
`qbox.log` retains line-buffered platform output and runner lifecycle events.
Append commands to `linux-uart.in`. In this profile all AP quantum keepers
can stop during idle. QBox's `realtimelimiter` bounds the advance of SystemC
time while the AP sleeps so UART polling, RPMsg and timed GPU work can
continue when the AP resumes. Its initial check interval is 10 ms.
Linux mock MHU/SCMI/SI tracing is disabled by default. The launcher defaults to global INFO
(`--log-level 4`); module-specific quiet settings still apply. Use
`--domain-trace` to enable mock transport tracing.
The shared network default forwards host TCP port 2222 to guest SSH. For
concurrent instances, select a different `QBOX_APOLLO_NETDEV` host port or
use `QBOX_APOLLO_NETDEV=type=user` to omit forwarding. Existing tmux sessions
are not replaced; select another `--session` name when necessary.

`apollo-qvp-common.lua` shares AP/RoS and board construction with the full
system. The Linux entrypoint replaces firmware reset/domain connections
after construction; the hardware block Lua files remain authoritative.
The root shell script delegates to `scripts/run/run_qbox_linux.py`, which
copies the DTB and calls `linux-boot/prepare.py` to build the SRAM payload.
The source disk is used directly by default; `--copy-disk` creates a private
run copy. Guest writes affect the selected disk.
The payload starts at `0x000f0000`, updates initramfs bounds in the in-memory
DTB with libfdt, and enters Linux at non-secure EL2. The launcher defaults to
four CPUs (`--cpus 1..16`) and records the final command line in
`launch.json.bootargs`. The payload helper does not configure CPUs or disks.
See `linux-boot/README.md` for the toolchain requirements and boot ABI.

The AP-only CMN PMU window at `0x100000000` uses SPI 17 without the SI
configuration interface or the full-system DRAM observer. The launcher
uses the deployed `.qboxconf` GPU settings. With the Panthor image and
`apollo-qvp-panthor.dtb`, verify the guest render driver and compute path with

```sh
readlink -f /sys/class/drm/renderD128/device/driver
export RUSTICL_ENABLE=panthor
. /etc/profile.d/opencl_rusticl_config.sh
opencl-helloworld
opencl-simple-example
```

Expect the `panthor` driver, a Mali-TMEx GPU, result 1234 and successful
vector validation. This profile uses the QBox functional scheduler.

RSE, SI CL0 and CL1 firmware do not execute in this profile. SystemC MHU
responders supply mock SCMI and RSE responses; unknown SMC services go through
the optional QEMU-to-SystemC `apollo_linux_stub` bridge and return
`NOT_SUPPORTED`. QEMU implements PSCI CPU startup. These are explicit mocks:
successful replies do not qualify firmware, cross-domain timing, power,
reset, secure services or FVP parity. Use `apollo-qvp.lua` for those workflows.
The direct Product launcher adds `modprobe.blacklist=pfdi_misc` to its default
command line. TF-A is absent, so PFDI is unsupported here. Explicit
`--bootargs` replace the defaults. The BSP initramfs, full-system boot and
the image's module list are unchanged.

The `apollo_si_stub` SystemC model replaces the SI CL1 attach/RPMsg service:
it supplies the resource table at `0x00100000`, two 32-entry vrings at
`0x00120000`/`0x00140000`, and an `ethsi1` endpoint through the existing Linux
remoteproc and RPMsg drivers. Its Ethernet peer has MAC `00:01:02:03:04:06`
and IPv4 address `192.168.1.1`; it answers ARP and IPv4 ICMP echo for untagged
or VLAN-tagged frames. It is not a general network bridge or SI RTOS.
The 128 KiB RPMsg pool supports 64 buffers of up to 2048 bytes. The test
uses Linux address `192.168.1.2/24` and MTU 478 for compatibility with
512-byte buffers (16-byte RPMsg and 18-byte tagged Ethernet headers).
The guest-side `scripts/test/verify_qbox_linux_si_stub.sh` checks attach,
untagged/VLAN 200 traffic, 56/450-byte ICMP payloads, queue reuse and packet
counters. Run it in a fresh AP-only guest; it configures and then cleans up
the test addresses on `ethsi1`. PFDI, actual SI firmware execution, SI power
management and physical timing remain unsupported by this substitute.
Idle `detach` followed by `start` is supported via resource-table `DRIVER_OK`
polling. Stop traffic before detaching: cancellation of an in-flight DMA batch
during concurrent detach/reset is outside this model's contract.

### Direct boot of the integrated SI CL1 Zephyr image

The workspace `./run_qbox_zephyr.sh` now uses the same deployed
`zephyr-demos-cl1.bin` and matching `.elf` as the integrated Apollo QVP
platform. No dedicated standalone recipe or runtime compilation is required.
`apollo-qvp-zephyr.lua` composes four CL1 CPUs, GIC, PL011, LLRAM and the
integrated mailbox/shared-memory windows. The original binary is loaded at
`0x140000000`; each CPU's RVBAR comes from the validated ELF entry. Unlike
direct Linux, Zephyr already has a reset entry and SMP rendezvous, so a
separate assembly boot stub is unnecessary.

The runner reuses the full-system ELF/allocated-section and post-build CRC
validator. Do not recreate the binary from the ELF: its `.image_crc` retains
the placeholder, while the deployed binary contains the final CRC. The
counter is 125 MHz and CNTP is connected to PPI29 for this board.

AP, RSE and SCP CPUs are absent. The existing `mhu320ae` synthetic SCMI
`pfdi-monitor` responder supplies startup discovery/status replies with
requester holds disabled. This permits the unmodified firmware to complete
its POST_KERNEL initialization. The HIPC window at `0xe0130000` has local
RAM but no AP RPMsg peer; an initialized network interface is not an active
network connection. The full-system mailbox configuration is unchanged.

Interactive runs provide UART, platform log and shell panes, and F12 stops
the session's QBox process. Interactive timeout defaults to zero; headless
timeout defaults to 120 seconds. `--exit-after-pass` requires all four OoR
CPU markers, the Zephyr banner and shell prompt. `--elf` and `--image`
select a matching custom pair; `--dry-run` still validates the image.

On 2026-10-27, the existing Yocto provider booted the integrated image and
executed `kernel version` and `kernel uptime` over UART. Evidence is under
`build/qbox-apollo-qvp/zephyr-integrated-shell-20261027/` in the workspace.
This is boot/shell evidence, not SCP execution, AP/SI integration, or PMSA
qualification. The current integrated build has assertions disabled and
skips MPU initialization when the QEMU CPU's memory-system feature value
is rejected by Zephyr; no binary or Kconfig was patched by this launcher.

### DW_apb_i2s audio pair

I2S0 at `0x30200000` (SPI 356) and I2S1 at `0x30210000` (SPI 357)
both support TX and RX, connected in both directions. PERI0 bank3 pins
0–3 serve I2S0 and 4–7 serve I2S1, using function 2 in the DT.
Both full-system and direct-Linux entrypoints now call
`common.use_qemu_audio` to instantiate `qemu_dma350` and `qemu_dw_apb_i2s`.
The QEMU audio route is fixed; pinmux gating is unsupported and its two
SystemC output bindings are removed. RSE boot DMA remains a separate model.
Both `dma350_0` (existing SPI/UART) and `dma350_1` (I2S) have eight channels.
The latter uses `0x31010000`/SPI 358; channels 0/1 serve I2S0 TX/RX,
2/3 serve I2S1 TX/RX, and 4–7 are unconnected.
The BSP includes the existing Linux DesignWare ASoC driver and the
`i2s-loopback` ALSA test. From the workspace root after BSP boot:

```sh
timeout 420 ./scripts/run/ssh_run.sh scripts/test/verify_qbox_i2s.sh
```

Both Apollo I2S instances explicitly enable `functional_pacing`: transfers
wait for TX data and available RX FIFO space without an extra audio queue.
This is transaction-level functional validation, not physical I2S clock or
FIFO deadline validation. The retained standalone SystemC model defaults to timed operation
(`functional_pacing=false`), with idle-zero and overflow unit coverage.
The current four-CPU freerunning profile is not qualified for timed audio.
See the workspace's `doc/dwc/dw-apb-i2s.md` for PIO-before-DMA evidence,
cyclic software rearm, commands, and limitations.

### Full-system boot

This platform supports the full RSE-first Apollo QVP. Its sole runtime
entrypoint is:

```text
hsoc-stack/tools/qbox-platform/platforms/apollo/apollo-qvp.lua
```

The full-system runner instantiates the real Safety Island CL0 SCP-firmware
and CL1 Zephyr domains with the normal two-instance, two-GIC CL0/CL1 graph.

The full-system entrypoint composes subsystem-owned Apollo hardware blocks:

```text
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/config.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/fabric.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/rse.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/ap_compute.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/ros.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/system_mgmt.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/si_cl0.lua
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/si_cl1.lua
```

There is no separate machine-contract Lua layer. Runtime values are owned by
the hardware block that consumes them. `config.lua` contains shared runtime
options, assembly helpers, and request-context identifiers only. Hardware
addresses, window sizes, IRQs, and fixed hardware parameters are declared in
top-level local constant tables in `fabric.lua`, `rse.lua`, `ap_compute.lua`,
`ros.lua`, `system_mgmt.lua`, `si_cl0.lua`, or `si_cl1.lua`, then consumed by
the block that implements the corresponding behavior. Active SI interrupt
routing remains owned by `si_cl0.lua`.

The full-system runtime uses separate AP, SMD, RSE, SI CL0 and SI CL1 address
views. The `system_to_smd_nci` bridge decodes the SMD high nibble. Each ATU
output passes through the SMD and peripheral NI port for that master before
the physical target is selected. Direct AP requests traverse the AP peripheral
NI, including requests from AP DMA masters. Static bridges connect the physical
address space to the local SRAM, GIC, timer and peripheral decoders.

AP accesses the 512 KiB HIPC SRAM directly at `0x00100000`. SI CL1 sees
the same SRAM through `si_cl1_hipc_bridge` at `0xe0130000`. The bridge
feeds the shared SI ATU at that logical address. RSE configures the target
address and Secure PAS in `SI_ATU_REGION_IDX_SHARED_SRAM_NS`. In the AP
address space, `0xe0130000` belongs to DRAM. SI CL0 reaches the SI CL1
SCMI window through a separate bridge.
Local targets, CPU initiators, GPEX, and loaders bind to their domain router,
so overlapping numeric local addresses no longer depend on platform-wide
target-priority mutation.

The AP/SI non-secure MHU shared SRAM is initialized by SI0 before AP reset
release and is therefore SMD-owned even though AP has the canonical address
view. Its contract is `preserve_on_ap_reset`; AP reset fan-out must not clear
the mailbox-free state before TF-A/Linux uses the SCMI transport.

SI0 secure transport initialization must also preserve any valid BUSY request
posted before the completer starts. AP PFDI, SI CL1 PFDI, RSE SCMI, PSCI, and
the other secure completer channels share this policy. Preserving only the MHU
doorbell is insufficient: mailbox status, flags, length, and payload remain
requester-owned until SI0 consumes the message or publishes an error response.

The QBox-owned SCMI/PFDI completer validates the shared-memory message length
before protocol dispatch. A length smaller than the four-byte SCMI header or
larger than the channel capacity returns `SCMI_PROTOCOL_ERROR`, publishes the
channel as FREE, and performs no power/reset side effect. The next valid
request on the same channel is accepted. The CL1 Zephyr firmware owns the RPMsg
name-service exchange. PSCI and FF-A error semantics remain owned by TF-A and
OP-TEE rather than being synthesized by the platform model.

AP cold reset now resets every AP-owned MHU PBX/MBX frame while preserving the
SMD-owned shared SRAM. Frame reset clears doorbell, interrupt, pending
name-service, and requester-hold state. A reset peer is treated as offline, so
the sender retains the pending doorbell without receiving a synthetic
completion; after reset deassertion, a normal retry reaches the peer and frees
the requester. This models reset cancellation and recovery without inventing
SCMI, PFDI, or RPMsg replies while the real firmware peer is unavailable.

AP cold reset and Apollo full-system reset have distinct target lists. The
core0 PPU power-on load pulse drives the AP cold-reset path and must not reset
the PPU that generated it. CPU0 retains the PPU's 1 ns load pulse and 1 ns
load-to-release phase, so the asynchronous +1 ps cold-reset fanout clears
watchdog WS1 before CPU release and PWSR ON. Zero-duration delta phases do
not provide that ordering. Secondary CPU hotplug keeps its delta-only timing.
A repeated component test checks the controller, reset/IRQ fanouts and
watchdog sequence; it does not qualify cross-QEMU scheduling or physical
reset timing. A full-system reset additionally resets the four
active AP core PPUs, RSE/SI QEMU instances, RSE accelerator and local crypto,
SI0 NI-710AE policy, and the live-domain MHU frames. SI0 can then sequence the
AP PPUs back on only after its second initialization, preventing AP measured
boot traffic from being posted before the RSE receiver is ready.

The Apollo reset fanout retains exactly one reset for each SI CL0/CL1 QEMU
instance and orders the SI GIC multiview reset before both QEMU reset targets.
The SI PPUs establish the external CPU holds before either instance-reset
request. Managed `start_in_reset` CPUs retain a `soft_stopped` hold across
QEMU's instance-wide resume; only explicit PPU release clears that hold.
This matters because QEMU's `resume_all_vcpus()` clears the ordinary CPU
`stop/stopped` flags even for an already asserted external reset. No delay
is used as a substitute for the held-state contract. A four-CPU regression
uses an unheld witness CPU to acknowledge each real instance reset while
the other three remain held, then checks their explicit release. Firmware
reload and deferred Zephyr logging are checked separately in the full-system run.
The diagnostic mode is `aarch64-start-in-reset-release-test
-p test-bench.instance_reset_while_held=true` with the managed MTTCG options
from its existing CTest entry. Both old and new implementations reached all
seven functional checkpoints in the isolated diagnostic; both subsequently
timed out in the existing post-`sc_stop` teardown boundary. The diagnostic is
not an additional default CTest and is not a deterministic negative control
for the reset-order fix.
In the 2026-09-28 AutoSD `autosd-watchdog-held-reset` run, native reboot
restored the second SI1 epoch's PFDI, network and RPMsg logs, all four domain
markers, AP provisioning and AP-to-SI ICMP replies (3/3). The preceding
readiness run with the same four firmware image hashes lost SI1 deferred
logs after reboot. This is evidence for the combined hold/order change,
not an isolated attribution to either change or a reset-stress qualification.
A further native reboot after two successful watchdog recoveries lost SI1
deferred logs again despite a recorded loader reload and a responsive shell.
That run remained partial; the hold/order change is not a sufficient fix for
that logging symptom. Subsequent GDB snapshots identified the Zephyr shell's
backend-ID initialization race (runtime filters zero despite a live logger).
Early synchronous backend-ID setup fixed the source race. The final non-debug
`autosd-watchdog-entry-fixed-20260928` run passed two native reboots interleaved
with two WS1 recoveries, fresh SI logs, four AP CPUs, healthy applications,
HIPC ICMP 3/3 after every boot, and normal shutdown. The root full runner now
validates the input SI ELF/bin including its post-build CRC and passes the ELF
entry to all four CPU RVBAR defaults; explicit overrides remain supported.
`si-cl1-boot.json` records the effective address (the Lua printed entry is only
its fallback default). This is bounded functional evidence, not reset stress
or physical timing qualification.
SystemC PL011 consoles now reset their register/FIFO/IRQ state in the owning
domain: AP secure/primary consoles on AP cold reset, SI0/SI1 and RSE host
consoles on full-system reset. SI UART IRQ sources are cleared before the SI
GIC/QEMU reset requests. Masking all UART interrupts drives the IRQ low even
without reset. Host console files and already queued output remain intact.
The focused repeated-reset regression covers mask/unmask, pending IRQ update,
FIFO state and fresh TX/RX interrupts; the final full-system run separately
qualifies the deferred Zephyr log path after native reboot.

AP non-secure SBSA watchdog WS1 is routed to the AP SPI 51 and documented
Safety Island INTID 321 (View1, CL0). The QVP SCP platform masks the level IRQ
and defers recovery through its existing `MOD_PD_SYSTEM_WARM_RESET` flow:
core PPU power-off, RSE BL2 reload handshake, AP context initialization, then
boot CPU power-on. This
keeps SCP power-domain state consistent with the reset AP. It is an explicit
firmware recovery policy, not proof of board-level watchdog reset scope.
The AP-only Linux profile retains its original AP SPI-only route.

Watchdog recovery sends the subscribed SCMI warm-reset notification with
platform agent ID 0 after AP cores are off. Its RSE ACK wait is asynchronous:
a 10 ms alarm compares actual timer/ACK timestamps against a QVP-specific
10 s reload budget (observed reload/verification took about 3.44 s). This is
a simulation recovery allowance, not a hardware FTTI claim. The independent
SI1 PFDI timing policy is described below. Generation-tagged completion rejects stale/duplicate
events, and timeout leaves AP off without rearming WS1.
After a valid ACK, SCP reuses the authorized `apcontext` reset API to clear
only its configured 64-byte AP context at AP addresses `0x1fc0..0x1fff`,
including the trusted warm-entry mailbox at `0x1ff8`. RSE's BL2 reload starts
at `0x82000` and does not clear that mailbox. SDS and unrelated SRAM are
preserved. In the AutoSD full-system sequence-retry run (2026-09-28), two
consecutive non-secure WS1 expiries recovered four AP CPUs, PFDI startup,
application health and AP-to-SI ICMP replies (3/3 after each reset), with the
same QBox processes. This is bounded functional evidence, not reset stress
or physical-timing qualification. A separate initial-boot attempt stopped
after core2 OoR; its affinity-OFF/PPU boundary remains unqualified.

AP cold reset includes both watchdogs before `ap_reset_gpio`:
reset assertion disables the watchdog and cancels its pending expiry, clearing
WS0/WS1. On the secure watchdog's direct path, WS1 deassertion acknowledges
the reset to `host_reset_ctrl`, which releases its request once every active
source has cleared. Non-secure recovery completes through the SCP IRQ
rearm path instead. The asynchronous
fanout preserves assertion and release edges; the QEMU reset bridge retains
its completion handshake. CPU0 power-on invokes this AP peripheral reset.
The AP reset loader writes the SDS reset syndrome. CPU0 starts at `0x82000`
and executes the BL2 image authenticated and loaded by RSE. TF-A initializes
its own BSS and translation tables.
SCP clears and checks IRQ pending state before rearming watchdog recovery;
both observed recovery cycles rearmed IRQ321 with enabled=1 and pending=0.
Secure watchdog
WS1 retains the direct reset-controller path. The RGM external-cold-reset
syndrome on that path alone does not establish reset scope.
Full-system reset also clears the SI CL0 watchdog. RGM mask changes immediately
re-evaluate a held SI watchdog/safety fault source.

The signal broadcast queue consumes each edge once, including when a callback
queues a release while assertion is being delivered. Component regressions
cover repeated two-stage expiry, reset acknowledgment/release, independent
secure/non-secure sources, masking, and cancellation of an outstanding timer.
These functional tests do not establish board reset pulse widths, clock-domain
synchronization timing, or successful firmware/guest restart; validate those
runtime paths separately with the matching firmware and per-domain logs.
Set `QBOX_APOLLO_RESET_TRACE=1` for bounded AP NS/S watchdog WS0/WS1 and
reset assertion/release traces with simulation timestamps, plus AP cold and
whole-system fanout traces. The default remains quiet. Watchdogs have separate
MMIO and stage/reset budgets, each bounded by `trace_limit` (64 records each,
128 total by default), so polling cannot hide expiry evidence. Budgets remain
bounded across resets. Fanouts retain a single `trace_limit` budget. Increase
that CCI parameter for long-running tests if necessary. A stage-two trace is
reset-request evidence, not proof that the guest completed another boot.
At first expiry, the watchdog advances WCV to the second-stage compare in
counter ticks. This keeps Linux `WDIOC_GETTIMELEFT` valid during WS0 instead
of underflowing against the expired first-stage compare.

For Cfg2 FWU, follow the RSE boot index, TF-A FIP, both SI banners, U-Boot
Trial and Regular states and the five Linux ESRT entries across resets.
A reset at the Trial U-Boot prompt precedes acceptance at ExitBootServices.
An AP-only warm reset leaves RSE and the Safety Island running.

The Apollo release runner defaults to
`QBOX_RDASPEN_FLASH_DEFER_FLUSH_INTERVAL=1` for writable flash copies.
Direct Lua launches retain the batching default of 1024. With batching,
the last metadata sectors may still be buffered when a process exits.
Check both metadata replicas on each flash before reusing the files.

The Lua defaults use single-thread TCG for RSE and multi-thread TCG for
SI CL0, SI CL1 and AP. All four QEMU instances use
`multithread-freerunning` synchronization with the `quantum_keeper` time-sync
strategy to avoid global-quantum rendezvous between independently scheduled
domains. QBox completes managed start-in-reset release on the target vCPU and
does not start a reset-held CPU's quantum keeper. This prevents an idle
reset-held timehandler from owning a global SystemC suspend request. TF-A
releases the AP secondary CPUs sequentially, while CL1 Zephyr's reset voting
lock may select any released physical MPID as logical CPU 0.

The v2.3 Baremetal Yocto launcher keeps AP TCG in `MULTI` mode for
both full boots and `--uboot-only`. Explicit AP scheduling settings
still take precedence. When coroutine TCG is selected, dispatch accounts
for time spent executing after reset release. With icount enabled, TLM
memory callbacks use the quantum keeper's local delay during page-table
walks.

Apollo QVP idle policy keeps the 125 MHz timer counters unchanged. Linux uses
tickless idle and a 100 Hz scheduling tick (10 ms while a tick is required).
The QVP DT defaults to architectural WFI and does not advertise PSCI deep
idle states. CPU/cluster sleep was validated with those DT states enabled;
the implementation remains available for explicit re-enablement.
A720AE powerdown WFI drives the core PPU; enabled pending GIC PPI/SPI requests
wake sleeping cores independently of their CPU-interface mask. SCP handles
cluster OFF/ON, PACTIVE and core OFF-lock/UNLK before warm reset release.
The AP MMIO broadcast timer binds to the actual `irq_0`/`irq_1` sockets.
GPIO callbacks retain source BQL ownership and defer cross-instance SystemC
work, avoiding GIC MMIO reentrancy during concurrent AP wakeup.
These are functional power-state transitions, not physical power, cache
isolation or timing parity. Full SYS0 suspend and SI cluster powerdown remain
outside this qualification. See the workspace `doc/qbox-psci-idle.md` for
per-image runtime evidence and remaining qualification status.
SI CL1 stays tickless. Its board default is 100 ticks per second. The QVP
gPTP overlay selects 25 MHz for software timestamps on the 125 MHz counter.
The QVP overlay accepts up to 1 s of RPMsg peer delay for gPTP port
selection. Sync and Announce run every 2 s, with Pdelay every 4 s.
These settings do not establish clock accuracy.
SI CL0 programs
one-shot alarm deadlines; its QVP firmware checks pending events with
interrupts masked before WFI. The Apollo QVP Yocto recipe enables SCMI
Performance Fast Channels. Linux reads and writes levels in shared memory.
SI CL0 polls every 40 ms. Other SCMI messages still use MHU response IRQs.
The MHU driver's active-transfer TX acknowledgment polling is unchanged.
RSE WFI ignores a sticky M-profile event register while WFE still consumes it
and wakes for events. These changes reduce idle execution and synchronization
work without stretching explicit high-resolution timers or PFDI deadlines.

The Apollo SCMI Performance model exposes one domain per four AP CPUs and the
1.8, 2.0, and 2.5 GHz operating points used by the guest cpufreq contract.
Each domain keeps independent limits and selected levels. These values model
the guest-visible SCMI interface only; QEMU TCG execution rate is not coupled
to the selected operating point.

Managed CPUs stop their quantum keepers while reset is asserted, then restart
time synchronization after the target-vCPU reset release completes. After
release they remain wakeable across WFI so QEMU deadline timers can wake the
CPUs reliably. The host PPU model preserves the current power state when
firmware enables a lower dynamic minimum policy, so that policy update does
not reassert CPU reset. Each CL1 Cortex-R82 generic timer runs at 125 MHz to
match the CSS counter and Zephyr system-clock configuration. Use a one-run platform parameter
override when a bounded `multithread-quantum` comparison is required.

RSE Cortex-M55 uses native QEMU secure/non-secure SysTick banks at the SCS
window, including its non-secure alias. Apollo sets
`cpu_0.nvic.systick_cpuclk_hz` to 100MHz. The opt-in Yocto setting
`APOLLO_TFM_TIMER_TEST = "ON"` enables SysTick and TIMER0-3 self-tests in
BL1_1, BL1_2, BL2, and the secure runtime, then disables them before handoff.
Each stage emits five `APOLLO_TIMER_TEST` results; normal builds default OFF.

The SI1 PFDI postbox also uses the propagated TLM request context to identify
the vCPU that issued each doorbell. It asserts that vCPU's co-simulation
`sync_hold` until the real SI0 firmware publishes the shared-memory channel as
FREE, preventing the requester's virtual timeout from advancing ahead of the
separate SI0 QEMU instance. A channel is not a CPU identity: CPU0 issues all
four initial setup requests before steady-state channels 2 through 5 map to
CPUs 0 through 3. `sync_hold` pauses only QEMU/SystemC scheduling and the
requester's quantum keeper; it does not synthesize an MHU response or expose a
guest-visible halt, reset, IRQ, or power transition.

The Apollo QVP timing policy in `apollo-qvp-qbox-timing.inc` sets AP Linux
and SI1 Zephyr online diagnostics to 3000 ms (previously 600 ms). The AP pack
is generated with `PFDI_AP_INTERVAL_MS`; Zephyr consumes
`PFDI_SI_CL1_PERIOD_MS` as `CONFIG_PFDI_MGMT_PERIOD_MS`. AP uses a periodic
timerfd; SI1 waits that interval after each completed diagnostic/request.
The SCP online report watchdogs are separate: AP retains 60 s, and SI1 uses
120 s to accommodate scheduling delays during concurrent CAM and gPTP traffic.
OoR and boot deadlines are unchanged. These are QVP simulation settings;
FVP diagnostic periods and metadata are unchanged. Longer intervals reduce
periodic diagnostic traffic but also delay observation of faults. They do
not establish a hardware FTTI or diagnostic coverage claim.

Use the workspace `scripts/test/measure_qbox_pfdi_load.py` against a managed
full-system run to compare vCPU host-thread CPU time, context switches and
SystemC progress. See `doc/qbox-pfdi-load.md` for method and measured results.
The full-system runner treats any SI0 `PFDI monitor timeout` report as a failed
validation even when later boot markers are present.

The AP cluster-utility `apollo_sbist` model exposes four 64-bit register
sets per cluster at `0x140100000 + cluster * 0x4000000 + core * 0x10000`.
FCTLR status 1 and 2 run independent watchdogs. Each FREQ unit lasts 32
cycles at 125 MHz in simulation time, consistent with Cfg2 11.32.5 Iris
samples. Changing FREQ reloads the watchdog. Rewriting the same running
configuration or switching between 1 and 2 preserves the deadline. AP cold
reset cancels all deadlines and restores FREQ 160 and status 0.

Expiry sets FFMIR to 1 and status to 4. It pulses DEADLCK and EQ_FAIL
on SI0 FMU bank 1 records `190 + cpu` and `210 + cpu`. A TF-A PFDI write
of status 4 pulses only EQ_FAIL. SCP programs the upgrade policy. The
`apollo_sbist-tests` SystemC test follows both inputs through the root
FMU and SSU. The SCP `test sbistc` command exercises FMU injection directly.
The AP PFDI logical MHU
window is explicitly bridged to its SMD-owned PBX window; no broad AP-to-SMD
passthrough is used.

CPU RAS pseudo-fault generation is implemented in the Cortex-A720AE QEMU
error records. Correctable and deferred errors drive per-CPU fault PPI 17
through a SystemC delta synchronizer, and TF-A publishes CPER records through
the backed `0xFFA00000` buffer and notification SPI 89. Uncontainable errors
populate the SI0-visible per-core RAS records at cluster-utility offset
`0x010A0000` and assert cluster IRQs 325, 327, 329, or 331 until SCP-firmware
clears the status. SCP reads the upper byte of the low ERRSTATUS word at
offset 0x13 while preparing CPER. The register window accepts aligned 1, 2,
4 and 8 byte reads and retains 4 and 8 byte writes. In parallel with the
cluster IRQ, libqemu delivers a physical SError to the AP. The Cfg2
firmware routes it to EL3, where TF-A requests a warm reset via SCMI.
The core RAM pseudo-fault countdown uses a functional 1 GHz time base.
The Cfg2 pytest case holds a temporary CPU latency QoS request while the
countdown runs, since powering off the core resets its timer. It requires
a new U-Boot banner, Linux boot and login after the fatal injection.
Run the product qualification with:

```bash
./run_test.sh --machine apollo-qvp --test-profile ras_cpu
```

For a Cortex-A720AE transient fault protection (TFP) test, set
`platform.ap_cpu_<n>.tfp_ierr` on each possible injection CPU. The default
`-1` keeps ordinary UC injection. Values 0 through 31 select a raw IERR
for the next and subsequent record 1 UC countdowns on that CPU. With ED
and TFPEN set, the model latches `0x6000001a | (IERR << 8)` and raises
SError. FI also enables the fault output wired to PPI 17. EL3 can take
SError before the PPI. The external record receives the original status
word through the libqemu GPIO callback and retains it until SCP writes
one to clear it, independently of the AP. TF-A restores the RAS controls on
return from powerdown idle. During recovery SCP reports forced core OFF
completion to the power domain framework and prepares each PFDI monitor
for a fresh out-of-reset report. The [pytest option](../../../../../qa-tests/PORTING-v2.3.md#cfg2-tfp)
sets all four CPUs for a single run. This tests firmware handling of a
synthetic error. Physical parity detection and fault coverage remain untested.

Run the Yocto BSP PFDI qualification through the root test interface:

```bash
./run_test.sh --machine apollo-qvp --bsp --test-profile pfdi \
  --fvp-reference build/tests/<fvp-pfdi-run>/summary.json
```

Run the SI0 SSU and FMU integration diagnostics with:

```bash
./run_test.sh --machine apollo-qvp --bsp \
  --test-profile safety-diagnostics-tests \
  --fvp-reference build/tests/<fvp-safety-diagnostics-run>/summary.json
```

The diagnostics exercise the SSU safety-state sequence, System FMU software
injection and fault upgrade, the SI GIC, ten MHU FMUs, the AP GIC FMU and
six NI-710AE FMUs. Device faults use the configured System FMU parent bank and record, so
the normal SCP-firmware root-first discovery and acknowledgement path is
preserved.

### CL0 SSU state and reset

`si_cl0_ssu` at `0x2a500000` reports TEST, SAFE, ERRN and ERRC as 1, 2, 4
and 8. The optional four-bit `esm_status` output starts in TEST. An enabled
non-critical FMU input moves `SYS_STATUS` to ERRN while the ESM retains its
last value. Software can publish ERRN with `SYS_CTRL=1` or escalate with
`SYS_CTRL=2`. On Cfg2 11.32.5, the first `sw_safe` immediately following
an FMU non-critical event leaves ERRN pending. A second request reaches
SAFE. A software-only ERRN needs one request.

Critical errors immediately report ERRC. Only ERRC asserts the existing
`safety_status` line to `host_reset_ctrl.safety_fault_reset`. RGM records
the cause and gates AP reset with `EXP0RESETEN` (bit 24). Clearing
`ERR_STATUS.V`, changing the mask or resetting the AP preserves ERRC.
System reset clears the root FMU before the SSU returns to TEST.
The runtime snapshot for `apollo.event.si-cl0-ssu-fault` exposes both
`system_status` and `esm_status`. The ESM pin is tested with a SystemC sink.
The platform has no external safety manager model.

## System, Root and NI-710AE FMUs

`zena_fmu` implements five System FMU banks; bank0 is the Root FMU.
The `critical_records` and `corrected_records` CCI strings select fixed input
classes as comma-separated `bank:record` pairs. Apollo names the known critical
parent routes explicitly, including Root records 0/2/4/6. Feature registers,
reserved control bits and FI with UE/CFI gating follow those classes.
External input/parity and internal record383 APB parity/sequence/access causes
have separate detection, injection and clear bits. Hardware events increment
the saturating counter and can cross the upgrade threshold; acknowledging a
held level does not create another counted event. Independent producers retain
their levels until deassertion, and clearing a parent while its child is still
active relatches the pending fault. Root detection enables apply to aggregation.

System SYS_KEY accepts the full Secure 32-bit value `0x000000be` for one
subsequent write, including unsuccessful writes. Incorrect sequences and
malformed accesses produce enabled internal-record errors. This differs from
the GIC/MHU/NI key byte contract. SBIST force-failure uses the external-input
injection bit and preserves the existing enable, counter and threshold fields.

`zena_ni710ae_fmu` models global CTLR0, per-node SMEN/SMINFO, RAS status
priority/overflow and conditional W1C. ERI, FHI and CRI have independent enables
and send level changes directly to the System FMU device input, including
deassertion after ACK/reset. The Cfg2 SCP driver writes SMEN before selecting
the FMU self-node in SMINFO. The six Cfg2 instances therefore start with
`sminfo_reset=0x61` and `ctlr_reset=0x2101` (detection, corrected FHI and CRI).
The platform uses the driver's `FMU_ENABLE_CRITICAL` mask (`0x3bfff`) for the
critical vector. Mechanism 14 reports a corrected error. System FMU threshold
escalation remains independent. These are functional settings inferred from
the v2.3 firmware and FVP diagnostics. The component defaults remain SMINFO
zero, CTLR0 one and a zero critical vector.

System FMU bank 1 follows the v2.3 SCP `si0_ramfw/config_fmu.c` routes.
The self-node is the ERRGSR bit index. Undescribed slots remain reserved.

| NI-710AE instance | Self-node | FHI | ERI | CRI |
| --- | ---: | ---: | ---: | ---: |
| AP cluster 0 | 11 | 1 | 2 | 3 |
| AP cluster 1 | 11 | 16 | 17 | 18 |
| AP cluster 2 | 11 | 31 | 32 | 33 |
| AP cluster 3 | 11 | 46 | 47 | 48 |
| System control | 20 | 66 | 67 | 68 |
| SMD | 26 | 165 | 166 | 167 |

Cold reset restores the configured defaults and clears error records. Functional
reset preserves records and the record reset clears records independently.
Full-system reset clears all six NI leaves before the System FMU. Independent
physical reset-domain wiring, the full detector network, CRC/DLS/PING timing,
and all physical input classifications remain outside this functional model.
The physical CSSFAULT pin assignment remains unverified.

## GIC-720AE and MHU-320AE functional AE support

In full-system Cfg2, AP GICT fault and error outputs reach SI CL0 INTIDs
348 and 349. The AP GIC FMU at `0x20000D2500000` reports through System
FMU bank 1 records 77 (ERI) and 78 (CRI). The Linux direct profile omits
these SI routes. CMN SRA summaries use bank 1. The R82AE external RAS
pages for CL0 and CL1 use bank 3, with shared complex records and private
core records. PFG delays model event ordering only.

R82AE nodes 1 and 7 are private to each core. CL1 cores share nodes
0, 4 and 8. Control and pseudo-fault generation belong to the first
record of each node. Secondary slots 2, 3, 5, 6 and 9 store separate
status and applicable MISC0 counters. Secondary CTLR and PFG read as
zero. The model uses the first free slot and sets overflow on the last
slot when full. This is a functional allocation policy. See the
[Cortex-R82AE register descriptions](https://developer.arm.com/documentation/101550/0001/).

The SI GICT drives System FMU bank 4 inputs 201 (FHI) and 202 (ERI).
Both inputs reach CL0 via Root FMU record 7 (FHI). The SSU observes
ERRN for the corrected fault and ERRC for the uncorrected fault.
This models the Cfg2 FVP observations at the two interfaces. Clearing
the FMU while the GICT still asserts a pin re-latches the fault. The
GIC leaf FMU uses separate inputs 203 and 204.

Only the SI wrapper enables `ras_cfg2_diagnostics`. For SPI UE injection
it retains a separate diagnostic latch across GICT acknowledgement.
When both notifications are enabled for one UE, only ERI reaches the
System FMU for that record. A concurrent CE still drives FHI.
Secure View0 exposes the latch in the ICERRR bank expected by the Cfg2
SCP firmware's FVP workaround (SPI ID 0 uses ICERRR2 bit 0). Write one
to clear that bit. This bank shift applies only to diagnostic status.
For the row-zero GICR_ERRINSR double-bit diagnostic, ERR8MISC0 bit 7
identifies SGI generation. This functional model omits RAM timing.

An SGI ERRINSR diagnostic reports ERR4 without setting GICR_ICDERRR.
The QVP SCP restores only PEs with a matching distribution error in
the snapshot, preserving Zephyr's runtime SGI0 scheduler configuration.
The internal SGI RAM DED input sets the distribution latch on the row
and exercises the separate containment path.

The GIC multiview component implements SPI and SGI/PPI error containment,
view/group recovery, and functional FCTLR scrub completion. AP management
View0 (`0x20000000`) and execution View1 (`0x20800000`) both pass through
`ap_gic_multiview` to `ap_gic_backend_router`. The underlying `ap_gic` object
and IRQ numbering remain unchanged. The wrapper suppresses QEMU MemoryRegion
hints and DMI so later accesses cannot bypass error state or view ownership.
Clearing an error leaves its interrupt disabled; software must restore its
configuration and explicitly enable it. The QVP SCP assigns 87 AP INTIDs to
View1 out of 960 available SPIs. These include the 23 Cfg2 lines, PCIe INTx
332–335, board peripherals and the optional GPU. Unallocated SPIs stay in
View0. The Linux direct-boot payload configures View1 independently of SCP.

The opt-in TCG `gic720ae` profile uses the Cfg2 IIDR `0x0702143b`.
Non-secure distributor access with DS clear sees only the Group 1NS enable.
The wrapper checks the target INTID on MBI writes. For 1-of-N routing the
backend selects the first awake PE permitted by ownership and DPG bits.
Physical LPI invalidation rescans pending priorities on INVLPIR or INVALLR.
SETLPIR and CLRLPIR are disabled. The ITS accepts 20-bit DeviceIDs and
8-bit CollectionIDs. Its 4-byte ITT and 8-byte vPE entries use model-private
encodings. It accepts 36-bit table addresses for vPE configuration and
pending tables and uses default doorbells. VSGI and MPAM remain disabled.

SCP powers each redistributor via View0 before releasing the AP. AP-only
reset retains this power setting and view ownership. ProcessorSleep gates
delivery and the wake output remains available for pending fixed targets.
WAKER and FLUSHR status changes complete after one virtual clock tick.
This models polling and completion without GCI electrical or protocol timing.

The four Cfg2 CMU1/2 pairs use 32 doorbells, one polled 32-bit fast channel
and a four-byte FIFO. The PBX and MBX report FEAT_SPT0 0x1111 and 0x101
respectively, as observed on Cfg2 11.32.5. The FIFO models single-word
payloads, peek/pop, read acknowledge and combined interrupts. The Linux-only
SI substitute handles doorbells and RPMsg only. Other MHU pairs retain the
QVP geometry of 64 fast channels in groups of 32.
The reusable component also supports 64-bit payloads and split 32-bit access.
Fast channels keep the latest payload, set group pending state, and clear
that pending state on an MBX payload read. Group masks and combined IRQ
enable apply independently of doorbells. Pair reset prevents delivery into
an endpoint held in reset and does not replay discarded writes.
This channel geometry is a QVP configuration, not a silicon synthesis claim.

The Cfg2 non-secure links have no local RAS records or fast-channel
group interrupts. The separate MHU FMUs remain connected. SCP checks
MBX_FCH_CFG0.FCGI_SPT before programming group interrupt registers.

`zena_device_fmu` distinguishes the twelve-record GIC and six-record MHU
profiles. It models protection enable/criticality, software injection,
Secure access, one-shot keys, record overflow, acknowledge and ERRUPDATE.
Cfg2 enables `irq_enabled_at_reset` on the SI GIC and ten MHU FMUs.
Even leaf records start with CRI enabled and odd records with ERI enabled.
The SCP firmware enables these interrupts explicitly on the AP GIC FMU.
The eleven SI0 leaf FMUs send fault levels to System FMU bank 4, which
relatches a cleared parent while a child remains asserted. Reset clears
leaves before the parent. The container supports the optional multi-target
binding used by this route.

The Cfg2 SCP uses doorbells for the CMU1 mailbox and shared-memory polling
for SCMI Performance Fast Channels. The former channel-32 IRQ echo diagnostic
is absent from the Cfg2 firmware.
AP software accesses PBX `0x40030000` and MBX `0x40060000`; firmware-configured
ATU regions translate these to the system addresses used by the Lua endpoints.

The provider CTest suite includes `apollo-gic-ae-containment`, using a real
A720AE/libqemu GIC to check INTID 105 before containment, spurious 1023 while
contained, and 105 after recovery. The initial 2026-10-23 suite passed 70/70 tests.
That AP4 full-system run passed Linux boot/post-login, one SSU and twenty FMU
diagnostics, channel-32 FCE IRQ echo/read-clear, and local RAS CE/UC injection,
acknowledge and payload preservation.
The separate AP4 direct-boot run passed Linux login and CPU/disk smoke checks;
its SI/RSE domains remain mocks.
Full-system commands, results, TRM references and preserved failure logs are
recorded in workspace `doc/qbox-ae-gic720-mhu320-validation-ko.md` and
`build/qbox-apollo-qvp/ae-20261023/`.

The follow-up fixes both reproduced FMU defects: all-enabled byte strobes
are accepted, and different MHU mechanisms set OF without changing GIC's
OF/OFB rules. FMU commands now have BUSY/completion/timeout/late-response
states, independent wire/message inputs, and block-aware ERRUPDATE with
sticky OFX. Active leaves use an 8 ns functional response clock; this is not
a physical interconnect latency claim. The SCP driver drains bounded batches
outside the ISR, preserves BLKID and INJ, and retains faults across partial
ACK, refresh and notification-queue failures. `test ae` covers mixed faults,
invalid identifiers and explicit recovery after timeout.
Timed FMU MMIO consumes the incoming annotated delay in a wait-capable SystemC
thread before observing completion; debug and detector inputs remain non-blocking.
BUSY polling returns the sampled value after one FMU clock so zero-delay loops
allow timed completion to progress.
Batch continuation re-arms the level IRQ so pending SCMI ISR events can run.
SSU critical state is preserved when a later noncritical fault arrives.

The libqemu GIC now uses opt-in view ownership for actual SPI routing,
1-of-N selection, SGI delivery and deactivation. AP raw frames are private
at 0x60000000/0x61000000; public addresses are unchanged and ITS accesses pass
through the wrapper. SI CL0/CL1 retain their two independent GIC backends,
now connected through the shared wrapper. Functional GIC RAM ERRINS/GICT
records and ERRIRQCR-routed IRQs are separate from actual corruption inputs.
In the integrated Cfg2 profile each SI backend implements 960 SPIs,
1024 ESPIs and 64 EPPIs per PE. The SI distributor receives physical
`spi_in_N` and `espi_in_N` levels before the split. View0 assigns ownership
through `GICD_IVIEWRn` and `GICD_IVIEWRnE`. When an asserted line moves between
View1 and View2, the wrapper lowers the previous backend input before raising
the new input. Software must quiesce an interrupt before moving it. Active,
pending and configuration state remain local to each backend. The standalone
Zephyr profile uses a single GIC and direct peripheral bindings.

The Cfg2 CL1 timer at `0x2a7a0000` drives INTID 33. Its watchdog control
and refresh frames at `0x2a780000` and `0x2a790000` share the SI peripheral
bus with CL0. WS0 drives INTID 36. The reset controller combines both SI
watchdogs' WS1 levels. CNTTIDR at `0x2a6f0008` reports two physical timers.
The CPU architectural timer PPIs retain their independent bindings.
The `apollo-si-gic-ae` fixture drives SPI 33, ESPI 5119 and EPPI 1119
through the QBox GPIOs. It checks pending bits before and after a view
handoff and signal release. On a QVP Product guest, run `si_irq timer` and
`si_irq ws0` in the CL1 Zephyr shell to expire each device twice. Each ISR
disables its source. The command checks the cause, pending bit and hit count.
WS1 reset testing is separate. Enable `QBOX_APOLLO_FULL_SI_GIC_MULTIVIEW_TRACE=true`
to see the backend view and level for every SPI transition. SPI and MMIO
messages have separate budgets set by `QBOX_APOLLO_FULL_SI_GIC_MULTIVIEW_TRACE_LIMIT`.

The ITS reserved page at relative 0x30000 is RAZ/WI, including the firmware
ATU boundary probe; the vSGI page at relative 0x20000 remains unsupported.
SGI RAM DED reports GICD protection ID 50 to the SI GIC leaf FMU.
Focused native tests cover a real two-PE view-routing fixture, per-view
SPI 105/106 containment and recovery with two separate GIC/QEMU backends,
GICT IRQ 104 acknowledgement, and SGI DED propagation through the FMU tree.
The split-backend fixture uses A720AE CPUs; it is not SI firmware coverage.

MHU latent SEC-data, SEC-address and DED faults are detected on channel
access, incoming transfer or scrub. Two active receiver-to-FMU bindings
report hardware-origin errors independently of non-destructive ERRINS.
`test ae_ram` waits for opt-in Monitor `inject-ram-fault` actions and checks
local RAS, transfer loss, payload, SMID/severity/BLKID/INJ and FMU drain.
Monitor completion `ram-fault-armed` is not detector or guest-handler success.
The functional Q-channel and individual FCE group IRQ outputs are component
interfaces; active power-controller and separate group-IRQ wiring is absent.

Follow-up commands, current test results and preserved failures are in
workspace `doc/qbox-ae-followup-validation-ko.md` and
`build/qbox-apollo-qvp/ae-followup-20261023/`. The original audit and gap IDs
remain in `doc/qbox-ae-trm-gap-analysis-ko.md`.
CRC/PING protection pages, interrupt-protection BIST, vPE error recovery,
all physical ECC/lockstep/parity detectors, MHU FIFO/security banking and
local RAS guest interrupt handling remain unsupported. These tests establish
functional behavior, not complete AE conformance, physical diagnostic
coverage or FVP parity.

## Runtime actions

Apollo runtime actions are disabled by default. Enable them only with the
loopback Monitor endpoint:

```bash
QBOX_APOLLO_MONITOR=true \
QBOX_APOLLO_RUNTIME_INJECTION=true \
./run_qbox_yocto.sh
```

The opt-in configuration also interposes `ap_i2c5_irq_fault` on the I2C5
IRQ and exposes the AP-to-SI1 HIPC postbox one-shot drop plus the existing full
system reset fanout. Absolute simulation-time requests, expected-generation
checks, and structured lifecycle logs are supported. See the workspace
`doc/qbox-event-injection.md` for CLI examples, reset semantics and evidence.

`QBOX_APOLLO_MONITOR_BIND_ADDRESS` defaults to `127.0.0.1`. The Monitor
rejects runtime mutation on a non-loopback address. When runtime actions are
disabled, `platform.apollo_runtime_injection` is absent and the Monitor has no
mutation service path.

The allow-list contains the SI GIC multiview SPI pulse target, the SI0 SSU
typed fault event, CSS system-counter control, and all eight pins on each of
`platform.host_smd_gpio`, `platform.rse_gpio_0`, and
`platform.rse_gpio_1`. GPIO direction and data come from live PL061 register
readback. Input pins support drive, simulation-time pulse, and release to the
configured initial level. Output pins support side-effect-free observation
and PL061 data-register writes. Output forcing is not exported because the
current Apollo graph has no verified one-to-one downstream fault proxy.

Monitor SPI actions check the requested owner against `gicx00_multiview`
and pulse the selected `arm_gicv3` backend through its runtime helper.
Use an idle input and keep ownership stable for the duration of the pulse.
The qualified P0 scenario uses View1 INTID 105. A raw INTID 128 FMU
interrupt has no corresponding error record and is unsafe to inject.

All mutations run in the SystemC context selected by the Monitor. Delayed
requests and pulse widths use simulation time. Reset cancels scheduled and
active requests, restores GPIO input defaults, and advances the manager
generation. P0/P0.1 accepts only `clear_on_reset=true`.

Run the checked-in scenarios through the canonical full-system runner with:

```bash
python3 scripts/test/run_qbox_runtime_injection.py \
  qa-tests/qbox-runtime-injection/gpio-rse0-pin0-input.json \
  qa-tests/qbox-runtime-injection/gpio-rse0-pin1-output.json \
  qa-tests/qbox-runtime-injection/system-counter-control.json \
  qa-tests/qbox-runtime-injection/pulse-spi.json \
  qa-tests/qbox-runtime-injection/si-cl0-ssu-critical-event.json \
  --runner-arg=--no-post-login-probe \
  --out-dir build/qbox-apollo-qvp/runtime-actions
```

The harness records capabilities and pre/post/release snapshots, rejects new
post-boot fatal console patterns, and terminates only process groups carrying
its current-UID per-run token.

The profile boots the canonical Yocto QBox provider, checks the same four-CPU
prerequisite, service, CLI, OnL, monitoring, force-error, FMU, SBISTC, and
PFDI-monitor failure evidence as the FVP OEQA profile, and writes its result
below `build/tests/<timestamp>-qbox-bsp-pfdi/`.

## Validation Profiles

All named QBox validation profiles are FVP-reference gated. Run the matching
FVP profile first, then pass its `summary.json` with `--fvp-reference`; the
root runner rejects stale, failed, skipped, image-mismatched, CPU-count
mismatched, or contract-drifted references before QBox starts.

The currently implemented QBox profile surfaces are:

| Profile | Image | Command shape | Current state |
| --- | --- | --- | --- |
| `bsp-core` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile bsp-core --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented; reuses existing firmware, Linux, device, and topology probes. |
| `si-cl1` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile si-cl1 --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented; reuses CL1 console and multicore markers. |
| `smcf` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile smcf --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented; reuses SMCF command/result markers. |
| `pfdi` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile pfdi --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented. |
| `pfdi-si-cl1` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile pfdi-si-cl1 --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented for SI CL1 PFDI plus SI monitoring. |
| `safety-diagnostics-tests` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile safety-diagnostics-tests --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented. |
| `cpuidle` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile cpuidle --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented; current-SHA final runtime remains deferred. |
| `cpufreq` | BSP | `./run_test.sh --machine apollo-qvp --bsp --test-profile cpufreq --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented for the guest SCMI contract; QEMU TCG rate coupling is not claimed. |
| `ras_cpu` | product | `./run_test.sh --machine apollo-qvp --test-profile ras_cpu --fvp-reference build/tests/<fvp-run>/summary.json` | Implemented. |

The remaining non-Xen profiles are not current QBox PASS claims:

- `platform-devices` is blocked on final FVP product network/device evidence.
  QBox may only claim semantic network transport coverage: guest link, address,
  route, and a runner-owned host HTTP response. It is not FVP-identical host
  ping or SSH transport.
- `trusted-services` is blocked on current-SHA FVP evidence.
- `crypto-extension` is semantic on QBox: deterministic OpenSSL known-answer
  equality plus bounded AES/SHA instruction-use evidence. It must not reuse
  FVP crypto-plugin wall-time thresholds.
- `hipc` is blocked on a final FVP HIPC reference.
- `mbpp` is blocked on the isolated 16-CPU FVP lane and QBox prerequisites.

The complete 14 FVP plus 14 QBox aggregate and final `coverage.json` are
pending Todo 23. Current deferred and blocked items are tracked in
`.work/validation-plan/final-review-backlog.md`; do not treat fixture
aggregate output as final runtime coverage.

Override the QEMU defaults with the `QBOX_APOLLO_FULL_AP_*`,
`QBOX_RDASPEN_RSE_*`, `QBOX_APOLLO_FULL_SI_CL0_*`, and
`QBOX_APOLLO_FULL_SI_CL1_*` environment-variable families. Each family
provides `ACCEL`, `TCG_MODE`, `SYNC_POLICY`, and `TIME_SYNC_STRATEGY` controls.
The canonical runner's `--platform-param` option has final precedence and is
the preferred surface for one-run performance comparisons.

Hardware-block helpers used by the full-system entrypoint live under:

```text
hsoc-stack/tools/qbox-platform/platforms/apollo/hw-block/
```

The current full-system block helpers are:

```text
hw-block/rse.lua
hw-block/config.lua
hw-block/fabric.lua
hw-block/ap_compute.lua
hw-block/si_cl0.lua
hw-block/si_cl1.lua
hw-block/ros.lua
hw-block/system_mgmt.lua
```

Run the canonical local-source full-system boot and its coverage audit:

```bash
python3 scripts/run/run_qbox_apollo_fvp_full.py \
  --timeout 600 --out-dir build/qbox-apollo-qvp/<run-id>
python3 scripts/test/audit_qbox_apollo_fvp_full_coverage.py \
  --result-json build/qbox-apollo-qvp/<run-id>/result.json \
  --output build/qbox-apollo-qvp/<run-id>/full-coverage-audit.json
```

Enable the QBox web monitor for an interactive full-system boot with
`--monitor`. The dashboard listens on port 18080 by default. Supplying
`--monitor-port` also enables the monitor:

```bash
./run_qbox_yocto.sh --monitor --monitor-port 19090
```

Open `http://127.0.0.1:<port>/` while the QBox process is running. The monitor
is disabled unless either option is present, so the default boot path does not
open a listening socket. The existing QBox Crow monitor binds the requested
port to all host interfaces. Use host firewall rules or an isolated network on
shared systems when the dashboard must remain local-only.

## UFS storage

The QVP Baremetal launcher selects the UFS profile through the image
entries in `.qboxconf`. The AP uses `ufs` at `0x30070000` (64 KiB,
SPI 262, INTID 294) between virtio net and RNG, with four `ufs_lu`
devices. Virtio block 0–3 retain `0x30020000`–`0x30050000` and SPIs
257–260. With UFS enabled, the launcher supplies independent scratch
disks in `QBOX_APOLLO_VIRTIO_DIR`. Without UFS the original virtio
disk assignments apply.

The user disk is a 4096-byte sector GPT on LU0. Boot IDs 1 and 2 map to
LU1 and LU2. The launcher maps `--ufs-boot-lu 0|1` to `bBootLunEn=1|2`.
U-Boot reads and validates the selected script through W-LUN `0xb0`,
then starts the EFI boot manager on LU0. LU3 contains the update capsules.
The Linux-only profile uses the same storage and bypasses the firmware
selection stage.

For factory testing, `QBOX_APOLLO_UFS_FACTORY` selects an absolute private
directory with a 512-byte `config.raw` and AU-aligned `lu0.raw` through
`lu3.raw`. With zeroed metadata, regular LUs stay offline until the guest
writes the Configuration Descriptor. The requested sizes must match the
four prepared slots. Boot IDs and the active selection persist in the
metadata. Keep the directory private and stop QBox before copying images.
The workspace's `scripts/test/ufs_factory.py` creates disposable media
and tests the handoff across separate full-system boots.

RPMB region 0 is accessible through W-LUN `0xc4`. Use a dedicated,
writable backing file per instance. Keep its contents private, as they
include the test key and counter. The model implements authenticated
commands, with no physical key isolation or host rollback protection.

## DesignWare APB Peripherals

Apollo QVP exposes a bounded DesignWare APB validation island in the AP RoS
expansion window. The models are Linux-driver compatibility models, not full
Synopsys RTL configuration replicas.

| Block | Instances | AP base range | AP GIC SPI range | Guest validation |
| --- | ---: | --- | --- | --- |
| `dw_apb_i2c` + `dw_i2c_eeprom` | 6 controllers / 8 EEPROMs | `0x30100000`-`0x3015ffff` | 320-325 | AT24 EEPROM read/write/compare at `0x50` |
| `dw_apb_ssi` | 4 | `0x30160000`-`0x3019ffff` | 326-329 | `spi-loopback-test` with `SPI_LOOP` |
| `dw_apb_uart` | 4 | `0x301a0000`-`0x301dffff` | 330-333 | `ttyS0` <-> `ttyS1`, `ttyS2` <-> `ttyS3` |

Run the opt-in guest probe through the normal QBox launcher:

```bash
./run_qbox_yocto.sh --headless --exit-after-pass --dwc-peripheral-probe
```

The probe records `dwc_peripheral_probe` in `result.json`. It is a pass only
when all six EEPROM comparisons, all four SPI loopback bindings, and both UART
pairs complete with zero return codes.

`hw-block/system_mgmt.lua` owns cross-domain system-management hardware:
AP/SI/RSE MHU windows, AP/RSE logical aliases, reset/power integration, SMD
shared memory, SMD GPIO, SCMI/PFDI messaging, ATU windows, and safety/control
surfaces.
RSE secure boot and RSE-local security peripherals remain in `hw-block/rse.lua`;
AP firmware-chain and AP hardware construction live in `hw-block/ap_compute.lua`;
SI host-visible SRAM and PPU windows live under `soc/hw-block/si_cl0/` and
`soc/hw-block/si_cl1/`.

## GPIO Topology

Apollo GPIO controllers reuse QEMU's functional PL061 model through the QBox
`qemu_pl061` wrapper. RSE GPIO0 and GPIO1 expose secure/non-secure aliases at
`0x50100000`/`0x40100000` and `0x50101000`/`0x40101000`. Their accesses pass
through the RSE PPCEXP0 filter and their interrupt outputs are ORed onto RSE
NVIC IRQ 34.

The SMD GPIO exists only at physical address `0x20000D0310000` on
`smd_router`. AP software reaches it at logical `0x40750000` through the
RSE-programmed `host_ap_atu`; there is no direct logical target that could
bypass translation. Its interrupt drives AP GIC SPI 193. Set
`QBOX_APOLLO_SMD_GPIO_INIT_INPUTS` to an eight-bit value for deterministic
input stimulus. Controller reset re-applies the current input bitmap.

The SI CL0 Cortex-R82 memory path crosses the primary NI-710AE protected
socket. Before the selected APU is enabled, only the configured reset owner or
trusted loader context can access the downstream target. After programming,
normal, debug, and DMI accesses use the same region, requester, security, and
read/write permissions. A downstream DMI grant is exposed only when one
allowed region contains its entire range. Enabling or reprogramming the APU
coalesces protected DMI invalidation into the next SystemC delta so the MMIO
instruction that changes policy can complete before QEMU retranslates code.

## Host NI-710AE interconnects

In the complete Cfg2 platform, RSE BL2 discovers seven additional host
configuration banks through its temporary ATU windows. Each bank has a 1 MiB
configuration aperture. Both AP CPU counts include all four DSU banks.
The physical topology and port wiring are defined in
[host_ni710ae.lua](soc/hw-block/fabric/host_ni710ae.lua).

| Host NI | Physical base | Data path configured by v2.3 RSE BL2 |
| --- | --- | --- |
| SYSCTRL | `0x11000000` | AMNI 8 controls the AP GIC programming aperture at `0x20000000–0x27ffffff`. |
| Peripheral | `0x12000000` | ASNI 1 controls shared SRAM, UART, watchdog, SID and timer windows. |
| DSU0–3 | `0x140e20000 + 0x04000000 × cluster` | BL2 discovers each DSU topology and its APU capabilities. |
| SMD | `0x20000d3020000` | AMNIs 0, 4 and 5 control AP expansion, SMB expansion and SMD SRAM. |

The RSE, AP and SMB expansion ATU output ports use IDs 62, 0 and 16.
The shared SI ATU retains the request domain. Both SMD and Peripheral
gates use APUID 34 for CL1 MM and 32 for other SI requests, including
those without a domain. This models the SCP CL0/CL1 ASNI indices 0/2
and RSE SI_MIN/SI_MID policy. The external ID mapping is inferred from
these sources and the Cfg2 interconnect topology. CPU indices overlap
between clusters and cannot distinguish their traffic.
`QBOX_APOLLO_FULL_SI_NI_TRACE=true` enables bounded SMD and Peripheral
traces. The first grant per APU and requester is logged independently of
the MMIO and DMI trace limit. Each gate checks the translated transaction
security attribute and the firmware-programmed region table. For example,
`0x1b600000–0x1b6bffff` is inside the SMD AP expansion interface and
outside the two adjacent regions programmed by BL2. A request there still
reaches the SMD APU. SYSCTRL and SMD fault reports identify the endpoint in
their respective NI FMUs. A system reset clears all seven host banks.

With host memory DMI enabled, the direct AP Peripheral gate can map shared
SRAM into QEMU. This port has a fixed APUID and uses only Secure and
Non-secure accesses. The APU must be enabled and every 4 KiB page in the
downstream grant must permit reads and writes in both security states.
Otherwise the gate keeps per-transaction checks. Debug traffic always
uses those checks. Configuration writes and reset revoke grants on the
next SystemC delta. The gate also forwards downstream invalidations.
The SI ATU can also grant DMI for the 512 KiB HIPC SRAM when both host
memory and ATU DMI are enabled. The SI translation must force AxNSE and
AxPROT[1] to zero. Both the SMD AP expansion and Peripheral APUs must
grant both requesters 32 and 34 Secure read/write access to every page.
The physical grant must fit in `0x100000–0x17ffff`. With the v2.3 region 15 mapping,
CL1 sees `0xe0130000–0xe01affff`. A pass-through PAS or a wider grant
falls back to normal transport. Before BL2 enables the APUs the gates
suppress DMI hints during SRAM initialization. Other NI-gated ATU paths
and the GIC gate keep DMI disabled.

## Timer Topology

When QBox publishes the same running counter snapshot to multiple CPUs
in one libqemu instance, the CPUs share a virtual clock epoch. Matching
the generation, frequency and anchor count prevents a backwards CNTVCT
step when Zephyr migrates its timer work between R82 cores. The QVP CL1
firmware also saves live FP state before migration and restores it on
first use. This avoids waiting for remote FP flush interrupts during
HIPC transfers. The QVP bidirectional ping test checks CL1 elapsed time
as well as delivery. Run it alongside the CAM tests when changing these paths.

Apollo QBox keeps CPU-local and platform REFCLK timers on separate model
paths.

- CPU internal Arm generic timers remain per-core QEMU `ARMCPU` timers. Their
  outputs are GIC PPIs, so they are not represented by the AP REFCLK MMIO
  device.
- AP REFCLK is a 125MHz Arm memory-mapped generic timer exposed through the
  reusable Arm MMIO QEMU/QBox path.
- AP REFCLK frame 0 maps the non-secure `AP_SYS_CNT_BASE_NS` view and drives
  SPI 49.
- AP REFCLK frame 1 maps the secure `AP_SYS_CNT_BASE_S` view and drives
  SPI 48.
- AP REFCLK does not use `qemu_hexagon_qtimer`, `qct-qtimer`, or a
  `qct-qtimer` compatibility alias. Those paths remain outside the Apollo
  Arm generic timer contract.
- SI0, CSS, and RSE counter windows use the `host_gtimer` control/read/sync
  frame model for REFCLK counter behavior.

## Generic QEMU Gen5 PCIe Ports

The default QVP GPEX host provides native `pcie-root-port` devices with
maximum link capabilities x4 + x4 + x2 + x2 at 32GT/s. There is no
Synopsys controller register model or analog PHY. Set
`QBOX_APOLLO_PCIE_BIFURCATION=port2` to split x2 group 2 into two x1
root ports; group 3 stays x2. The default is `none`; `port3` and `both`
are rejected following the clarified single-controller requirement.
This is a boot-time topology selection, not runtime lane reconfiguration.

Set `QBOX_APOLLO_PCIE_TEST_ENDPOINTS=true` to attach an IOMMU-aware
`virtio-net-pci` device to each port. PCI DMA retains its requester ID
through the SystemC SMMUv3 path. These endpoints negotiate their native
link speed and width; Gen5 root capabilities do not prove Gen5 throughput.

From the workspace root, build with
`./yocto_build.sh --machine apollo-qvp --keep-conf --bsp`, then launch:

```bash
QBOX_APOLLO_PCIE_TEST_ENDPOINTS=true QBOX_APOLLO_PCIE_BIFURCATION=none \
./run_qbox_yocto.sh --machine apollo-qvp --bsp --headless --multi-session \
  --copy-disks --no-persistent-rse-state --record-initial-state \
  --out-dir build/pcie-gen5/default --timeout 600 --keep-running-after-pass

ssh -p 8022 root@127.0.0.1 sh -s default \
  < scripts/test/test_apollo_pcie_lanes.sh
```

The guest test accepts `default` and `port2`. It checks
root capabilities, endpoint parentage, drivers, IOMMU groups, ping,
TX/RX counters, and MSI interrupt deltas. Preserve separate run directories
and stop only the previous test's processes before starting another mode.
See workspace `doc/pcie/qemu-gen5.md` for evidence and limitations.

## NVMe SSD On The Fixed x2 Port

Set `QBOX_APOLLO_NVME_IMAGE` to an existing absolute raw image path to attach
the native QEMU `nvme` model below root slot 4 (fixed x2 group 3).
Apollo configures both NVMe endpoint and root port for Gen5 x2 (`x-speed=32`,
`x-width=2`). This is a functional link configuration, not PHY timing or throughput emulation.
`QBOX_APOLLO_NVME_SERIAL` defaults to `APOLLO-NVME-SSD`. The image is opened
read/write, never created or truncated by the model. NVMe cannot share the
PCI NIC or legacy IRQ test profiles. Group 2's bifurcation is unchanged.

The NVMe image is persistent and is **not** copied by `--copy-disks`, which
manages the boot disks. Use a new disposable image and the explicit serial
`APOLLO-NVME-TEST` for `scripts/test/test_apollo_nvme.sh write-read`.
Run `verify-only` after a fresh QBox start with the same image to check
persistence. Never use an existing user-data image for destructive testing.
See workspace `doc/pcie/nvme.md` for creation, launch, and validation commands.

## PCIe RC–EP Loopback

Set `QBOX_APOLLO_PCIE_EP_LOOPBACK=true` to connect x4 group 0 as RC to
x4 group 1 as EP within one QVP/Linux instance. This removes root slot 2
and uses a new virtual EPC, not a role-switch property of the generic root
port. Other PCIe test/bifurcation profiles cannot be combined with it.
The EPC control bank is at `0x30300000` (4KiB), and its outbound aperture
is at `0x30400000` (4MiB). In ordinary RC mode the control bank exists but
reports no linked endpoint, so Linux leaves the EPC inactive.

After BSP login, run `scripts/test/test_apollo_pcie_endpoint.sh` over SSH
with a host timeout. It configures the upstream `pci_epf_test`, rescans the
RC, and uses `/usr/bin/pci_endpoint_test` for BAR, MSI, and bidirectional
memcpy transactions. See workspace `doc/pcie/rc-ep-loopback.md` for exact
commands, results, and unsupported features.

## PCIe MSI-X/LPI And INTx Test Profile

The following legacy single-endpoint profile replaces the generic root-port
topology when explicitly selected; its older qualification is separate.

The Apollo PCIe interrupt endpoint is opt-in. Set
`QBOX_APOLLO_PCIE_IRQ_TEST=true` to instantiate one `virtio-net-pci` endpoint
at `0000:00:01.0`. Its fixed test identity is PCI requester/ITS DeviceID
`0x0008`, SMMU SID `0x0040`, EventID base `0`, ITS translator `0x20850040`,
and ITS collection-entry size 2. The endpoint-only `iommu-map` avoids
assigning the host bridge RID to the same SID.

Profile generation is admitted only by the immutable Apollo FVP reference
gate. The gate records that the packaged FVP applies its PCIe/ITS
configuration but cannot enumerate the endpoint because its first AP-visible
ECAM access at `0x10040000000` raises an EL3 SError
(`ESR_EL3=0x00000000be000211`, `ELR_EL3=0xffff8000807d08f0`). It does not
claim FVP physical ITS delivery or QBox equivalence. The current gate artifact is
`.omo/evidence/apollo-gic-its/final/F2/cycle2/integration-current/fvp-reference-gate-current.json`
with SHA256
`5ceb377244eb0e4fddd6e4346a701fa1a75185d0dc689d2e396c917cb3549a82`.
Downloaded Fast Models 11.31.25 components/configuration exist; this gate is
PASS while FVP PCIe/ITS qualification is `UNSUPPORTED`.

Set `PCIE_PROFILE_DTB` to the archived PCIe-enabled profile DTB before replay.

Prepare gate-bound A/B UKI disks with the shared endpoint-bound guest probe,
then run both modes with the top-level helpers:

```bash
python3 scripts/test/prepare_qbox_apollo_pcie_irq_profile.py \
  --fvp-reference-gate \
    .omo/evidence/apollo-gic-its/final/F2/cycle2/integration-current/fvp-reference-gate-current.json \
  --base-disk build/tmp/deploy/images/apollo-qvp/nexios-bsp-initramfs-apollo-qvp.wic \
  --base-dtb "$PCIE_PROFILE_DTB" \
  --base-initramfs build/tmp/deploy/images/apollo-qvp/nexios-bsp-initramfs-apollo-qvp.cpio.gz \
  --output-dir build/qbox-apollo-qvp/pcie-irq-profile
QBOX_APOLLO_NUM_CPUS=4 QBOX_APOLLO_PCIE_IRQ_TEST=true \
./run_qbox_yocto.sh --headless --exit-after-pass --timeout 600 \
  --rootfs build/qbox-apollo-qvp/pcie-irq-profile/apollo-qvp-pcie-msix-disk.img \
  --rootfs-bootargs-profile none \
  --out-dir <msix-output>
QBOX_APOLLO_NUM_CPUS=4 QBOX_APOLLO_PCIE_IRQ_TEST=true \
./run_qbox_yocto.sh --headless --exit-after-pass --timeout 600 \
  --rootfs build/qbox-apollo-qvp/pcie-irq-profile/apollo-qvp-pcie-intx-disk.img \
  --rootfs-bootargs-profile none \
  --out-dir <intx-output>
python3 scripts/test/validate_qbox_apollo_pcie_irq_runtime.py \
  --profile-manifest build/qbox-apollo-qvp/pcie-irq-profile/manifest.json \
  --msix-log <msix-output>/qbox-primary-console.log \
  --intx-log <intx-output>/qbox-primary-console.log \
  --output build/qbox-apollo-qvp/pcie-irq-runtime-validation.json
```

The profile rejects a copied, stale, non-PASS, or hash-mismatched FVP gate and
stale base UKI inputs before creating output. It hashes every base/source and
generated artifact, builds independent MSI-X and INTx UKIs and disks, and
records the exact builder command line. Only the INTx UKI carries `pci=nomsi`.
The shared guest probe discovers the endpoint and workload target through
sysfs, proves the IRQ-domain chain, CPU0/CPU1 affinity, CPU1 hotplug fallback,
replay, and cleanup, and fails closed on workload or affinity errors. Linux
reports GPEX SPI input 301 as architectural INTID 333. The platform keeps the
Apollo ITS collection entry size at two bytes.

Current bounded evidence is the F3 r5 result
`.omo/evidence/apollo-gic-its/final/F3/cycle2/run-current-r5/result.json`
SHA256
`db8e74ebdc13c27eb9ba61bde2b2f3d0e2ae181cd93f94c5f477e763817ff8e5` and
Task10 boundary comparison
`.omo/evidence/apollo-gic-its/final/F3/cycle2/run-current-r5/boundary-comparison.json`
SHA256
`131f94749f1aa39243e19d8605c6b32b019a0e65cf5348a3f261754bf0cf676f`.
Task10 records 24 semantic rows: four FVP `UNSUPPORTED` rows, twenty QBox
`PASS` rows, and `device_equivalence=NOT_COMPARABLE`; r5 did not start FVP.
The known risk is one r3 freerunning RSE/SCP readiness ordering failure. Quiet
same-input r4 and current-source r5 pass without a retry wrapper, fixed sleep,
or source synchronization change; the supported cause is not causal proof.

Allowed wording: QBox opt-in PCIe IRQ profile PASS for MSI-X→ITS physical LPI,
INTx, SPI control, affinity/offline/replay, and cleanup. Forbidden wording:
FVP PCIe/ITS success, QBox/FVP parity, vLPI proof, full GIC-720AE parity, or
default-deploy endpoint contamination.

## Fault Event Test Profile

`QBOX_APOLLO_FAULT_EVENT_TEST=true` enables a test-only event observer without
adding an MMIO aperture. The SMMU event-queue level is passed through
`signal_fanout` to its normal GIC SPI 68 sink and to a separate `zena_fmu`
observer. Set `QBOX_APOLLO_FAULT_EVENT_LOG` to write the ordered event JSON.

```bash
QBOX_APOLLO_NUM_CPUS=4 \
QBOX_APOLLO_FAULT_EVENT_TEST=true \
QBOX_APOLLO_FAULT_EVENT_LOG="$PWD/build/qbox-apollo-qvp/fault-events.json" \
./run_qbox_yocto.sh --headless --exit-after-pass \
  --timeout 600 \
  --rootfs-bootargs-profile none \
  --out-dir build/qbox-apollo-qvp/fault-event-construction
```

The observer writes `source`, `record`, `sink_assert`, `clear`,
`sink_deassert`, and `recovery` phases when a fault is injected and cleared.
The component test is the acceptance path for injection and clear; a normal
boot only validates construction when no SMMU fault occurs. The observer is
QBox test instrumentation and does not assert an undocumented physical
SMMU-to-NI-710AE-FMU route in Zena CSS.

## Build Yocto Artifacts

```bash
./yocto_build.sh --bsp
./yocto_build.sh
```

The launcher consumes the deployed Yocto rootfs, RSE ROM/flash/OTP, AP flash,
SI CL0 firmware, SI CL1 Zephyr image, QBox provider, and generated
`.qboxconf`.

## Build QBox Targets

```bash
./yocto_build.sh qbox-apollo-qvp-native -c compile
```

## Full-System RSE-First Boot

The default Apollo full-system performance path uses shared-memory SRAM DMI.
It forwards `--rse-fast-boot-sram-dmi` to the RSE runner and sets
`QBOX_RDASPEN_HOST_SRAM_SHARED_MEMORY=true` so host SI/AP SRAM regions use
transferable shared-memory DMI instead of direct-file aliases.

For v2.3 Baremetal the runner places `systemc-strata` on the RSE system
router. BL2 uses DMA-350 for the SI, AP and RSE runtime images. The CPU-local
flash is outside that DMA master's address space. Only the immutable shared
RSE ROM gets a QEMU ROMD mapping. Writes still go through the TLM target.

The legacy RSE boot-flash backend is `qemu-cfi-local`. One QEMU CFI01
MemoryRegion is mapped into the Cortex-M55 CPU-private address space and
exported through the existing TLM target socket, so local CPU and external
initiators observe one CFI state and backing image. Apollo enables callback
I/O mode and deferred dirty-sector writeback; periodic, reset, migration, and
shutdown boundaries flush the backing image.

With persistent v2.3 Baremetal state, the Yocto runner keeps LCM writes in
`rse-flash-image.img.runtime-otp` beside the flash. Keep the state directory
together when copying it. TF-M needs the matching rollback counters to reuse
protected EFI variables. The provisioning cache stays unchanged.

Use the persistent-state reset option for a fresh PS/ITS state and bounded
U-Boot FWU Regular-State check:

```bash
./run_qbox_yocto.sh --uboot-only --reset-rse-state
```

```bash
./run_qbox_yocto.sh
```

For a bounded headless active-QVP command, use:

```bash
./run_qbox_yocto.sh --headless --exit-after-pass --timeout 900
```

For an explicit headless full-system run, use:

```bash
./run_qbox_yocto.sh --headless --exit-after-pass \
  --timeout 2400 \
  --rootfs-bootargs-profile quiet-console \
  --out-dir build/qbox-apollo-qvp/full-system-sram-dmi
```

The RSE child `result.json` should report
`rse_fast_boot_sram_dmi.enabled: true`,
`rse_fast_boot_sram_dmi.env.QBOX_RDASPEN_HOST_SRAM_SHARED_MEMORY: "true"`, and
`rse_direct_file_aliases_summary.enabled: false`. It should also report
`ap_fip_logical_aperture.mode: "atu_systemc_route"`; the default path must not
install the former logical AP-FIP file alias. The `host_sram_backing` entries
for the host SRAM regions should use `mode: "shared_memory"` and
`file_created: false`.

The 2026-07-17 FVP-aligned four-CPU profile additionally uses live AP/SI1 and
AP/RSE MHU peers, preserves the HIPC SRAM across AP reset, and advertises the
CFG2 CMN-CYPRUS r3p0 graph, a 52-bit MMU-720AE SMMUv3 profile, sixteen GICR
frames, two-byte ITS collection entries, supported Cortex-A720AE TCG
features, PL011 revision 3, and zero-capacity unused block placeholders. A
passing run must include all live SI1 readiness markers, especially
`PFDI service ready` and `RPMSG Endpoint: ATTACHED`, as well as FWU ABI 1.0,
four online AP CPUs, and the Linux login prompt. The top-level Korean
comparison and verification report is
`doc/apollo-qvp-fvp-qbox-yocto-system-log-comparison-2026-07-17-ko.md`.

The default SRAM DMI path should not create file-backed host SRAM images:

```bash
find build/qbox-apollo-qvp/full-system-sram-dmi -type f \( \
  -name 'host-si-cl*-sram.bin' -o \
  -name 'host-ap-*-sram.bin' \
\) -print -quit
```

The command should print nothing. Use the legacy file-backed SRAM aliases only
for explicit debug or compatibility rollback:

```bash
./run_qbox_yocto.sh --legacy-file-backed-sram
```

For private RSE runtime debugging, the legacy equivalent is:

```bash
python3 scripts/run/run_qbox_apollo_fvp_full.py --runtime-child \
  --skip-build \
  --cc3xx-qemu-native-backend \
  --rse-lms-accel \
  --rse-fast-boot-aliases \
  --qbox-perf-profile \
  --timeout 90 \
  --ignore-fail-patterns \
  --out-dir build/qbox-apollo-qvp/rse-legacy-file-backed-sram
```

## A4 Policy-Routing Verification Baseline

The 2026-07-16 baseline completed the SMD/ATU policy-routing migration and the
reset-held CPU quantum-keeper fix. Reproduce the narrow build/test gate first:

```bash
./yocto_build.sh qbox-apollo-qvp-native -c compile
python3 scripts/test/validate_qbox_apollo_fvp_full_map.py
python3 scripts/test/audit_qbox_core_boundary.py
```

Then run the Yocto full-system image and audit its result:

```bash
./run_qbox_yocto.sh --headless --exit-after-pass --timeout 600 \
  --out-dir build/qbox-apollo-fvp/<run-id>
python3 scripts/test/audit_qbox_apollo_fvp_full_coverage.py \
  --result-json build/qbox-apollo-fvp/<run-id>/result.json \
  --output build/qbox-apollo-fvp/<run-id>/full-coverage-audit.json
```

For the active Yocto image, build with `./yocto_build.sh` and use
`--rootfs-bootargs-profile none`. Supply the QBox provider and all firmware,
DTB, Safety Island, provisioning, capsule, and WIC arguments from
`build/tmp`; do not silently mix a local rootfs with the Yocto
provider. The verified provider and WIC paths were:

```text
build/tmp/sysroots-components/x86_64/
  qbox-apollo-qvp-native/usr/bin/platforms-vp
build/tmp/deploy/images/apollo-qvp/
  nexios-image-apollo-qvp.wic
```

The baseline passed QBox-platform component tests 33/33, the reset-release
test 50 consecutive times, local full-system boot and coverage 5/5, and Yocto
full-system boot and coverage 3/3. Two post-review local acceptance runs also
proved resolved `maxcpus=4`/four online Linux CPUs and preservation of the
SMD-owned SCMI SRAM across AP reset; both passed 49/49 coverage. After closing
the secure pending-mailbox startup race, SCP module tests passed 77/77 and
trace-off local/Yocto full-system runs each passed 3/3 with 49/49 coverage.
Generated runtime evidence is under
`build/qbox-apollo-fvp/architecture-debt-final-pfdi-preserve-*-20260716/`; the
durable report is
`doc/apollo-qvp-architecture-debt-validation-2026-07-16.md` in the top-level
project.

The 2026-07-17 recorded FVP/QBox non-AP differential additionally fixed RSE
CC3XX identification-register writes and the SI1 cross-instance PFDI deadline
race. Two trace-off local runs and one Yocto provider/image run passed with no
PFDI status, protocol-version, timeout-errno, or agent-not-ready marker; the
final coverage audits passed. Evidence is under
`build/qbox-apollo-qvp/pfdi-requester-context-local-20260717-r{2,3}/` and
`build/qbox-apollo-qvp/pfdi-requester-context-yocto-20260717-r1/`. The Korean
analysis is
`doc/apollo-qvp-fvp-qbox-non-ap-pfdi-analysis-2026-07-17-ko.md` in the
top-level project.

## CPU Count And Headless Boot

```bash
export MACHINE="${MACHINE:-apollo-qvp}"
python3 scripts/run/run_qbox_apollo_fvp_full.py \
  --timeout 600 \
  --out-dir build/qbox-apollo-qvp/<run-id>
```

The full-system result files are written under:

```text
build/qbox-apollo-qvp/<run-id>/
```

Inspect:

```text
result.json
summary.txt
qbox-platform.log
qbox-rse.log
qbox-safety-island-cl0.log
qbox-safety-island-cl1.log
qbox-secure-console.log
qbox-primary-console.log
```

The full-system and Yocto defaults remain 4 modeled AP CPUs. Build a coherent
optional 16-CPU Yocto image with:

```bash
export BB_ENV_PASSTHROUGH_ADDITIONS="${BB_ENV_PASSTHROUGH_ADDITIONS:-} PC_CPUS_COUNT_DEFAULT"
export PC_CPUS_COUNT_DEFAULT=16
./yocto_build.sh
```

The image recipe writes the effective count to
`nexios-image-apollo-qvp.qboxconf` as `QBOX_APOLLO_NUM_CPUS`. Therefore
`run_qbox_yocto.sh` selects 16 CPUs automatically for that image. Resolution
order is an explicit `QBOX_APOLLO_NUM_CPUS`, the selected qboxconf, active
`build/conf/local.conf`, then fallback 4. Explicit runtime values from 1 to 16
remain available for focused work, but a full-system boot must use firmware,
DT and `maxcpus` built for the same count.

The full-system rootfs patching profile defaults to `quiet-console`, which
replaces stale `maxcpus=` tokens with the resolved full-system AP CPU count. A
profile of `none`, used for the Yocto WIC, leaves the image boot entry
unchanged. The 16-CPU validation covered four clusters, sixteen functional
GIC redistributors, SI0 core-PPU reset release, PFDI monitoring and
representative CPU1/4/8/12 hotplug on both FVP and QBox.

Full-system AP PC tracing uses the RSE-runner controls
`QBOX_RDASPEN_AP_PC_TRACE`, `QBOX_RDASPEN_AP_PC_TRACE_FILE`,
`QBOX_RDASPEN_AP_PC_TRACE_INTERVAL`, and `QBOX_RDASPEN_AP_PC_TRACE_LIMIT`.

## Long-Running Full-System Boot

### PCA9539 board demo

`board/pca9539.lua` connects PCA9539 at address `0x74` alongside the existing
I2C0 EEPROM (`0x50`). SMD PL061 GPIO0 drives RESET_N and GPIO1 receives INT_N;
both have board pull-ups. PCA lines 0→1 and 8→9 provide two-bank loopbacks.
The kernel uses the existing `gpio-pca953x` driver, not a platform-specific driver.
After building and booting the Yocto BSP, run from the workspace root:

```bash
ssh -p 8022 root@127.0.0.1 'sh -s' < scripts/test/verify_qbox_pca9539.sh
```

The test temporarily unbinds the driver to exercise PL061-controlled reset,
then checks GPIO readback, edge events, and the serving PL061 GPIO1 IRQ counter.
The upstream GIC route is INTID 225; its chained counter is not exposed in
`/proc/interrupts` on this kernel.
Use an isolated test guest: the test owns these GPIO lines and resets the expander.
See workspace `doc/board/pca9539.md` for wiring, model limitations, and results.

### TPS6594 PMIC board demo

`board/tps6594.lua` adds one TPS6594-Q1 model on SI CL0 I2C0 at base address
`0x48`, consuming five consecutive page addresses (`0x48`–`0x4c`). This is a
QVP test-board assignment, not a
claim about physical address straps. The dedicated `board_si_i2c0` bus connects
to `si_cl0_dw_i2c_0`, accessible only through the SI CL0 router. Its byte
transfer latency remains 10 us; no zero-delay timing workaround is applied.

| SI CL0 local window | QVP component | Purpose |
| --- | --- | --- |
| `0x2a800000`–`0x2a80ffff` | `si_cl0_dw_i2c_0` | SCP polled DesignWare I2C transport |
| `0x2a810000`–`0x2a81ffff` | `si_cl0_pmic_gpio` | PL061 input 0: PMIC INT_N |

These two windows are QVP board extensions, not physical RD-Aspen assignments.
The active-low fault input has a pull-up and its own signal sink. The PL061
interrupt output is not routed to a GIC: input 0 is available for polled
fault inspection; asynchronous SCP fault handling is not implemented by this
wiring. The PMIC retains GPIO offsets 0→1 and 8→9 as loopbacks.

SCP owns PMIC initialization before power features initialize and preserves
the existing BUCK/LDO voltage selectors and enable state. Default boot performs
`DEV_REV` and BUCK/LDO/GPIO status reads and no PMIC register writes; rail
programming and GPIO self-tests are skipped. RAMFW reads all nine rails through
the PMIC HAL, logging enable and programmed voltage. TPS6594 uses the timer,
I2C (`dw_apb_i2c`), GPIO and PMIC HAL interfaces. The model's
`reset_device()` power-on profile sets BUCK1–5 to 300 mV, LDO1–3 to 600 mV,
and LDO4 to 1.2 V, with all nine rails enabled. These are model power-on defaults,
not a production NVM image; enabled model outputs reflect these selector values.
Disabled rails drive zero output voltage in the model. Linux
does not enumerate the PMIC. Its RTC register model remains internal and
unused; Linux continues to use the AP PL031 RTC. The former Linux TPS6594
test is historical evidence and is not a qualification path for this topology.

The I2C controller and SI fault GPIO reset on full-system reset, not AP cold
reset. The TPS6594 model has no external reset input: its registers and rail
state survive SoC reset, and process restart reapplies its power-on profile.
Firmware initialization preserves this retained state rather than restoring
the power-on selectors on every SoC boot.

AP I2C0 still contains PCA9539 and three
AT24C02-profile EEPROMs at `0x50`–`0x52` with a 5 ms write-busy interval, composed in `board/pca9539.lua`.
Run `./scripts/run/ssh_run.sh scripts/test/verify_qbox_i2c_multi_slave.sh`
for three concurrent Linux clients, eight 256-byte write/read rounds each,
slave isolation, and verified restoration. Linux serializes adapter transfers;
this does not model multi-controller arbitration. See workspace `doc/board/tps6594.md` for the NVM profile,
functional modeling limits, and recorded results.

### HSOC GPIO / PERI0-PERI1 pinctrl

`hw-block/pinctrl.lua` adds `pinctrl_peri0` at `0x301e0000` with 14 bank
IRQs (GIC SPIs 334–347). Banks 0–5 contain eight pins; banks 6–13 contain
one each. Both instances use the `hsoc_gpio` model. Bank register pages
are spaced by `0x1000`, starting at offset zero. There are no topology
registers: the model uses CCI `bank_sizes`, and Linux uses the explicit
bank declarations in `pinctrl.dtsi`. GPIO loopbacks are composed in
`board/peri0-loopback.lua`.

`pinctrl_peri1` at `0x301f0000` has eight bank IRQs (GIC SPIs 348–355).
Banks 0–3 contain eight pins and banks 4–7 contain one pin (36 total),
with the same `0x1000` bank stride. SPI2/3 use bank0 and UART2/3 use
bank1; I2C0–5, SPI0/1 and UART0/1 remain on PERI0. Consumer pinctrl
properties are declared directly in the device nodes in `apollo-qvp.dts`.

After a fresh BSP boot, run from the workspace root:

```bash
./scripts/run/ssh_run.sh scripts/test/verify_qbox_hsoc_pinctrl.sh
./scripts/run/ssh_run.sh scripts/test/verify_qbox_hsoc_peripherals.sh
```

The first script changes I2C5 mux temporarily and restores it. The second
uses four short SPI loopback tests and both UART pairs. Use a dedicated
test guest; these scripts own the selected pins and peripheral endpoints.
The current ABI uses packed SEL/DAT/PS/PE/DS/IS/IE registers and
INTR_CON/PEND/MIRR_PEND/MASK/FLT_TYP/FLT_DEPTH. See
`doc/board/hsoc-gpio.md` for bit packing, reset and digital modeling limits.

### AP DMA-350 and peripheral DMA

`hw-block/ros.lua` connects an eight-channel DMA-350 at `0x31000000`
to the AP router, a combined non-secure IRQ at GIC SPI 279 (INTID 311),
and eight dedicated TX/RX requests:
SPI0 uses channels 0/1, SPI1 2/3, UART0 4/5 and UART1 6/7.
Linux channels map permanently to physical channels; no dynamic channel
sharing is used. I2C0–5, SPI2/3 and UART2/3 remain PIO-only in the AP wiring.
DMA execution is asynchronous SystemC/TLM;
the peripheral FIFOs use four-phase request/acknowledge handshakes.
Linux uses DMAengine, DesignWare SPI DMA and 8250 DMA.
Short transfers and UART RX tails may use PIO.

The DT repeats GIC SPI 279 for all eight channel interrupt entries, without
`interrupt-names`. The upstream ANYCH patch enables
`NSEC_CTRL.INTREN_ANYCHINTR`; the existing indexed IRQ lookup and per-channel
`IRQF_SHARED` handlers then use one physical IRQ. No named-IRQ branch or
custom binding is needed. Per-channel model outputs remain available.
This model covers non-secure channel
aggregation, not TrustZone attribution or the other global DMA unit sources.

Build with `./yocto_build.sh --keep-conf --bsp` from the workspace root.
Launch a dedicated BSP guest with `QBOX_RDASPEN_DMA350_TRACE=true`,
`QBOX_RDASPEN_DMA350_TRACE_LIMIT=20000` and
`QBOX_RDASPEN_DMA350_TRACE_FILTER=operation`. While the runner is still
collecting logs, execute:

```bash
./scripts/run/ssh_run.sh scripts/test/verify_qbox_dma350.sh
```

Capture this output and correlate it with the AP DMA trace using
`scripts/test/validate_qbox_dma350.py`; data comparison alone does not
prove DMA use. The test temporarily writes and restores EEPROM contents,
checks I2C PIO, uses SPI loopback and UART0/1, and requires exclusive endpoint use.
See workspace `doc/dma-350/apollo-qvp-implementation.md` for the exact
commands, TRM scope, passing evidence and unsupported features.

### Keep the guest running

```bash
./run_qbox_yocto.sh --headless \
  --keep-running-after-pass \
  --timeout "${QBOX_APOLLO_TIMEOUT:-2400}" \
  --out-dir build/qbox-apollo-qvp/long-running
```


## Standalone QEMU I2S counterpart

The root `run_qemu_linux.sh --bsp` also exposes two DMA-350 controllers and
cross-connected DW_apb_i2s devices through native QEMU models. Its generated
DT uses the same addresses, shared DMA IRQs and I2S DMA request IDs as
`hw-block/ros.lua` and Linux `apollo-qvp.dts`. The direct QBox Linux profile
(`run_qbox_linux.sh --bsp`) previously used `qemu_dma350` and `qemu_dw_apb_i2s`
wrappers for those same models under `hw/dma/arm-dma350.c` and
`hw/audio/dw-apb-i2s.c` in the sibling QEMU repository. At that stage the full firmware
profile retained its SystemC models. Native I2S peers and multi-bit DMA1
request/ack links remain inside the AP QEMU instance; DMA memory accesses
use its existing global peripheral initiator bridge to the AP router.
DMA0 retains the SPI/UART SystemC request/ack connections through integer
GPIO bridges. These native I2S devices have fixed audio routes.

Use `--i2s-mode pio` on the QEMU launcher to select Linux PIO through the
generated DT, or the default `--i2s-mode dma` for cyclic DMA. Run
`python3 scripts/test/verify_qemu_i2s.py` from the workspace root for both
modes with the existing QBox `i2s-loopback` PCM workload. Results are retained
under `build/qbox-apollo-qvp/`. Audio functional pacing has the same limits
as QBox: sample preservation does not qualify physical timing. The standalone
machine has fixed audio routes and does not model QBox's pinmux controller.

Direct QBox Linux requalification on 2026-09-30 passed both DMA controllers'
memcpy/memset tests, four PCM cases per DMA/PIO mode including simultaneous
duplex, and four full-file 48 kHz WAV comparisons. The earlier SystemC DMA
duplex timeout did not occur with these native wrappers. Platform/core unit
tests passed 64/61 cases. Full BSP PFDI selftest failure remains separate.
Evidence: `build/qbox-apollo-qvp/qbox-qemu-components-audio-20260930/` in the
workspace. Physical timing and native I2S pinmux gating are not qualified.

The earlier direct-Linux experiment retained `qemu_dma350` but restores the
common SystemC `dw_apb_i2s` devices, audio socket and pinmux bindings. DMA1
request/ack now crosses the integer GPIO bridge. This mixed configuration
fails DMA audio: QEMU blocks reentrant DMA MMIO at offset 0x1020 and Linux
panics in `d350_get_residue`. Memory-only DMA tests pass. See the workspace
I2S document for full results. That failure is historical evidence. Reproduce the direct-Linux configuration with
`scripts/test/verify_qbox_linux_audio.py --out-dir <new-directory>`.


The current full-system and direct-Linux configurations both use native QEMU
DMA/I2S wrappers. Full-system validation uses
`scripts/test/verify_qbox_full_audio.py --out-dir <new-directory>` from the
workspace. It launches `run_qbox_yocto.sh --bsp` with foreground supervision,
checks live DT mode, and preserves the deployed WIC. PIO changes only the
DT sections of unsigned A/B UKIs in a private disk copy; kernel/initramfs
section hashes remain unchanged. Native I2S peer/request/ack links stay
inside the AP instance; DMA memory uses the existing AP global initiator.
See `doc/dwc/dw-apb-i2s.md` in the workspace for observed full-system results.

The 2026-09-30 full-system run passed all 22 BSP selftests and both DMA
controllers' memory tests in both DT modes. Audio remains FAIL: DMA PCM
0/4 (Broken pipe), PIO PCM 3/4 (one simultaneous direction fails), DMA WAV
capture timeout 2/2. PIO WAV comparisons passed 2/2 with complete files equal
to the 48 kHz source. Evidence is under
`build/qbox-apollo-qvp/qbox-full-native-audio-foreground-20260930/`.
The earlier AP-only native PASS does not qualify full-system audio timing.

Follow-up experiments on 2026-10-01 preserve freerunning, quantum and frame
pacing. DMA RAM/I2S MMIO aliases are active. The Linux PIO stream-lock
correction is retained; native/bridge telemetry and the unproven regular-IRQ
cache have been removed from active sources. Diagnostic scheduling,
`--repeat`, `--kernel` UKI replacement and tracing are archived as patches
in the workspace `doc/dma-i2s/patches/`, not enabled by the current verifiers.
Historical full DMA warm3 success (PCM 12/12, whole-WAV 6/6) required an
explicit IRQ SCHED_OTHER/audio nice -10 experiment; default-policy full DMA
and the cold/warm 10-run gate remain unqualified. The current verifiers
reject observed XRUN, PFDI timeout and RCU stall messages during the suite.
See `doc/dma-i2s/05-code-cleanup.md` and `04-implementation-results.md` in
the workspace for retained code and historical artifact provenance.

### TC397-master SPI QVP extension

`QBOX_APOLLO_VMCU_SPI_ENDPOINT=127.0.0.1:PORT` selects the independent
SPI socket client. `si_cl0_vmcu_spi` is always mapped at SI `0x2a840000`
(size `0x10000`), GIC INTID 43 / SPI index 11. It is a functional QVP
slave peripheral, not a claim of DW SSI slave or RD-Aspen silicon parity.
The existing AP SSI loopback controllers are unchanged. System reset clears
this controller before the SI GIC; AP cold reset does not reset it.

The 32-bit little-endian registers are ID `0x00` (`0x53504931`), CTRL `0x04`
(enable bit 0, FIFO reset bit 1), STATUS `0x08` (TX room/RX available/CS
active bits 0/1/2), TXCOUNT `0x0c`, RXCOUNT `0x10`, DATA `0x14` (TX write,
RX read), IRQ_STATUS `0x18`, IRQ_MASK `0x1c`, ERROR `0x20` (W1C), and
TX_COMMIT `0x24`, and CAPABILITY `0x28` (bit 0: SPI endpoint configured). FIFO depth is 64 bytes.
IRQ bits 0/1/2 are RX available/TX empty/error levels; bit 3 is sticky
CS END completion, cleared by W1C. Error bits 0/1/2 mean TX underrun,
FIFO overflow, invalid protocol. Empty TX shifts `0xff`; MOSI still arrives
and COMPLETE reports result 3; RX overflow reports fatal result 4. Firmware must validate its frame CRC.

GPIO pin 5 is SI output `SOC_SPI_REQ`, default Low. With the SPI endpoint,
GP8 input snapshots advertise mask `0x27`; UART profile retains mask `0x07`.
The request toggle is independent of SPI transport, so firmware uses SYNC,
sequence and ACK to recover pending state. No short pulse capture is promised.

SPI1 wire records are 64 bytes: magic 0..3; type 4 (HELLO=1, READY=2,
TRANSFER=3, COMPLETE=4, CANCEL=5); result 5 (0 success, 1 invalid, 2 disabled,
3 TX underrun, 4 RX overflow); flags 6 (BEGIN=1, END=2); count 7 (1..32 for transfer);
LE64 connection generation 8; LE32 transfer ID 16; LE32 nominal Hz 20;
CS 24, mode 25, word bits 26, reserved 27; data 28..59; IEEE CRC32 60..63
covering bytes 0..59. Only CS0/mode0/8-bit/MSB-first is supported. HELLO
establishes a new generation, clears CS and transfer ordering, and preserves
firmware FIFO state. Repeated same-generation HELLO preserves ordering and CS. Duplicate/out-of-order transfers do not clock data.
CANCEL closes the session. CTRL FIFO reset keeps the wire session but clears
CS. Reconnect must perform HELLO; the socket API has no disconnect callback.

The socket ingress queue is bounded to four records; callbacks only copy
records and notify SystemC. FIFO/IRQ changes occur in the SystemC owner
context. Host transfer latency and configured SCLK are not a synchronized
simulation clock, physical bus timing, or FTTI evidence. Focused native
`vmcu_spi_slave-tests` covers full duplex, fragmented framing, CS, FIFO
limits, reset, invalid settings and stale/duplicate transactions; the Lua
configuration test covers endpoint/pin/IRQ/reset wiring. Guest-level evidence
is recorded separately by the root vMCU validation workflow.

SPI socket replies use a bounded 256-byte asynchronous write queue with partial-write
retry on the socket thread and 1 ms receive polling. Queue overflow closes the
connection; reconnect discards old pending bytes. Other UART sockets keep their
existing default write path. `apollo-socket-queued-write-tests` exercises real TCP
backpressure with an 8 MiB stream and a paused receiver.

SI hardware reset emits an ordered CANCEL (reason 1, current generation and last
transfer ID) and clears the ingress overflow latch. Previously produced COMPLETE
bytes finish before CANCEL, preserving stream framing. The master renegotiates
HELLO with a new generation; old-session transfers are discarded after reset.
FIFO-only CTRL reset remains within the current session. Queued socket mode
uses a cancellable asynchronous connect, and joins its owner thread before closing
the socket. The native tests also cover overflow followed by reset/CANCEL, stale
requests, disconnected shutdown and shutdown with a partly written large stream.

TX DATA writes stage bytes in the same 64-byte FIFO. TX_COMMIT writes must equal
its current nonzero TXCOUNT, with no remaining previously committed bytes;
invalid commits set protocol ERROR bit 2. Reading TX_COMMIT returns committed
bytes remaining. CS BEGIN snapshots that count as the current transfer budget.
A commit during an idle transfer cannot change its all-`0xff` MISO stream; the
next CS BEGIN sees the complete publication. An early CS END retains unclocked
committed bytes for the next BEGIN. CTRL FIFO reset and hardware reset clear
both publication and active budget. No application frame length is built into
the peripheral, and staging does not introduce a second FIFO.

## Optional TMEx control path

The four-core full-system profile reads `QBOX_APOLLO_GPU_CONTROL=1` from
the matching Yocto Product .qboxconf. This sets bit 31 on the CL0 SMD
system ID and adds the TMEx AM device to the AP router. System/Assign
occupy 128 KiB at 0x650800000. The four PC banks and four RG banks start
at 0x650840000 and 0x6508c0000 respectively. Level interrupts use SPI 546,
558..555 and 550..547. Both AP cold and system reset clear AM state.

The v2.3 Panthor system and arbitration drivers manage four slices and
sixteen assignable windows. With this profile, AW0 also accepts direct
compute submissions through a QBox-specific UIO interface. It uses the
first 128 KiB of the Cfg4 AW0 range (0x650900000) and level SPI 559.
The Linux compatible is `qbox,tmex-csf`. Cfg2 leaves these devices absent.

| AW0 offset | 32-bit little-endian register |
| --- | --- |
| 0x00 | Read-only interface ID 0x31534351 (QCS1) |
| 0x04 | Stream GPU address, aligned to 8 |
| 0x08 | Stream length in 64-bit instructions, 1 to 256 |
| 0x0c | Write 1 to submit after clearing the previous status |
| 0x10 | Status, write one to clear. 1 done, 2 invalid stream/descriptor, 4 shader fault, 8 AW0 unavailable, 16 MMU fault |
| 0x14 | Interrupt enable mask with the same bits as status |
| 0x18, 0x1c | Translation table PA, low and high words. Zero selects local memory |
| 0x20, 0x24, 0x28 | Fault status, fault VA low and high words |
| 0x10000 to 0x1ffff | 64 KiB local memory for commands, descriptors, shader and data |

The doorbell acquires AW0 on partition 0 and closes it after synchronous
execution. No queue remains in flight between MMIO transactions. Reset
and partition deallocation clear the aperture. A failed shader can leave
partial writes. Only use results after DONE. The guest maps 128 KiB of no-map DRAM2 at
0x890000000 via UIO map1. The lower half holds four levels of 4 KiB
translation tables. The upper half contains the 64 KiB GPU address space.
Every descriptor fetch and data transfer stays inside that reservation.
The walker checks access flags, table and page permissions and execute
restrictions. The UIO path walks each page afresh. The DMA port can reuse
TLM DMI grants within the permitted DRAM ranges until invalidation or reset.

The decoder uses Mesa Panfrost `genxml/v15.xml` MOVE48, MOVE32, zero NOP
and one final RUN_COMPUTE (X increment 1, descriptor set 0). It consumes
FAU, shader program pointer, shader descriptor, global ID preloads and
job dimensions. Local size is 1×1×1 with zero offsets and at most 4096
invocations. Both profiles share a v15 interpreter with a budget of
32,768 instructions per invocation. Each dispatch gets 128 instructions per
work-item in aggregate, bounded between 2^27 and 2^30 instructions. The
remaining budget follows the dispatch across yields. Instruction, uniform and image
descriptor caches live for one dispatch slice. The interpreter supports selected
integer and FP32 operations, comparisons, shifts, BRANCHZ and global loads
and stores of 1, 2, 3, 4, 6, 8, 12 or 16 bytes. Memory and scoreboard operations
complete synchronously. Hosts with compiler support for IEEE binary16
(`_Float16`) also handle selected packed FP16 operations and conversions.
FADD.f32 and FMA.f32 with an h0 or h1 destination round to binary16
using the instruction's rounding mode and preserve the opposite half.
Rusticl uses FADD.f32 with negative zero for `vstore_half_rtz`.
Shader Program bits 18:17 select
subnormal handling. Preserve keeps both precisions, DX11 flushes FP32
only and Always flushes both. Abrupt is unsupported.
FMA.v2f16 and FADD.v2f16 support nearest-even, toward positive or negative
infinity and toward zero. A binary64 sum preserves the binary16 rounding
boundary and a residual handles directed rounding of small addends.
Regenerate the v15 decoder with
`python3 systemc-components/tmex_am/gen_tmex_v15.py <mesa>/src/panfrost/compiler/bifrost/valhall`.
Each of the 225 entries has a functional path for selected operands.
`BRANCHZI` takes absolute targets within the same 4 GiB shader region.
`tmex_graphics.h` accepts caller-supplied vertex and fragment data, coverage,
single-sample depth, stencil and color targets. The fragment tests exercise
interpolation, discard, opaque and fixed-function blending. Compute launches
have no rasterizer state. Unknown opcodes and unsupported modes can fault.
Table functions in `tmex_float.h` approximate the hardware with host math.
FPCLASS, FSINCOS_OFFSET and compact dual handles use the conventions of a
[public simulator](https://github.com/leegao/libpanthor.so/tree/5cae20a4fdd8dfc1a4a60bc993e57e567425ceee).
This inventory does not cover every opcode variant or establish bit accuracy.

### Isolated Arm CSF reset

The [Cortex-M7 platform](apollo-tmex-csf.lua) loads the original arch15.14
AM image using the Panthor section table and QBox binary offsets. It maps
static, non-protected regions, validates the stack and Thumb reset vector,
and enables QEMU guest error logging. Dynamic allocations, the live AP and
the C++ scheduler are absent from this isolated test. Run from the project
root after building the Panthor Product image.

```sh
(
  provider="$PWD/build/tmp/sysroots-components/x86_64/qbox-apollo-qvp-native/usr"
  native="$PWD/build/tmp/work/x86_64-linux/qbox-apollo-qvp-native/1.0/recipe-sysroot-native/usr"
  export LD_LIBRARY_PATH="$provider/lib:$provider/lib/qbox/modules:$native/lib"
  export TMEX_CSF_FIRMWARE="$PWD/build/tmp/work/apollo_qvp-poky-linux/nexios-image/1.0/rootfs/lib/firmware/arm/mali/arch15.14/mali_csffw.bin"
  ulimit -c 0
  timeout -k 2 15 "$provider/bin/platforms-vp" -l "$provider/share/qbox/platforms/apollo/apollo-tmex-csf.lua"
)
```

The v2.3 arch15.14 firmware starts with SP 0x0200a000 and reset vector
0x00801f81. A writable 16 KiB ITCM holds the initial vectors and code copied
by the MCU. The QEMU instance reports this fixed mapping through ITCMCR.
A successful isolated boot logs the MCU write of JOB_INT_GLOBAL_IF to
0x40001000. There is no Linux interrupt consumer in that configuration.

### Arm CSF bootstrap with direct Linux

Build the Panthor Product image and pass the matching unmodified firmware
to the Linux-only launcher. Keep the host file and the WIC in sync.

```sh
fw=build/tmp/work/apollo_qvp-poky-linux/nexios-image/1.0/rootfs/lib/firmware/arm/mali/arch15.14/mali_csffw.bin
./run_qbox_linux.sh --headless --copy-disk --csf-firmware "$fw"
```

The M7 waits in reset until the guest writes MCU_CONTROL ENABLE or AUTO.
Its [private peripheral](../../systemc-components/tmex_csf_mcu/include/tmex_csf_mcu.h)
models observed 32-bit transactions. The local controls at 0x40022000,
six window descriptors at 0x40022100 through 0x4002260c, and discovery
and power responses in the 0x40025xxx and 0x40030xxx ranges are inferred
from firmware traffic. At the inferred PWR base 0x40025800 the MCU sees
AW0's delegated domains as ALLOW bits. Its private command argument drives
power up and down for those domains only. Both processors see the same
READY state. The global-only profile retains the window values for readback.
Unknown accesses fault.

The M7 shares 64 KiB at GPU VA 0x04000000 with Linux through the AS0 page
walker. Look for MCU_CONTROL, JOB_INT_GLOBAL_IF, then an AS0 handoff with
version 0x2:0x82000000, connected=1 and writes=0x7 in qbox.log. The model
requires fresh firmware writes and reads them back through AS0 before
publishing the functional scheduler's interface to Panthor. A missing
handshake cannot fall back to a synthetic successful boot. Reset and
window release cancel the pending handoff. A new reset restores the ITCM
vectors and local data before the CPU reads its stack and PC again.
Reset includes the private QEMU instance to clear NVIC state when HALT
or SUSPEND leaves the MCU in the doorbell handler. The AP keeps running.
The shared pages remain accessible through AS0. Global doorbell 0 raises
M7 IRQ 2. The inferred bank summary, pending, clear, enable and enable-set
offsets are 0x20000, 0x20080, 0x20180, 0x20200 and 0x20280 relative to
0x40000000. The firmware owns GLB_ACK and signals the host through
JOB_INT_GLOBAL_IF. Check for `M7 GLB_ACK` and `M7 JOB_INT_GLOBAL_IF` after
the handoff. With a live driver, GLB_PING toggles bit 8 of the ACK.
The host can clear the job latch and receive further notifications.

MCU-local GPU control at 0x40025400 has separate raw, mask, status and
clear registers. A cache flush completes synchronously in the coherent
model and sets bit 17. Other observed commands (0x103, 3, 6, 0x10) have
no modeled side effects. Firmware state ACKs update AW0 MCU_STATUS.
The global-only profile exposes the two timer register banks without
connecting their interrupts. It delegates queue execution to C++.

With only `--csf-firmware`, C++ owns the groups and queues. The M7 sees
empty CSG block doorbells. Omitting the firmware option also keeps global
control and PING in C++.

### Firmware scheduling with four compute channels

Add `--csf-groups` to run the arch15.14 scheduler on the Cortex-M7.
Use the same firmware and Product image as the global-only profile.

```sh
./run_qbox_linux.sh --headless --copy-disk --csf-firmware "$fw" --csf-groups
```

The loader checks the four non-protected dynamic sections against the
arch15.14 layout. The M7 sees Linux allocations through the live AS0 page
tables. With `--csf-groups`, the default Linux command line enables
`panthor.panthor_fw_log_enable=1`. Keep this option when supplying custom
boot arguments. Panthor patches the trace pointers in the read-only MCU
section at 0x00404000. Its log ring sits in the 64 MiB shared region at
0x04000000. The GPU page tables determine which pages are accessible.
Window 0 at 0x08000000 selects a 64 MiB region for AS0 sync
objects above 4 GiB. The GPU MMU checks permissions and the DMA bus only
allows AP DRAM. These mappings expire on MCU or partition reset.

Doorbell 0 carries global and group requests. User doorbells 1 through 15
share IRQ 2. Firmware writes the CSG ACKs, requests a JASID and raises
JOB bit 0 for the group block. Linux installs the VM and acknowledges
the request. The M7 publishes the AM interface version (2.2.0.0 on
the tested image) and programs four [channels](../../systemc-components/tmex_am/include/tmex_channel.h).
Each CSHWIF has independent ring pointers, 128 registers and an interrupt
on M7 IRQ 18–21. A single worker validates the active stream and ring
in AS0 and runs GPU commands in the selected JASID.

REQ_RESOURCE and 32/64-bit SYNC_ADD, SYNC_SET and SYNC_WAIT trap to the M7. The worker resumes after
firmware acknowledges the trap and clears the event. The M7 programs
one iterator per type at 0x40031000, 0x40032000 and 0x40033000. Their
masked command completions drive IRQ 12, 14 and 16 respectively. Compute
requires a binding to the first bank (CSHWIF offset 0x28). Two distinct
streams in one group can share that bank when their JASIDs match.
Other banks are exclusive. When the M7 enables an iterator's idle IRQ
(bit 1 at offset 0xd4), a running bank with no bindings latches the event.
An armed bank also signals when the last binding is released. Firmware
clears the event through 0xd8. This lets a low-priority queue acquire
resources after a medium-priority queue. Saving or resetting a channel
drops its bindings. Saving or stopping a bank releases only that bank. A channel may acquire the same bank again
to finish a pending SYNC trap after another channel requests resources.
Count RUN_COMPUTE commands separately from iterator grants.
Firmware updates the sync object,
signals the group and publishes EXTRACT when the ring drains. IRQ 3
reports which of the 16 shared scoreboard slots can be recycled. Four
resident channels can occupy eight slots in group and stream pairs. The
M7 needs a spare slot while an evicted group awaits its retirement IRQ.
The selected scoreboard exposes its eight zero counters as a mask at
0x4003600c for the firmware's save path.
The C++ group scheduler is bypassed throughout this mode.

M7 diagnostics can read the current linear buffer start, end and read
pointer at CSHWIF offsets 0x130, 0x138 and 0x140. Traps advance the
read pointer by one instruction. The register snapshot exposes the
last saved 128 GPRs per channel. The worker retains nested CALL frames
in software. The four hardware return slots read as empty. The snapshot
does not implement hardware stack restore or GPU fault recovery.

Linux can queue more work after the fence and before EXTRACT advances.
Here `insert` in the trace is the limit selected by the MCU and `posted`
is the current Linux producer position. A single-stream group holds a new
doorbell until firmware publishes EXTRACT. In multi-stream groups the same
doorbell may also wake a peer. Forward it immediately and replay it for
each draining stream on its own EXTRACT at a 64-byte stride. If the M7
extends a running ring during EMPTY, acknowledging the event restarts
work only when the read and write pointers differ. CSG termination
discards saved execution and pending replays before the slot can be reused.

With firmware scheduling, the M7 receives timer IRQ 6 for system time
and IRQ 7 for the GPU counter. Relative compares use 8 ns and 32 ns
ticks respectively. Reprogramming, disabling or resetting a timer cancels
its pending event. The Linux profile keeps its 10 ms host tick even if
several ticks observe the same SystemC time. The firmware decides when
to enter sleep. In the
observed arch15.14 sequence, GPU_CMD 0x10 disables doorbells before
GLB_IDLE (ACK bit 26). Panthor checks MCU_CONTROL bit 31 in that
interrupt handler, then waits for MCU_STATUS HALT and checks
GLB_STATE_SLEEP. A doorbell while disabled latches
GPU_IRQ_DOORBELL_MIRROR (bit 18) for Panthor.
When Linux re-enables doorbells the MCU can service the pending work.
MCU sleep is independent of Linux runtime autosuspend. The inferred
register behavior does not model physical power or transition latency.

Check `qbox.log` for `M7 group scheduler active`, `AP UPDATE AS`,
the channel and group IDs, `trap=0x22` (resource request), `RUN_COMPUTE`,
AS0 writes and `ring drained`. Check the result and the Panthor interrupt
count in Linux separately. The AM interface allows up to eight streams per
group. The Linux probe can exercise all four adjacent pairs with
`--all-streams`. With `--cross-group` a higher priority group submits a
short compute job to the same VM and samples the long job's output before
its last store. This checks progress across groups at workgroup boundaries.
The Linux two-stream probe checks that a blocked stream can resume
after its peer signals a sync object, including a value above 32 bits.

The M7 group profile runs the MCU as a QEMU coroutine on the SystemC
thread. One instruction advances the model clock by 8 ns. This keeps
timer callbacks and the CPU handling DB0 in the same scheduling domain.
AP CPUs keep their existing time policy. The instruction rate is a
simulation parameter.

Both queue schedulers can suspend a shader at an instruction boundary.
The limits are 512 instructions per lane per turn, 131072 per slice and
4096 work-items per compute slice. The saved state belongs to a logical
stream and includes the PC, registers, CALL stack, clock sample, partially
completed warps and remaining budget. Resume checks the compute descriptors
and refreshes DMA translations. A completed store or atomic retires once.
Vertex and fragment work also preserves the primitive, coverage, sample,
depth and color state. The worker
services other ready channels between slices. If AP virtual time leads
SystemC by at least one 10 ms Linux profile quantum, the worker yields
for one quantum. Otherwise it yields for 1 us, including when there is
no AP clock sample. This lets the M7 service global requests
during long image dispatches. Protected queues and simultaneous
shader execution remain unsupported.
The register offsets are inferred from this firmware.

### Experimental Panthor access window

The Product profile in `conf/machine/include/apollo-qvp-panthor.inc` selects
`apollo-qvp-panthor.dtb`. The launcher maps the full AW0 register and
doorbell range at 0x650900000 in place of QCS1. The AM mailbox exchanges
messages between the real kernel arbitration and Panthor modules. AS0
holds the public AM interface and AS1 to AS15 serve queues. TLM DMA is
restricted to AP DRAM. GPU faults feed the AW interrupt.

The default C++ scheduler consumes the Linux AM control table at GPU VA
0x04000000, handles global and group doorbells and requests JASIDs for
up to 15 groups. Groups sharing a VM use the same JASID. CALL dispatches a
nested command stream. BRANCH and JUMP, register arithmetic, indexed
logical operations and masked transfers use a 128-register file. Each
ring interval starts with an 8192-command budget. The first IDVS draw
increases the total to 32768 for chained 32 KiB command buffers. Jumps
and later draws share that budget. Each kernel-ring CALL starts
a separate job with up to four dispatches. Nested CALLs, SYNC traps
and workgroup yields preserve that job's remaining allowance.
SYNC_ADD, SYNC_SET and SYNC_WAIT use the per-context 16 KiB system sync
buffer layout in AS0. System signals wake matching waiters in the same
context. A CSG signal wakes only the issuing group. A pending 32- or 64-bit wait retains the register
file, CALL stack and remaining budget. A peer signal wakes the stream.
Use a group doorbell to recheck after a CPU update. The extract pointer
advances after completion.

Both schedulers preserve SR0–123 per logical stream across submissions.
The kernel uses SR124–127 to call the user stream and signal completion.
PanVK stores its subqueue context in SR122–123. The MCU reads the same
register count in the four CSHWIF discovery registers at 0x40030010–1c.

The [tiler](../../systemc-components/tmex_am/include/tmex_tiler.h)
captures triangle lists and fans at RUN_IDVS2. FINISH_TILING and the heap
completion precede RUN_FRAGMENT2. A standalone clear skips vertex work.
The [tiler heap](../../systemc-components/tmex_am/include/tmex_heap.h)
stores vertex packets in guest chunks. A full heap suspends IDVS and
signals CS_TILER_OOM through the Linux CS interface. Linux can grant
additional chunks or deny the request. FINISH_FRAGMENT returns completed
chunks for reuse. On denial the model runs the installed Mesa incremental
rendering handler from guest memory. It can split triangle lists and fans
between primitives. A fan reuses the transformed hub and last outer vertex
after the partial pass, preserving primitive IDs and varying validity.
The model signals Linux directly even in M7 mode. The
private MCU iterator interrupt remains unmodeled.

The [framebuffer](../../systemc-components/tmex_am/include/tmex_framebuffer.h)
supports one color target. Tested formats include R8, RG8, RGBA8, sRGB,
RGBA4, RGB5_A1, RGB565, RGB10_A2, R16F, RG16F and R11F_G11F_B10F.
Its multisample path uses
guest sample locations, coverage masks, alpha-to-coverage and per-sample
depth and front/back stencil tests. It can resolve 2, 4, 8 or 16 samples or store sample layers for
a later shader resolve. The pre-frame color and depth loads execute Mesa
DRAW descriptors. D16, D24X8 and D32F can cross render passes using U-interleaved
sample layers. D24S8 and X24S8 share the packed layout. D32F_S8
stores stencil in a separate plane. A pair of pre-frame draws can restore
both color and depth/stencil before resuming rasterization.
Single-sample depth/stencil surfaces also accept sparse 16×16 AFBC with
linear or tiled headers. These use separate modes for packed 3-byte D24,
D24S8, S8 and X24S8 views. The model rejects split blocks and YTR for ZS.
Uniform single-sample fragments can reuse a verified
color while still charging the complete instruction count.
The [AFBC codec](../../systemc-components/tmex_am/include/tmex_afbc.h)
handles linear and tiled 16×16 headers, solid colors, raw and repeated
subblocks. R8, RG8 and RGBA8 support variable-length 4×4 payloads.
RGBA8 also supports the lossless color transform. Captured 32×8
layouts use split RGBA8 or unsplit RGB565. Nonuniform RGB565 subblocks
use raw storage. Unsupported compression modes fail explicitly on read.

Native doorbells notify a SystemC worker. Repeated notifications coalesce
per doorbell while the worker is busy. Every 16,384 GPU memory accesses it
yields for one 10 ms QVP quantum and services pending GLB_PING toggles.
A dispatch slice shares 256 lazily filled instruction entries across
work-items. This keeps the 256-word Rusticl FP16 store shader resident
and avoids repeated instruction DMA and the resulting yields. PC tags
guard against aliases. Larger shaders can still evict earlier entries.
A reset, MCU stop or window release cancels outstanding work. This scheduling
interval is a fairness policy and does not predict GPU latency. Scoreboard
slots retire synchronously. STORE_STATE and LD_GCLK_U64 sample time at
the start of each worker slice. GPU MMIO and the worker use the AP QEMU
virtual clock so that reads can progress within one SystemC quantum.
Unbound and icount initiators use SystemC time. The GPU cycle counter
runs at 2 GHz and timestamps at the QVP AP counter rate of 125 MHz.
A 64-bit access samples both halves at once.

The per-core thread discovery values match Cfg4 GPU_INFO
(THREAD_FEATURES 0x10c14000, 2048 threads, granularity 256).
Mesa uses these properties for kernel occupancy. Execution still handles
one workgroup at a time. The Rusticl profile leaves AFBC selection to Mesa.
Use an explicit modifier when testing a particular AFBC layout.
The scheduler publishes AM interface
2.0.1.0. A missing or incompatible table fails initialization.

RUN_COMPUTE and RUN_COMPUTE_INDIRECT select SRT, FAU, SPD and local
storage independently. Job offsets must be zero. Each axis is limited to 256
work-items. Rusticl can select a multidimensional group with up to
2048 work-items, e.g. 64 x 32 for read_image_float. The dispatch
limit is 67,108,864 work-items. The page
translation cache expires at every worker yield and submission boundary. It
separates read, write, execute, privilege and translation roots. Global, workgroup and
local IDs follow Mesa's v15 preload layout. One group at a time uses the
first WLS instance and a private stack per work-item. BARRIER.slot7.wait
resumes when every work-item reaches the same instruction. Divergent
barriers fault. Converged 16-lane warps support WMASK and direct or XOR
CLPER exchanges, including a partially populated last warp. Divergent
collectives fault. For 32-bit combined shift and logical instructions the
first source can select a byte or halfword. Widen it before shifting.
The arithmetic right shift sign-extends that source.
Atomic read/modify/write instructions are serialized
among work-items. Concurrent CPU and DMA access has no atomicity guarantee.

LD_PKA reads buffer data and table 62 descriptor bytes. Image operations
support selected R, RG, RGBA and BGRA formats, linear and 16×16 U-interleaved
storage, nearest and linear filtering, edge, border, repeat and mirrored
addressing. R and RG border reads fill absent channels before applying
the view swizzle, including the implicit alpha of one.
TEX_FETCH selects the array layer, mip level and sample independently.
LD_TEX and LEA_TEX use packed 16-bit S, T, Z or sample, and layer fields.
The sampler supports explicit 8.8 LOD, nearest mip selection and linear
interpolation between mip levels. Explicit gradients expose the signed
8.8 LOD component. Implicit derivatives for mip selection and anisotropic
filtering remain unsupported.
Opcode recognition does not establish complete modifier or rounding support.
After bootstrap the functional scheduler handles global and group doorbells.
Firmware-driven scheduling requires the direct Linux group option above.
Drawing is limited to the offscreen paths described above. Protected
mode and hardware timing remain outside scope.
The native OpenCL test requires a Panthor render node and the actual
guest Rusticl workload results.


For Khronos compute tests use `apollo-qvp-panthor-cts.inc` instead of
`apollo-qvp-panthor.inc`. This profile installs clinfo and OpenCL CTS,
including the GL sharing capability probe. The optional
`apollo-qvp-panthor-khronos.inc` profile also installs the Khronos OpenGL
ES and Vulkan suites. Guest QA checks selected cases and process results.
Formal conformance requires a separate qualification run.

# bsdbluezd & bsdbluez-applet

A modern C++23 FreeBSD Bluetooth daemon (**`bsdbluezd`**) implementing the **`org.bluez` D-Bus API** directly on top of FreeBSD's Netgraph Bluetooth stack (`ng_btsocket`, `libbluetooth`, `libsdp`, `devd(8)`), paired with a C++20-module Qt6 tray and manager applet (**`bsdbluez-applet`**) designed for seamless desktop integration (including `VaultBSD/noctalia` and KDE Plasma) with Capsicum sandboxing.

## Architecture

### Daemon (`bsdbluezd`)

`bsdbluezd` follows a strict layered, SOLID-aligned design separating pure wire/protocol logic from D-Bus IPC and FreeBSD platform syscalls:

- **Wire / Protocol (`libbsdbluezd_wire`)**
  - `BdAddr`, UUID normalization (16/32/128-bit Bluetooth Base UUID), CoD-to-icon mapping, safe UTF-8 validation.
  - Pure span-based HCI command builders, event decoders (Inquiry, Extended Inquiry Result, Inquiry Result with RSSI, Connection/Disconnection, Authentication, Link Key, SSP/IO Capability, Remote Name Request, LE Advertising Report / Connection Complete / LTK Request), and EIR parser (`parseEirData`).
  - BLE SMP initiator (`JustWorks`, `Passkey`, `NumericComparison`, LESC P-256 + Legacy, IRK/LTK key distribution) and ATT/GATT HoGP client (`ble_protocol`), plus Classic/BLE HID Report Descriptor parser & virtual Linux/FreeBSD `evdev` event translator (`hid_report`).
  - `/etc/bluetooth/hcsecd.conf` parser importing legacy paired device names and link keys.
- **Core State & Security Boundaries (`libbsdbluezd_core`)**
  - `BluetoothManager` state machine orchestrating adapters, multi-client discovery sessions, device lifecycle, per-adapter serialized `LE_Create_Connection` / `Inquiry_Cancel`, Classic HID & BLE HoGP/SMP sessions, virtual `uinput` injection, battery state updates, async connect/pair tracking, and hotplug reconciliation.
  - `AgentRegistry` managing registered `org.bluez.Agent1` and `org.bluez.Profile1` endpoints with automatic cleanup on `NameOwnerChanged`.
  - `FileDeviceStore` persisting adapter aliases and device records via `openat(2)` / `O_NOFOLLOW` / `0600` / `mkdirat(2)` / `renameat(2)` atomic writes with `CAP_FTRUNCATE | CAP_SEEK`, immune to symlink traversal.
  - `config` INI + CLI11 (`CLI::App`) option parser with strict validation and fail-closed system-bus checks.
- **Platform (`libbsdbluezd_platform`)**
  - `FreeBsdNetgraphBackend` (`IAdapterBackend` over `IFreeBsdBtSyscalls`) for Netgraph HCI (`ubtNhci`) enumeration, `bt_devopen`/`bt_devfilter`/`bt_devreq`, L2CAP channels & PSM listeners, `uinput` devices, child audio daemon supervision (`bta2dpd`/`bthfpd`), and `libsdp` UUID discovery.
  - `DevdMonitor` tracking `devd(8)` SEQPACKET hotplug events (`ubt*`).
  - `Sandbox` entering FreeBSD Capsicum capability mode (`cap_enter(2)`, `cap_rights_limit(2)`) with `libcasper` `system.pwd` and `system.grp` workers pre-spawned before capability confinement.
  - Single-threaded `kqueue(2)` / `poll(2)` daemon event loop cleanly decoupled from `libdbus` locking.
- **D-Bus Service (`libbsdbluezd_dbus`)**
  - `org.freedesktop.DBus.ObjectManager` (`GetManagedObjects`, `InterfacesAdded`, `InterfacesRemoved`)
  - `org.bluez.Adapter1` (`StartDiscovery`, `StopDiscovery`, `SetDiscoveryFilter`, `GetDiscoveryFilters`, `RemoveDevice`, `ConnectDevice`, properties & `Powered`/`Discoverable`/`Pairable` hardware control)
  - `org.bluez.Device1` (`Connect`, `Disconnect`, `ConnectProfile`, `DisconnectProfile`, `Pair`, `CancelPairing`, `RSSI`, `TxPower`, `UUIDs`, `Paired`, `Bonded`, `Trusted`, `Blocked`, `Connected`)
  - `org.bluez.Battery1` (`Percentage`)
  - `org.bluez.AgentManager1` & outbound `org.bluez.Agent1` pairing callbacks
  - `org.bluez.ProfileManager1`
  - `org.freedesktop.DBus.Properties`, `Introspectable`, `Peer`, and standard `org.bluez.Error.*` replies

### Qt6 Tray & GUI Applet (`bsdbluez-applet`)

Built with `-Dapplet=true`, `bsdbluez-applet` is structured entirely with C++20 modules across three layers:

- **`bsdbluez.applet.types` (`applet/src/types.cppm`, `applet/src/cli.cpp`)**
  - Pure C++23 domain snapshots (`AdapterSnapshot`, `DeviceSnapshot`, `PairingPrompt`, `MenuNode`), CLI11 (`CLI::App`) parser (`--bus system|session`, `--window`, `--tray-only`, `--applet`, `-V`/`--version`, `-h`/`--help`) in module implementation unit `applet/src/cli.cpp`, strict D-Bus object path validation (`isValidObjectPath`), and UTF-8/C0/C1/bidi display text sanitizer (`sanitizeDisplayText`).
- **`bsdbluez.applet.model` (`applet/src/model.cppm`)**
  - Pure C++23 `AppletStateModel` managing adapter/device state, visual tray states (`Unavailable`, `Disabled`, `Ready`, `Discovering`, `Connected`), tooltip composition, and stable-ID `com.canonical.dbusmenu` trees.
- **`bsdbluez.applet.qt` (`applet/src/qt_applet.cppm` + `applet/src/*.cpp`)**
  - Uses `applet/src/dbus_metatypes.hpp` in the global module fragment (GMF) so Qt `Q_DECLARE_METATYPE(...)` specializations and `moc` codegen match identically across translation units before re-exporting type aliases from the module interface.
  - **`org.kde.StatusNotifierItem` (`/StatusNotifierItem`)**: `SniService` registers with `org.kde.StatusNotifierWatcher` (re-registering on `NameOwnerChanged` / `serviceRegistered`), exposes 22px and 48px big-endian ARGB32 icon pixmaps, `ToolTip`, `Menu=/MenuBar`, and emits `NewIcon`/`NewStatus`/`NewTitle`/`NewToolTip` for Noctalia and KDE Plasma trays.
  - **`com.canonical.dbusmenu` (`/MenuBar`)**: `DbusMenuService` serves `GetLayout`, `GetGroupProperties`, `GetProperty`, `Event`/`EventGroup`, `AboutToShow` (returning `false` with async refresh), and revision-gated `LayoutUpdated`.
  - **`org.bluez.Agent1` (`/org/vaultbsd/bsdbluez/agent`)**: `BluezAgent` handles interactive PIN, passkey, display PIN/passkey, SSP confirmation, and service/pairing authorization prompts, rejecting pending calls cleanly on cancel or teardown.
  - **QWidgets Fallback Window (`MainWindow`)**: displays adapter power/discoverable/scan controls, connected devices with `Battery1.Percentage`, available devices, connect/pair/disconnect/forget actions, and `PairingDialog` prompts.

## FreeBSD Security Model

- **Default fail-closed authorization**: `--bus=system` defaults to `--auth=polkit` (falling back safely to `wheel`/`root` checks via `uid 0` + `libcasper` when queried; `--auth=none` is rejected on `--bus=system`).
- **Capsicum capability mode**: drops ambient filesystem and namespace access after initialization (`cap_enter(2)`), keeping strictly right-limited directory/socket FDs and pre-initialized `libcasper` workers (`system.pwd`, `system.grp`) for UID/group checks.
- **Hardened compilation**: `-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wformat=2 -fstack-protector-strong -Wl,-z,relro,-z,now`.
- **Filesystem & input hygiene**: state root and device files enforce owner checks (`uid == 0 || uid == euid`), `0700`/`0600` permissions, `O_NOFOLLOW`, and atomic `renameat(2)`; remote Bluetooth strings and D-Bus object paths are strictly sanitized (`sanitizeDisplayText`, `isValidObjectPath`) and rendered with `Qt::PlainText`.

## Building & Running Tests

### Dependencies & Building

All binaries (`bsdbluezd`, `bsdbluez-applet`, `bench_profile`, `bench_applet`) use [CLI11](https://github.com/CLIUtils/CLI11) (`>= 2.4`), resolved automatically from system packages (`cli11` on FreeBSD/Arch, `cli11-devel` on Fedora) or Meson's wrap fallback (`subprojects/cli11.wrap`).

### Linux / Development Checks

```sh
# Build daemon + Qt6 applet and run all 14 tests
CXX=clang++ meson setup build -Dapplet=true
ninja -C build
QT_QPA_PLATFORM=offscreen meson test -C build --print-errorlogs

# Format, clang-tidy (WarningsAsErrors: '*'), and clangd checks
./tools/check_quality.sh build

# LLVM source-based coverage (enforces >= 95% daemon and >= 95.1% applet line coverage)
CXX=clang++ ./tools/check_coverage.sh build-cov
CXX=clang++ QT_QPA_PLATFORM=offscreen ./tools/check_applet_coverage.sh build-cov-applet

# ASan+UBSan, TSan (with ASLR disabled via setarch -R), and MSan
CXX=clang++ ./tools/run_sanitizers.sh

# Valgrind Memcheck, Callgrind, and Massif profiling (daemon & applet)
CXX=clang++ ./tools/run_valgrind.sh build-vg
CXX=clang++ ./tools/run_applet_valgrind.sh build-applet-vg

# Security static analysis (clang-tidy CERT/analyzer, Clang --analyze, cppcheck)
CXX=clang++ ./tools/check_security.sh build-sec

# Clang LibFuzzer harnesses (fuzz_hci_eir, fuzz_hcsecd_config, fuzz_applet_parsers)
CXX=clang++ FUZZ_SECONDS=15 ./tools/run_fuzzers.sh build-fuzz

# Strict Doxygen API documentation build (WARN_AS_ERROR = YES)
doxygen Doxyfile
```

### Over-the-Air Audio & HFP Emulator (`tools/airpods_pro2_emulator.py`)

For Linux-to-FreeBSD physical Bluetooth radio E2E testing (`BlueZ D-Bus` + `PipeWire`), `tools/airpods_pro2_emulator.py` emulates an AirPods Pro 2 headset (`A2DP Sink` + `HFP HF`) without touching desktop default sinks/sources and saves/restores `org.bluez.Adapter1` properties (`Powered`, `Alias`, `Discoverable`, `DiscoverableTimeout`, `Pairable`) on exit/`SIGINT`/`SIGTERM`/`SIGHUP`:

```sh
# 1. Start the mock headset + Just Works SSP agent + telemetry
./tools/airpods_pro2_emulator.py serve --peer B0:60:88:AE:1B:C1 --status-file /tmp/airpods_emu.json

# 2. Capture & analyze A2DP/HFP speaker audio (auto-handles PipeWire Stream/Output/Audio & Audio/Source)
./tools/airpods_pro2_emulator.py capture-analyze --peer B0:60:88:AE:1B:C1 \
  --rate 48000 --channels 2 --duration 3.0 --expect-left-freq 440 --expect-right-freq 880 \
  --min-rms-db -20 --max-dropout-pct 5

# 3. Synthesize and inject HFP uplink mic tone (handles both Audio/Sink and PipeWire Stream/Input/Audio)
./tools/airpods_pro2_emulator.py inject-mic --peer B0:60:88:AE:1B:C1 --freq 1000 --rate 16000 --duration 4.0

# 4. Pure-Python stdlib DSP analysis on any WAV or raw PCM capture (e.g. FreeBSD bsdbluez_headset_mic)
./tools/airpods_pro2_emulator.py analyze-pcm /tmp/fb_mic.raw --rate 16000 --channels 1 --expect-freq 1000 --min-rms-db -20

# 5. Loopback & controlled BlueZ/PipeWire faults
./tools/airpods_pro2_emulator.py loopback --peer B0:60:88:AE:1B:C1 --rate 16000 --channels 1 --duration 5.0
./tools/airpods_pro2_emulator.py fault disconnect --peer B0:60:88:AE:1B:C1
./tools/airpods_pro2_emulator.py fault reconnect --peer B0:60:88:AE:1B:C1 --delay 1.0
./tools/airpods_pro2_emulator.py fault card-profile --peer B0:60:88:AE:1B:C1 --profile audio-gateway
./tools/airpods_pro2_emulator.py fault codec-switch --peer B0:60:88:AE:1B:C1 --codec aac

# Run unit tests
python3 -m unittest discover -s tools -p "test_airpods_pro2_emulator.py" -v
```

### FreeBSD Native Build

```sh
CXX=c++ meson setup build-fbsd -Dapplet=true
ninja -C build-fbsd
QT_QPA_PLATFORM=offscreen meson test -C build-fbsd --print-errorlogs
```

Enable the daemon via `rc.conf(5)` once installed from the VaultBSD pkg repository:

```sh
sysrc bsdbluezd_enable=YES
service bsdbluezd start
```

The FreeBSD ports (`comms/bsdbluezd` and `comms/bsdbluez-applet`) now live in the VaultBSD/ports tree, are built with poudriere and published to the VaultBSD pkg repository (see https://ports.vaultbsd.org/README.md). `comms/bsdbluez-applet` depends on `comms/bsdbluezd` and installs `bin/bsdbluez-applet`, the desktop entry, XDG autostart entry, and `bsdbluez-applet(1)`. This repository only contains the source; build it directly with meson as shown above.

## Verification Summary

| Check | Result |
| --- | --- |
| Code Quality (`tools/check_quality.sh`: `clang-format`, `clang-tidy`, `clangd`) | `0` errors, `0` warnings across all `49` C++23 / C++20 module files |
| Security Static Scans (`tools/check_security.sh`, Clang 23.1.5) | `0` issues across all `34` `src/` + `applet/src/` files (`clang-tidy` CERT/analyzer) and Clang Static Analyzer `--analyze` |
| Daemon LLVM Coverage (`tools/check_coverage.sh`, Clang 23.1.5) | `11/11` tests pass; **95.04%** lines (`13263/13955`), **99.03%** functions, **94.17%** regions |
| Applet LLVM Coverage (`tools/check_applet_coverage.sh`, Clang 23.1.5) | `14/14` non-benchmark tests pass; **95.14%** lines (`4013/4218`), **93.33%** functions, **91.95%** regions |
| Sanitizers (`tools/run_sanitizers.sh`, Clang 23.1.5) | `15/15` Meson tests pass under ASan+UBSan (`0` leaks/errors); `12/12` non-Qt tests pass under TSan (`--no-suite qt`, `0` races); MSan builds `test_msan_wire` + `test_applet_model` cleanly |
| FreeBSD 15.2 (`flowx13`, Clang 21.1.8 + Valgrind 3.27.1) | `15/15` Meson tests pass; Valgrind Memcheck/Callgrind/Massif pass with `0` errors / `0` definite leaks across daemon and applet suites |
| Physical Hardware E2E (`ubt0hci` `B0:60:88:AE:1B:C1`) | Verified first-attempt scan, pairing, Capsicum `/var/db/bsdbluezd` persistence, and live functionality with AirPods Pro 2 (`6C:12:70:1E:F8:90`), Logi M650 (`D4:36:14:C8:66:2D`), and Keychron K3 Max (`C5:19:CA:52:83:DF`) via `bsdbluez-applet` |

## License

BSD-3-Clause (`LICENSE`).

## Releasing & Publishing FreeBSD Ports

- **Port origin(s) in `VaultBSD/ports`:** `comms/bsdbluezd`, `comms/bsdbluez-applet` (both built from the same source tag)
- **Published target coverage (`poudriere/pkglist`):** `all` (`releng-15.1`, `releng-15.2`, `stable-15`, `current-16`)

This repository contains only source code and release tags (`vX.Y.Z`). Port definitions (`Makefile`, `distinfo`, `pkg-plist`) live in [`VaultBSD/ports`](https://github.com/VaultBSD/ports), and [`VaultBSD/ports-publisher`](https://github.com/VaultBSD/ports-publisher) builds the overlay packages with `poudriere` on the FreeBSD builder (`[self-hosted, freebsd, poudriere]`), signs the `pkg` catalogue with **ML-DSA-87**, and publishes atomically to Cloudflare R2 (`https://ports.vaultbsd.org/`).

### One-Time Builder Prerequisites

1. `VaultBSD/ports-publisher` (`main` branch) must have secrets `PKG_SIGNING_KEY`, `R2_ACCESS_KEY_ID`, `R2_SECRET_ACCESS_KEY`, `PORTS_REPO_TOKEN` (`Contents: Read-only` on `VaultBSD/ports`) and repository variables `CLOUDFLARE_ACCOUNT_ID` and `R2_BUCKET`.
2. Bootstrap the `poudriere` jails and base ports trees once on the FreeBSD builder (idempotent; first run builds world from `src.git` per target):

   ```sh
   gh workflow run setup-builder.yml -R VaultBSD/ports-publisher --ref main -f ports_ref=main
   ```

### End-to-End Release Flow (Source Update -> Published Package)

1. **Merge source changes and push a release tag in this repository**

   ```sh
   git tag v0.1.1
   git push origin v0.1.1
   ```

2. **Bump both ports and regenerate `distinfo` in `VaultBSD/ports`**

   This repository backs both `comms/bsdbluezd` and `comms/bsdbluez-applet` from the same release tag. Bump both origins using `bump.yml` (runs `make makesum` on the FreeBSD builder and opens a PR in `VaultBSD/ports`):

   ```sh
   gh workflow run bump.yml -R VaultBSD/ports -f origin=comms/bsdbluezd -f tag=v0.1.1
   gh workflow run bump.yml -R VaultBSD/ports -f origin=comms/bsdbluez-applet -f tag=v0.1.1
   ```

   Or locally on FreeBSD inside a `VaultBSD/ports` checkout (combining into one branch/PR if desired):

   ```sh
   sh scripts/bump-port.sh comms/bsdbluezd v0.1.1
   sh scripts/bump-port.sh comms/bsdbluez-applet v0.1.1
   ```

3. **Review and merge the PR in `VaultBSD/ports`**

   Confirm `Check ports tree` (`check.yml`) passes on the PR, review the `Makefile`/`distinfo`/`pkg-plist` diff, and merge into `main`.

4. **Build, sign, and publish with `VaultBSD/ports-publisher` (`publish.yml`)**

   Always run `publish.yml` against `VaultBSD/ports-publisher` `main` (all builds run on `[self-hosted, freebsd, poudriere]`):

   - **Dry run (build and ML-DSA-87 sign without uploading to R2):**

     ```sh
     gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
       -f target=releng-15.1 \
       -f ports_ref=main \
       -f publish=false
     ```

   - **Real publish to `https://ports.vaultbsd.org/` (all enabled targets, or replace `all` with `releng-15.1`):**

     ```sh
     gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
       -f target=all \
       -f ports_ref=main \
       -f publish=true \
       -f refresh_jails=false \
       -f allow_partial=false
     ```

   - **Monitor the workflow run from the CLI:**

     ```sh
     gh run list -R VaultBSD/ports-publisher -w publish.yml -L 5
     gh run watch -R VaultBSD/ports-publisher
     ```

   **`publish.yml` inputs:**

   | Input | Default | Purpose |
   | --- | --- | --- |
   | `target` | `all` | Target to build (`all`, `releng-15.1`, `releng-15.2`, `stable-15`, `current-16`) |
   | `ports_ref` | `main` | Branch, tag, or commit SHA in `VaultBSD/ports` to check out |
   | `publish` | `true` | Upload to R2 (`false` performs a build-and-sign dry run only) |
   | `refresh_jails` | `false` | Update base ports trees and rebuild poudriere jails from `src.git` before building (slow) |
   | `allow_partial` | `false` | Continue publishing even if some listed origins fail or are missing (prunes them from R2) |

   Per target, `scripts/build-target.sh` mounts `VaultBSD/ports` as `-O vaultbsd-overlay`, runs `poudriere bulk`, keeps only VaultBSD `.pkg` files, and signs with `pkg repo ... mldsa:<PKG_SIGNING_KEY>`. When `publish=true`, `scripts/publish-r2.sh` validates the `$PKGSIGN:mldsa$` signature headers, syncs `All/*.pkg` first, uploads the signed catalogue with `meta.conf` last, and prunes stale `.pkg` files.

5. **Verify on a FreeBSD host**

   ```sh
   pkg update && pkg upgrade
   ```

### Adding & Publishing a New Port

1. Tag the new source repository release (e.g. `v0.1.0`).
2. Add `<category>/<port>/` (`Makefile` using `USE_GITHUB=yes`, `GH_ACCOUNT=VaultBSD`, `GH_TAGNAME=v${DISTVERSION}`, `pkg-descr`, `pkg-plist`, and `distinfo` generated on FreeBSD with `sh scripts/bump-port.sh --resum <category>/<port>`).
3. Register `<category>/<port>` (optionally `@flavor` and `!target,...` exclusions) in `poudriere/pkglist` inside `VaultBSD/ports`.
4. Run `sh scripts/check-tree.sh` and push your branch as a PR in `VaultBSD/ports`.
5. Run a **dry-run build** pointing at your PR branch (`ports_ref=<pr-branch>`) before merging:

   ```sh
   gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
     -f target=releng-15.1 \
     -f ports_ref=<pr-branch> \
     -f publish=false
   ```

6. Once the dry run passes, merge the PR into `VaultBSD/ports` `main` and publish to R2:

   ```sh
   gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
     -f target=all \
     -f ports_ref=main \
     -f publish=true
   ```

# bsdbluezd

A modern C++23 FreeBSD Bluetooth daemon implementing the **`org.bluez` D-Bus API** directly on top of FreeBSD's Netgraph Bluetooth stack (`ng_btsocket`, `libbluetooth`, `libsdp`, `devd(8)`), designed for seamless desktop integration (including `VaultBSD/noctalia`) with Capsicum sandboxing.

## Architecture

`bsdbluezd` follows a strict layered, SOLID-aligned design separating pure wire/protocol logic from D-Bus IPC and FreeBSD platform syscalls:

- **Wire / Protocol (`libbsdbluezd_wire`)**
  - `BdAddr`, UUID normalization (16/32/128-bit Bluetooth Base UUID), CoD-to-icon mapping, safe UTF-8 validation.
  - Pure span-based HCI command builders, event decoders (Inquiry, Extended Inquiry Result, Inquiry Result with RSSI, Connection/Disconnection, Authentication, Link Key, SSP/IO Capability, Remote Name Request), and EIR parser (`parseEirData`).
  - `/etc/bluetooth/hcsecd.conf` parser importing legacy paired device names and link keys.
- **Core State & Security Boundaries (`libbsdbluezd_core`)**
  - `BluetoothManager` state machine orchestrating adapters, multi-client discovery sessions, device lifecycle, battery state updates, async connect/pair tracking, and hotplug reconciliation.
  - `AgentRegistry` managing registered `org.bluez.Agent1` and `org.bluez.Profile1` endpoints with automatic cleanup on `NameOwnerChanged`.
  - `FileDeviceStore` persisting adapter aliases and device records via `openat(2)` / `O_NOFOLLOW` / `0600` / `mkdirat(2)` / `renameat(2)` atomic writes, immune to symlink traversal.
  - `config` INI + CLI parser with strict validation and fail-closed system-bus checks.
- **Platform (`libbsdbluezd_platform`)**
  - `FreeBsdNetgraphBackend` (`IAdapterBackend` over `IFreeBsdBtSyscalls`) for Netgraph HCI (`ubtNhci`) enumeration, `bt_devopen`/`bt_devfilter`/`bt_devreq`, and `libsdp` UUID discovery.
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

## FreeBSD Security Model

- **Default fail-closed authorization**: `--bus=system` defaults to `--auth=polkit` (falling back safely to `wheel`/`root` checks via `uid 0` + `libcasper` when queried; `--auth=none` is rejected on `--bus=system`).
- **Capsicum capability mode**: drops ambient filesystem and namespace access after initialization (`cap_enter(2)`), keeping strictly right-limited directory/socket FDs and pre-initialized `libcasper` workers (`system.pwd`, `system.grp`) for UID/group checks.
- **Hardened compilation**: `-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wformat=2 -fstack-protector-strong -Wl,-z,relro,-z,now`.
- **Filesystem hygiene**: state root and device files enforce owner checks (`uid == 0 || uid == euid`), `0700`/`0600` permissions, `O_NOFOLLOW`, and atomic `renameat(2)`.

## Building & Running Tests

### Linux / Development Checks

```sh
CXX=clang++ meson setup build
ninja -C build
meson test -C build --print-errorlogs

# Format, clang-tidy (WarningsAsErrors: '*'), and clangd checks
./tools/check_quality.sh build

# LLVM source-based coverage (enforces >= 95% line coverage)
CXX=clang++ ./tools/check_coverage.sh build-cov

# ASan+UBSan, TSan (with ASLR disabled via setarch -R), and MSan
CXX=clang++ ./tools/run_sanitizers.sh

# Valgrind Memcheck, Callgrind, and Massif profiling
CXX=clang++ ./tools/run_valgrind.sh build-vg
```

### FreeBSD Native & Port Build

```sh
CXX=c++ meson setup build-fbsd
ninja -C build-fbsd
meson test -C build-fbsd --print-errorlogs
```

Enable via `rc.conf(5)` once installed from pkg / FreeBSD ports (`comms/bsdbluezd`):

```sh
sysrc bsdbluezd_enable=YES
service bsdbluezd start
```

## Verification Summary

| Check | Result |
| --- | --- |
| Code Quality (`clang-format`, `clang-tidy`, `clangd`) | 0 errors, 0 warnings across all 27 C++23 files |
| LLVM Source Coverage (`tools/check_coverage.sh`) | **95.48%** lines (`5635/5902`), **99.68%** functions, **94.40%** regions |
| Sanitizers (ASan+UBSan, TSan, MSan) | All 10/10 Meson tests pass under ASan+UBSan and TSan (`0` leaks, `0` races); MSan wire build clean |
| Valgrind Memcheck (Fedora 44 / Valgrind 3.27.1) | **0 errors, 0 definite/indirect leaks** across all 9 unit & integration test binaries |
| Valgrind Callgrind / Massif (`bench_profile`, 50k iters) | `199,985,476 Ir` total; `77.74 KiB` (`79,608 B`) peak heap |
| Release Benchmark (`-O2`, Clang `bench_profile`) | **7.52 ms** for 50,000 iterations (**150.4 ns/iter**) |
| FreeBSD 15.1-RELEASE-p7 (`flowx13`, Clang 19.1.7) | 10/10 Meson tests passing (`dbus_integration` 0.19s); port `stage`/`check-plist`/`stage-qa`/`package`/`pkg check -d` clean (`443 KiB` pkg) |
| Physical Hardware E2E (`ubt0hci` `B0:60:88:AE:1B:C1`) | Verified Capsicum `STAT=SC` + Casper `system.pwd`/`system.grp`, `/etc/bluetooth/hcsecd.conf` AirPods Pro 2 (`6C:12:70:1E:F8:90`) import, live `Discoverable` & `Powered` toggling in `hccontrol read_scan_enable`, `StartDiscovery`/`StopDiscovery`, and `AgentManager1` |

## License

BSD-3-Clause (`LICENSE`).

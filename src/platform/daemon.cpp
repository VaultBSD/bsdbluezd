/* SPDX-License-Identifier: BSD-3-Clause */
#include "platform/daemon.hpp"

#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/config.hpp"
#include "core/device_store.hpp"
#include "dbus/dbus_agent_client.hpp"
#include "dbus/dbus_auth.hpp"
#include "dbus/dbus_raii.hpp"
#include "dbus/dbus_service.hpp"
#include "platform/devd_monitor.hpp"
#include "platform/freebsd_netgraph_backend.hpp"
#include "platform/sandbox.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <dbus/dbus.h>
#include <poll.h>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

#ifdef __FreeBSD__
#include <sys/event.h>
#endif

namespace bsdbluezd {

  namespace {

    // Async-signal-safe termination flag set by SIGINT/SIGTERM handler.
    volatile std::sig_atomic_t g_stopFlag = 0; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

    void onSignal(int /*sig*/) noexcept { g_stopFlag = 1; }

    [[nodiscard]] std::uint64_t steadyNowMs() noexcept {
      return static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count()
      );
    }

  } // namespace

  Daemon::Daemon(DaemonConfig config) noexcept : m_config(std::move(config)) {}

  void Daemon::requestStop() noexcept { m_stopRequested.store(true, std::memory_order_relaxed); }

  int Daemon::run() {
    g_stopFlag = 0;
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGPIPE, SIG_IGN);

    auto syscalls = createPlatformBtSyscalls();
    FreeBsdNetgraphBackend backend(*syscalls, m_config.adapterPrefix, m_config.sandboxEnabled, m_config.verbose);
    if (m_config.sandboxEnabled) {
      if (auto hres = backend.prepareForSandbox(); !hres.has_value()) {
        std::fprintf(stderr, "bsdbluezd: helper prepare failed: %s\n", hres.error().message.c_str());
        return 1;
      }
    }
    FileDeviceStore store(m_config.stateDir, m_config.hcsecdKeysPath, m_config.hcsecdConfPath);
    if (auto r = store.openStateRoot(); !r.has_value()) {
      std::fprintf(
          stderr, "bsdbluezd: state directory unavailable (%s); continuing read-only\n", r.error().message.c_str()
      );
    }

    AgentRegistry agents;
    DbusAgentClient agentClient(nullptr);

    UniqueDbusError dbusErr;
    const DBusBusType busType = (m_config.bus == BusKind::Session) ? DBUS_BUS_SESSION : DBUS_BUS_SYSTEM;
    const UniqueDbusConnection conn(::dbus_bus_get(busType, &dbusErr.err));
    if (conn == nullptr) {
      std::fprintf(
          stderr, "bsdbluezd: failed to connect to D-Bus: %s\n",
          dbusErr.err.message != nullptr ? dbusErr.err.message : "unknown error"
      );
      return 1;
    }
    ::dbus_connection_set_exit_on_disconnect(conn.get(), FALSE);
    agentClient.setConnection(conn.get());

    Sandbox sandbox;
    AuthBackend authBackend{};
    if (m_config.sandboxEnabled) {
      if (auto prep = sandbox.prepare(m_config.authMode); !prep.has_value()) {
        std::fprintf(stderr, "bsdbluezd: sandbox prepare failed: %s\n", prep.error().message.c_str());
        return 1;
      }
      authBackend.capPwd = sandbox.capPwd();
      authBackend.capGrp = sandbox.capGrp();
    }

    DbusAuthPolicy auth(conn.get(), m_config.authMode, &authBackend);
    dbus::DbusService* servicePtr = nullptr;

    // Temporary notifier forwarding until service is constructed below.
    struct ForwardingNotifier final : public IEventNotifier {
      dbus::DbusService* target = nullptr;
      void notify(const ManagerEvent& event) override {
        if (target != nullptr) {
          target->notify(event);
        }
      }
    } notifier;

    ManagerOptions opts{
        .defaultDiscoverableTimeout = m_config.discoverableTimeout,
        .defaultPairableTimeout = m_config.pairableTimeout,
    };
    BluetoothManager manager(backend, store, agents, agentClient, notifier, opts);
    dbus::DbusService service(manager, agents, auth);
    servicePtr = &service;
    notifier.target = servicePtr;

    if (auto r = service.attach(conn.get(), "org.bluez"); !r.has_value()) {
      std::fprintf(stderr, "bsdbluezd: failed to acquire org.bluez: %s\n", r.error().message.c_str());
      return 1;
    }

    if (auto r = manager.initialize(steadyNowMs()); !r.has_value()) {
      std::fprintf(stderr, "bsdbluezd: adapter init warning: %s\n", r.error().message.c_str());
    }

    DevdMonitor devd;
    if (m_config.devdEnabled
        && !m_config.devdSocketPath.empty()
        && !devd.openSocket(m_config.devdSocketPath)
        && m_config.verbose) {
      std::fprintf(stderr, "bsdbluezd: devd socket '%s' unavailable\n", m_config.devdSocketPath.c_str());
    }

    if (m_config.sandboxEnabled) {
      int dbusFd = -1;
      (void)::dbus_connection_get_unix_fd(conn.get(), &dbusFd);
      sandbox.setProtectedFds(
          store.rootDirFd(), devd.fd(), backend.eventFileDescriptors(), dbusFd, backend.helperFileDescriptor()
      );
      if (auto entered = sandbox.enter(); entered.has_value() && *entered && m_config.verbose) {
        std::puts("bsdbluezd: entered Capsicum capability mode");
        (void)std::fflush(stdout);
      }
    }

    std::uint64_t nextSweepMs = steadyNowMs() + m_config.pollIntervalMs;

#ifdef __FreeBSD__
    const int kq = ::kqueue();
#endif

    while (!m_stopRequested.load(std::memory_order_relaxed) && g_stopFlag == 0) {
      const std::uint64_t loopNow = steadyNowMs();
      service.setNowMsProvider(loopNow);
      manager.setNowMs(loopNow);

      while (::dbus_connection_dispatch(conn.get()) == DBUS_DISPATCH_DATA_REMAINS) {
      }

      int dbusFd = -1;
      (void)::dbus_connection_get_unix_fd(conn.get(), &dbusFd);

      std::vector<pollfd> pfds;
      if (dbusFd >= 0) {
        pfds.push_back(pollfd{.fd = dbusFd, .events = POLLIN, .revents = 0});
      }
      if (devd.fd() >= 0) {
        pfds.push_back(pollfd{.fd = devd.fd(), .events = POLLIN, .revents = 0});
      }
      const auto hciFds = backend.eventFileDescriptors();
      for (const int hfd : hciFds) {
        pfds.push_back(pollfd{.fd = hfd, .events = POLLIN, .revents = 0});
      }
      const auto writeFds = backend.writeEventFileDescriptors();
      for (const int wfd : writeFds) {
        bool merged = false;
        for (auto& existing : pfds) {
          if (existing.fd == wfd) {
            existing.events =
                static_cast<short>(static_cast<unsigned>(existing.events) | static_cast<unsigned>(POLLOUT));
            merged = true;
            break;
          }
        }
        if (!merged) {
          pfds.push_back(pollfd{.fd = wfd, .events = POLLOUT, .revents = 0});
        }
      }

      const std::uint64_t now = steadyNowMs();
      const std::uint64_t nextWakeMs = std::min(nextSweepMs, manager.nextDeadlineMs().value_or(nextSweepMs));
      const int timeoutMs = (now >= nextWakeMs) ? 0 : static_cast<int>(nextWakeMs - now);

#ifdef __FreeBSD__
      if (kq >= 0) {
        std::vector<struct kevent> changes;
        changes.reserve((pfds.size() * 2U) + 1U);
        for (const auto& p : pfds) {
          if ((static_cast<unsigned>(p.events) & static_cast<unsigned>(POLLIN)) != 0U) {
            struct kevent kev{};
            EV_SET(&kev, static_cast<uintptr_t>(p.fd), EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, nullptr);
            changes.push_back(kev);
          }
          if ((static_cast<unsigned>(p.events) & static_cast<unsigned>(POLLOUT)) != 0U) {
            struct kevent kev{};
            EV_SET(&kev, static_cast<uintptr_t>(p.fd), EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, nullptr);
            changes.push_back(kev);
          }
        }
        struct timespec ts{};
        ts.tv_sec = timeoutMs / 1000;
        ts.tv_nsec = static_cast<long>(timeoutMs % 1000) * 1000000L;
        std::vector<struct kevent> outEvents(std::max<std::size_t>(changes.size(), 8U));
        const int nev = ::kevent(
            kq, changes.data(), static_cast<int>(changes.size()), outEvents.data(), static_cast<int>(outEvents.size()),
            &ts
        );
        for (int i = 0; i < nev; ++i) {
          const int readyFd = static_cast<int>(outEvents[static_cast<std::size_t>(i)].ident);
          if (outEvents[static_cast<std::size_t>(i)].filter == EVFILT_WRITE) {
            const std::uint64_t evNow = steadyNowMs();
            service.setNowMsProvider(evNow);
            manager.setNowMs(evNow);
            (void)backend.processWriteEvents(readyFd);
          } else if (outEvents[static_cast<std::size_t>(i)].filter == EVFILT_READ) {
            if (readyFd == dbusFd) {
              (void)::dbus_connection_read_write(conn.get(), 0);
            } else if (readyFd == devd.fd()) {
              if (const auto ev = devd.readEvent(); ev.has_value() && !sandbox.active()) {
                manager.onAdapterHotplug(steadyNowMs());
              }
            } else {
              const std::uint64_t evNow = steadyNowMs();
              service.setNowMsProvider(evNow);
              manager.setNowMs(evNow);
              (void)backend.processEvents(readyFd);
            }
          }
        }
      } else
#endif
      {
        const int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
        if (pr > 0) {
          for (const auto& p : pfds) {
            const auto rev = static_cast<unsigned>(p.revents);
            if ((rev & static_cast<unsigned>(POLLIN | POLLOUT | POLLERR | POLLHUP)) == 0U) {
              continue;
            }
            if (p.fd == dbusFd) {
              if ((rev & static_cast<unsigned>(POLLIN | POLLERR | POLLHUP)) != 0U) {
                (void)::dbus_connection_read_write(conn.get(), 0);
              }
            } else if (p.fd == devd.fd()) {
              if ((rev & static_cast<unsigned>(POLLIN | POLLERR | POLLHUP)) != 0U) {
                if (const auto ev = devd.readEvent(); ev.has_value() && !sandbox.active()) {
                  manager.onAdapterHotplug(steadyNowMs());
                }
              }
            } else {
              const std::uint64_t evNow = steadyNowMs();
              service.setNowMsProvider(evNow);
              manager.setNowMs(evNow);
              if ((rev & static_cast<unsigned>(POLLIN | POLLERR | POLLHUP)) != 0U) {
                std::ignore = backend.processEvents(p.fd);
              }
              if ((rev & static_cast<unsigned>(POLLOUT)) != 0U) {
                std::ignore = backend.processWriteEvents(p.fd);
              }
            }
          }
        }
      }

      if (::dbus_connection_get_is_connected(conn.get()) == FALSE) {
        break;
      }

      const std::uint64_t after = steadyNowMs();
      const auto nextDeadline = manager.nextDeadlineMs();
      if (after >= nextSweepMs || (nextDeadline.has_value() && after >= *nextDeadline)) {
        const bool sweepDue = (after >= nextSweepMs);
        service.setNowMsProvider(after);
        manager.tick(after);
        if (sweepDue) {
          nextSweepMs = after + m_config.pollIntervalMs;
        }
      }
    }

#ifdef __FreeBSD__
    if (kq >= 0) {
      ::close(kq);
    }
#endif
    service.detach();
    return 0;
  }

} // namespace bsdbluezd

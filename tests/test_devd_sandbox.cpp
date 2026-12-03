/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/types.hpp"
#include "platform/devd_monitor.hpp"
#include "platform/freebsd_netgraph_backend.hpp"
#include "platform/sandbox.hpp"
#include "tests/test_check.hpp"

#include <cstring>
#include <filesystem>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

int main() {
  using namespace bsdbluezd;
  namespace fs = std::filesystem;

  // 1. devd line parser
  const auto ev1 = parseDevdLine("+ubt0 at bus=0 hubaddr=1 port=10 devaddr=3 on uhub1\n");
  TEST_CHECK(ev1.has_value() && ev1->kind == DevdEventKind::Attach && ev1->deviceName == "ubt0");

  const auto ev2 = parseDevdLine("-ubt1 at bus=0 on uhub1");
  TEST_CHECK(ev2.has_value() && ev2->kind == DevdEventKind::Detach && ev2->deviceName == "ubt1");

  const auto ev3 = parseDevdLine("!system=DEVFS subsystem=CDEV type=CREATE cdev=ubt0\n");
  TEST_CHECK(ev3.has_value() && ev3->kind == DevdEventKind::Attach && ev3->deviceName == "ubt0");

  const auto ev4 = parseDevdLine("!system=USB subsystem=DEVICE type=DETACH cdev=ubt2\n");
  TEST_CHECK(ev4.has_value() && ev4->kind == DevdEventKind::Detach && ev4->deviceName == "ubt2");

  TEST_CHECK(!parseDevdLine("+wlan0 at bus=0\n").has_value());
  TEST_CHECK(!parseDevdLine("+ubt at bus=0\n").has_value());
  TEST_CHECK(!parseDevdLine("+ubtx at bus=0\n").has_value());
  TEST_CHECK(!parseDevdLine("!system=ACPI subsystem=ACAD type=NOTIFY\n").has_value());
  TEST_CHECK(!parseDevdLine("").has_value());

  // 2. DevdMonitor non-existent/overlong + live AF_UNIX SOCK_SEQPACKET socket
  DevdMonitor mon;
  TEST_CHECK(!mon.openSocket(""));
  TEST_CHECK(!mon.openSocket(std::string(300U, 'x')));
  TEST_CHECK(!mon.openSocket("/nonexistent/bsdbluezd_devd.sock"));
  TEST_CHECK(mon.fd() < 0);
  TEST_CHECK(!mon.readEvent().has_value());

  const fs::path sockPath = fs::temp_directory_path() / ("bsdbluezd_devd_" + std::to_string(::getpid()) + ".sock");
  ::unlink(sockPath.c_str());
  const int srv = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  TEST_CHECK(srv >= 0);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, sockPath.c_str(), sockPath.string().size());
  TEST_CHECK(::bind(srv, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
  TEST_CHECK(::listen(srv, 4) == 0);

  TEST_CHECK(mon.openSocket(sockPath.string()));
  TEST_CHECK(mon.fd() >= 0);
  const int peer = ::accept(srv, nullptr, nullptr);
  TEST_CHECK(peer >= 0);

  // Non-blocking EAGAIN returns nullopt cleanly
  TEST_CHECK(!mon.readEvent().has_value());

  const std::string line = "+ubt0 at bus=0\n";
  TEST_CHECK(::send(peer, line.data(), line.size(), 0) == static_cast<ssize_t>(line.size()));
  const auto got = mon.readEvent();
  TEST_CHECK(got.has_value() && got->kind == DevdEventKind::Attach && got->deviceName == "ubt0");

  // EOF closes socket cleanly
  ::close(peer);
  TEST_CHECK(!mon.readEvent().has_value());
  TEST_CHECK(mon.fd() < 0);
  ::close(srv);
  ::unlink(sockPath.c_str());

  // 3. Sandbox preparation & non-FreeBSD/FreeBSD execution
  Sandbox disabledBox(false);
  TEST_CHECK(disabledBox.prepare(AuthMode::Wheel).has_value());
  const auto disEntered = disabledBox.enter();
  TEST_CHECK(disEntered.has_value() && !*disEntered);

  Sandbox sbox;
  TEST_CHECK(sbox.prepare(AuthMode::Wheel).has_value());
  sbox.setProtectedFds(-1, -1, {42}, -1);
  TEST_CHECK(!inCapabilityMode());
  TEST_CHECK(sbox.capPwd() == nullptr || sbox.capGrp() != nullptr);
  TEST_CHECK(sbox.capGrp() == nullptr || sbox.capPwd() != nullptr);
  TEST_CHECK(!sbox.active());

#ifdef __FreeBSD__
  const pid_t child = ::fork();
  TEST_CHECK(child >= 0);
  if (child == 0) {
    Sandbox childBox;
    const auto prep = childBox.prepare(AuthMode::None);
    if (!prep.has_value()) {
      _exit(2);
    }
    const auto entered = childBox.enter();
    if (!entered.has_value() || !*entered || !inCapabilityMode()) {
      _exit(3);
    }
    _exit(0);
  }
  int status = 0;
  TEST_CHECK(::waitpid(child, &status, 0) == child);
  TEST_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#else
  TEST_CHECK(sbox.enter().has_value());
  // Exercise Linux stub platform syscalls cleanly
  const auto stub = createPlatformBtSyscalls();
  TEST_CHECK(stub->enumerateHciNodes("ubt").has_value());
  TEST_CHECK(!stub->openHciSocket("ubt0hci").has_value());
  TEST_CHECK(!stub->writeHciPacket(-1, {}).has_value());
  TEST_CHECK(!stub->readHciPacket(-1).has_value());
  TEST_CHECK(stub->querySdpUuids(BdAddr{}, BdAddr{}).empty());
  stub->closeHciSocket(-1);
#endif

  return 0;
}

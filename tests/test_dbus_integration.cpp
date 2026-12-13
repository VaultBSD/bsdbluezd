/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/device_store.hpp"
#include "dbus/dbus_agent_client.hpp"
#include "dbus/dbus_auth.hpp"
#include "dbus/dbus_codec.hpp"
#include "dbus/dbus_raii.hpp"
#include "dbus/dbus_service.hpp"
#include "tests/mock_backend.hpp"
#include "tests/test_check.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <dbus/dbus.h>
#include <fcntl.h>
#include <mutex>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

namespace {

  using namespace bsdbluezd;

  struct PrivateConnectionCloser {
    void operator()(DBusConnection* conn) const noexcept {
      if (conn != nullptr) {
        ::dbus_connection_close(conn);
        ::dbus_connection_unref(conn);
      }
    }
  };
  using UniquePrivateDbusConn = std::unique_ptr<DBusConnection, PrivateConnectionCloser>;

  struct ScopedDbusDaemon {
    pid_t pid = -1;
    std::string address;

    ScopedDbusDaemon(pid_t p, std::string addr) noexcept : pid(p), address(std::move(addr)) {}
    ScopedDbusDaemon(const ScopedDbusDaemon&) = delete;
    ScopedDbusDaemon& operator=(const ScopedDbusDaemon&) = delete;
    ScopedDbusDaemon(ScopedDbusDaemon&&) = delete;
    ScopedDbusDaemon& operator=(ScopedDbusDaemon&&) = delete;

    ~ScopedDbusDaemon() {
      if (pid > 0) {
        ::kill(pid, SIGTERM);
        int status = 0;
        (void)::waitpid(pid, &status, 0);
      }
    }
  };

  ScopedDbusDaemon startPrivateDbus() {
    std::array<int, 2> pipeFds{-1, -1};
    TEST_CHECK(::pipe(pipeFds.data()) == 0);
    const pid_t pid = ::fork();
    TEST_CHECK(pid >= 0);
    if (pid == 0) {
      ::close(pipeFds[0]);
      const int devNull = ::open("/dev/null", O_RDWR);
      if (devNull >= 0) {
        ::dup2(devNull, STDIN_FILENO);
        ::dup2(devNull, STDOUT_FILENO);
        ::dup2(devNull, STDERR_FILENO);
        if (devNull > STDERR_FILENO) {
          ::close(devNull);
        }
      }
      std::string prog = "dbus-daemon";
      std::string nofork = "--nofork";
      std::string fdArg = std::to_string(pipeFds[1]);
      std::string cfgArg = std::string("--config-file=") + BSDBLUEZD_TEST_DBUS_CONF;
      std::string printArg = "--print-address";
      std::array<char*, 6> args{
          prog.data(), nofork.data(), cfgArg.data(), printArg.data(), fdArg.data(), nullptr,
      };
      ::execvp("dbus-daemon", args.data());
      ::_exit(127);
    }
    ::close(pipeFds[1]);
    std::array<char, 512> buf{};
    std::string addr;
    while (true) {
      const ssize_t n = ::read(pipeFds[0], buf.data(), buf.size());
      if (n <= 0) {
        break;
      }
      addr.append(buf.data(), static_cast<std::size_t>(n));
      if (addr.contains('\n')) {
        break;
      }
    }
    ::close(pipeFds[0]);
    while (!addr.empty() && (addr.back() == '\n' || addr.back() == '\r')) {
      addr.pop_back();
    }
    TEST_CHECK(!addr.empty());
    return {pid, std::move(addr)};
  }

  UniqueDbusMessage callSync(DBusConnection* conn, DBusMessage* req) {
    UniqueDbusError err;
    UniqueDbusMessage rep(::dbus_connection_send_with_reply_and_block(conn, req, 2000, &err.err));
    TEST_CHECK(rep != nullptr);
    return rep;
  }

  UniqueDbusMessage callMaybeError(DBusConnection* conn, DBusMessage* req) {
    UniqueDbusError err;
    return UniqueDbusMessage(::dbus_connection_send_with_reply_and_block(conn, req, 2000, &err.err));
  }

  void pumpConnectionLoop(DBusConnection* conn, const std::atomic<bool>& stop) {
    int fd = -1;
    (void)::dbus_connection_get_unix_fd(conn, &fd);
    while (!stop.load(std::memory_order_relaxed)) {
      while (::dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
      }
      if (::dbus_connection_has_messages_to_send(conn) != 0) {
        ::dbus_connection_flush(conn);
      }
      if (::dbus_connection_read_write(conn, 0) == FALSE) {
        break;
      }
      if (::dbus_connection_get_dispatch_status(conn) == DBUS_DISPATCH_DATA_REMAINS) {
        continue;
      }
      if (fd >= 0) {
        pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
        (void)::poll(&pfd, 1, 2);
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  }

  void appendDictKv(DBusMessageIter* dict, const char* key, const PropertyValue& val) {
    DBusMessageIter entry{};
    TEST_CHECK(::dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry) != 0);
    TEST_CHECK(::dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key) != 0);
    TEST_CHECK(dbus::appendPropertyValue(&entry, val));
    TEST_CHECK(::dbus_message_iter_close_container(dict, &entry) != 0);
  }

  struct AgentHandlerState {
    int confirmCalls = 0;
    int pinCalls = 0;
    int displayPinCalls = 0;
    int passkeyCalls = 0;
    int displayPasskeyCalls = 0;
    int authCalls = 0;
    int serviceCalls = 0;
    int cancelCalls = 0;
    int releaseCalls = 0;
    const char* rejectWith = nullptr;
    bool sendBadPinReply = false;
    bool sendBadPasskeyReply = false;
  };

  DBusHandlerResult handleMockAgentMessage(DBusConnection* conn, DBusMessage* msg, void* ud) {
    auto* st = static_cast<AgentHandlerState*>(ud);
    if (st == nullptr
        || ::dbus_message_get_interface(msg) == nullptr
        || std::string_view(::dbus_message_get_interface(msg)) != dbus::kAgentInterface) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    const std::string_view m(::dbus_message_get_member(msg));
    if (m == "Cancel") {
      ++st->cancelCalls;
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "Release") {
      ++st->releaseCalls;
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (st->rejectWith != nullptr) {
      const UniqueDbusMessage rep(::dbus_message_new_error(msg, st->rejectWith, "agent declined"));
      (void)::dbus_connection_send(conn, rep.get(), nullptr);
      ::dbus_connection_flush(conn);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    const UniqueDbusMessage rep(::dbus_message_new_method_return(msg));
    if (m == "RequestConfirmation") {
      ++st->confirmCalls;
    } else if (m == "DisplayPinCode") {
      ++st->displayPinCalls;
    } else if (m == "DisplayPasskey") {
      ++st->displayPasskeyCalls;
    } else if (m == "RequestAuthorization") {
      ++st->authCalls;
    } else if (m == "AuthorizeService") {
      ++st->serviceCalls;
    } else if (m == "RequestPinCode") {
      ++st->pinCalls;
      if (!st->sendBadPinReply) {
        const char* pin = "0000";
        TEST_CHECK(::dbus_message_append_args(rep.get(), DBUS_TYPE_STRING, &pin, DBUS_TYPE_INVALID) != 0);
      }
    } else if (m == "RequestPasskey") {
      ++st->passkeyCalls;
      if (!st->sendBadPasskeyReply) {
        const dbus_uint32_t pk = 654321U;
        TEST_CHECK(::dbus_message_append_args(rep.get(), DBUS_TYPE_UINT32, &pk, DBUS_TYPE_INVALID) != 0);
      }
    }
    (void)::dbus_connection_send(conn, rep.get(), nullptr);
    ::dbus_connection_flush(conn);
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  void runAgentRoundtrip(
      DbusAgentClient& client, DBusConnection* cliConn, const AgentRegistration& reg, const PairingRequest& req,
      const PairingReply& expected
  ) {
    struct State {
      std::mutex mtx;
      bool done = false;
      PairingReply got{};
    } st;
    client.request(reg, req, [&st](const PairingReply& rep) {
      const std::scoped_lock lk(st.mtx);
      st.got = rep;
      st.done = true;
    });
    const auto isDone = [&st] {
      const std::scoped_lock lk(st.mtx);
      return st.done;
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!isDone() && std::chrono::steady_clock::now() < deadline) {
      ::dbus_connection_read_write_dispatch(cliConn, 5);
    }
    const std::scoped_lock lk(st.mtx);
    TEST_CHECK(st.done);
    TEST_CHECK(st.got.accepted == expected.accepted);
    if (expected.accepted) {
      TEST_CHECK(st.got.pinCode == expected.pinCode);
      TEST_CHECK(st.got.passkey == expected.passkey);
    } else {
      TEST_CHECK(st.got.rejectError == expected.rejectError);
    }
  }

  void testIntrospectPeerAndManagers(DBusConnection* cliConn) {
    UniqueDbusError cErr;
    for (const char* ipath : {"/", "/org", "/org/bluez", "/org/bluez/hci0", "/org/bluez/hci0/dev_6C_12_70_1E_F8_90"}) {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", ipath, dbus::kIntrospectableInterface, "Introspect")
      );
      const auto rep = callSync(cliConn, req.get());
      const char* xml = nullptr;
      TEST_CHECK(::dbus_message_get_args(rep.get(), &cErr.err, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(xml != nullptr);
    }
    const UniqueDbusMessage badIntro(
        ::dbus_message_new_method_call("org.bluez", "/no/such/path", dbus::kIntrospectableInterface, "Introspect")
    );
    TEST_CHECK(callMaybeError(cliConn, badIntro.get()) == nullptr);

    const UniqueDbusMessage pingReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPeerInterface, "Ping")
    );
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, pingReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    const UniqueDbusMessage midReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPeerInterface, "GetMachineId")
    );
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, midReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    const UniqueDbusMessage badPeer(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPeerInterface, "Bogus")
    );
    TEST_CHECK(callMaybeError(cliConn, badPeer.get()) == nullptr);

    const UniqueDbusMessage omReq(
        ::dbus_message_new_method_call("org.bluez", "/", dbus::kObjectManagerInterface, "GetManagedObjects")
    );
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, omReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    const UniqueDbusMessage badOm(
        ::dbus_message_new_method_call("org.bluez", "/", dbus::kObjectManagerInterface, "Bogus")
    );
    TEST_CHECK(callMaybeError(cliConn, badOm.get()) == nullptr);

    const char* apath = "/org/noctalia/BluetoothAgent";
    const char* cap = "KeyboardDisplay";
    const UniqueDbusMessage regReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kAgentManagerInterface, "RegisterAgent")
    );
    TEST_CHECK(
        ::dbus_message_append_args(
            regReq.get(), DBUS_TYPE_OBJECT_PATH, &apath, DBUS_TYPE_STRING, &cap, DBUS_TYPE_INVALID
        )
        != 0
    );
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, regReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    const UniqueDbusMessage defReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kAgentManagerInterface, "RequestDefaultAgent")
    );
    TEST_CHECK(::dbus_message_append_args(defReq.get(), DBUS_TYPE_OBJECT_PATH, &apath, DBUS_TYPE_INVALID) != 0);
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, defReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    const UniqueDbusMessage unregReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kAgentManagerInterface, "UnregisterAgent")
    );
    TEST_CHECK(::dbus_message_append_args(unregReq.get(), DBUS_TYPE_OBJECT_PATH, &apath, DBUS_TYPE_INVALID) != 0);
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, unregReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    const UniqueDbusMessage reReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kAgentManagerInterface, "RegisterAgent")
    );
    TEST_CHECK(
        ::dbus_message_append_args(
            reReq.get(), DBUS_TYPE_OBJECT_PATH, &apath, DBUS_TYPE_STRING, &cap, DBUS_TYPE_INVALID
        )
        != 0
    );
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, reReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    TEST_CHECK(
        callMaybeError(
            cliConn,
            UniqueDbusMessage(
                ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kAgentManagerInterface, "NoSuch")
            )
                .get()
        )
        == nullptr
    );

    const char* ppath = "/org/noctalia/HfpProfile";
    const char* uuid = "111e";
    const UniqueDbusMessage pReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kProfileManagerInterface, "RegisterProfile")
    );
    DBusMessageIter it{};
    ::dbus_message_iter_init_append(pReq.get(), &it);
    TEST_CHECK(::dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &ppath) != 0);
    TEST_CHECK(::dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &uuid) != 0);
    DBusMessageIter dict{};
    TEST_CHECK(::dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict) != 0);
    appendDictKv(&dict, "Name", PropertyValue::fromString("HFP AG"));
    appendDictKv(&dict, "Service", PropertyValue::fromString("0000111f-0000-1000-8000-00805f9b34fb"));
    appendDictKv(&dict, "Role", PropertyValue::fromString("server"));
    appendDictKv(&dict, "Channel", PropertyValue::fromUint16(3U));
    appendDictKv(&dict, "PSM", PropertyValue::fromUint16(25U));
    appendDictKv(&dict, "RequireAuthentication", PropertyValue::fromBool(true));
    appendDictKv(&dict, "RequireAuthorization", PropertyValue::fromBool(false));
    appendDictKv(&dict, "AutoConnect", PropertyValue::fromBool(true));
    TEST_CHECK(::dbus_message_iter_close_container(&it, &dict) != 0);
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, pReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    const UniqueDbusMessage unpReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kProfileManagerInterface, "UnregisterProfile")
    );
    TEST_CHECK(::dbus_message_append_args(unpReq.get(), DBUS_TYPE_OBJECT_PATH, &ppath, DBUS_TYPE_INVALID) != 0);
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, unpReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    TEST_CHECK(
        callMaybeError(
            cliConn,
            UniqueDbusMessage(
                ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kProfileManagerInterface, "Bogus")
            )
                .get()
        )
        == nullptr
    );
  }

  void testAdapterAndDeviceApis(
      DBusConnection* cliConn, BluetoothManager& mgr, test::MockAuthPolicy& auth, AgentHandlerState& agentSt
  ) {
    {
      const UniqueDbusMessage gdfReq(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "GetDiscoveryFilters")
      );
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, gdfReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

      const UniqueDbusMessage sdfReq(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "SetDiscoveryFilter")
      );
      DBusMessageIter it{};
      ::dbus_message_iter_init_append(sdfReq.get(), &it);
      DBusMessageIter dict{};
      TEST_CHECK(::dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict) != 0);
      appendDictKv(&dict, "UUIDs", PropertyValue::fromStringArray({"111e"}));
      appendDictKv(&dict, "RSSI", PropertyValue::fromInt16(-75));
      appendDictKv(&dict, "Pathloss", PropertyValue::fromUint16(10U));
      appendDictKv(&dict, "Transport", PropertyValue::fromString("auto"));
      appendDictKv(&dict, "DuplicateData", PropertyValue::fromBool(true));
      appendDictKv(&dict, "Discoverable", PropertyValue::fromBool(false));
      appendDictKv(&dict, "Pattern", PropertyValue::fromString("Head"));
      TEST_CHECK(::dbus_message_iter_close_container(&it, &dict) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, sdfReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

      const UniqueDbusMessage cdReq(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "ConnectDevice")
      );
      DBusMessageIter cdit{};
      ::dbus_message_iter_init_append(cdReq.get(), &cdit);
      DBusMessageIter cdict{};
      TEST_CHECK(::dbus_message_iter_open_container(&cdit, DBUS_TYPE_ARRAY, "{sv}", &cdict) != 0);
      appendDictKv(&cdict, "Address", PropertyValue::fromString("DE:AD:BE:EF:00:01"));
      appendDictKv(&cdict, "AddressType", PropertyValue::fromString("random"));
      TEST_CHECK(::dbus_message_iter_close_container(&cdit, &cdict) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, cdReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

      const char* aiface = dbus::kAdapterInterface;
      for (const char* prop :
           {"Address", "AddressType", "Name", "Alias", "Class", "Powered", "PowerState", "Discoverable",
            "DiscoverableTimeout", "Pairable", "PairableTimeout", "Discovering", "UUIDs", "Modalias", "Roles"}) {
        const UniqueDbusMessage gReq(
            ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Get")
        );
        TEST_CHECK(
            ::dbus_message_append_args(
                gReq.get(), DBUS_TYPE_STRING, &aiface, DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID
            )
            != 0
        );
        TEST_CHECK(::dbus_message_get_type(callSync(cliConn, gReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      }

      const UniqueDbusMessage gaReq(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "GetAll")
      );
      TEST_CHECK(::dbus_message_append_args(gaReq.get(), DBUS_TYPE_STRING, &aiface, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, gaReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

      const char* prop = "Discoverable";
      const UniqueDbusMessage sReq(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Set")
      );
      DBusMessageIter sit{};
      ::dbus_message_iter_init_append(sReq.get(), &sit);
      ::dbus_message_iter_append_basic(&sit, DBUS_TYPE_STRING, &aiface);
      ::dbus_message_iter_append_basic(&sit, DBUS_TYPE_STRING, &prop);
      TEST_CHECK(dbus::appendVariantBool(&sit, true));
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, sReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discoverable);

      TEST_CHECK(
          ::dbus_message_get_type(callSync(
                                      cliConn,
                                      UniqueDbusMessage(
                                          ::dbus_message_new_method_call(
                                              "org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "StartDiscovery"
                                          )
                                      )
                                          .get()
          )
                                      .get())
          == DBUS_MESSAGE_TYPE_METHOD_RETURN
      );
      TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discovering);

      TEST_CHECK(
          ::dbus_message_get_type(callSync(
                                      cliConn,
                                      UniqueDbusMessage(
                                          ::dbus_message_new_method_call(
                                              "org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "StopDiscovery"
                                          )
                                      )
                                          .get()
          )
                                      .get())
          == DBUS_MESSAGE_TYPE_METHOD_RETURN
      );
      TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->discovering);

      const UniqueDbusMessage clrReq(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "SetDiscoveryFilter")
      );
      DBusMessageIter clrit{};
      ::dbus_message_iter_init_append(clrReq.get(), &clrit);
      DBusMessageIter clrdict{};
      TEST_CHECK(::dbus_message_iter_open_container(&clrit, DBUS_TYPE_ARRAY, "{sv}", &clrdict) != 0);
      TEST_CHECK(::dbus_message_iter_close_container(&clrit, &clrdict) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, clrReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }

    const std::string testDevPath = "/org/bluez/hci0/dev_AA_11_22_33_44_55";
    const auto testAddr = *BdAddr::parse("AA:11:22:33:44:55");
    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {hci::DiscoveryEntry{
                .address = testAddr,
                .deviceClass = 0x240418U,
                .rssi = -50,
                .eir = hci::EirData{.localName = "Test Headset", .txPower = -3, .appearance = 0x03C1U},
            }}
        }
    );
    TEST_CHECK(mgr.getDevice(testDevPath).has_value());

    {
      const UniqueDbusMessage pairReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kDeviceInterface, "Pair")
      );
      DBusPendingCall* rawPc = nullptr;
      TEST_CHECK(::dbus_connection_send_with_reply(cliConn, pairReq.get(), &rawPc, 5000) != 0);
      const UniqueDbusPendingCall pc(rawPc);

      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      mgr.handleHciEvent("hci0", hci::EvtUserConfirmationRequest{.address = testAddr, .numericValue = 112233U});

      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (::dbus_pending_call_get_completed(pc.get()) == FALSE && std::chrono::steady_clock::now() < deadline) {
        ::dbus_connection_read_write_dispatch(cliConn, 10);
        if (agentSt.confirmCalls > 0) {
          mgr.handleHciEvent("hci0", hci::EvtSimplePairingComplete{.status = 0U, .address = testAddr});
          mgr.handleHciEvent("hci0", hci::EvtLinkKeyNotification{.address = testAddr, .linkKey = {5}, .keyType = 4U});
          break;
        }
      }
      while (::dbus_pending_call_get_completed(pc.get()) == FALSE && std::chrono::steady_clock::now() < deadline) {
        ::dbus_connection_read_write_dispatch(cliConn, 10);
      }
      TEST_CHECK(agentSt.confirmCalls == 1 && ::dbus_pending_call_get_completed(pc.get()) != FALSE);
      const UniqueDbusMessage pairRep(::dbus_pending_call_steal_reply(pc.get()));
      TEST_CHECK(pairRep != nullptr && ::dbus_message_get_type(pairRep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      TEST_CHECK(mgr.getDevice(testDevPath)->paired);
    }

    TEST_CHECK(mgr.updateDeviceBattery(testDevPath, 92U).has_value());
    for (const char* bprop : {"Percentage", "Source"}) {
      const char* biface = dbus::kBatteryInterface;
      const UniqueDbusMessage gReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kPropertiesInterface, "Get")
      );
      TEST_CHECK(
          ::dbus_message_append_args(gReq.get(), DBUS_TYPE_STRING, &biface, DBUS_TYPE_STRING, &bprop, DBUS_TYPE_INVALID)
          != 0
      );
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, gReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }
    for (const char* ifn : {dbus::kBatteryInterface, dbus::kDeviceInterface}) {
      const UniqueDbusMessage gaReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kPropertiesInterface, "GetAll")
      );
      TEST_CHECK(::dbus_message_append_args(gaReq.get(), DBUS_TYPE_STRING, &ifn, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, gaReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }

    const char* iface = dbus::kDeviceInterface;
    for (const char* dprop : {"Address",
                              "AddressType",
                              "Name",
                              "Alias",
                              "Class",
                              "Appearance",
                              "Icon",
                              "Paired",
                              "Bonded",
                              "Trusted",
                              "Blocked",
                              "LegacyPairing",
                              "Connected",
                              "UUIDs",
                              "Modalias",
                              "Adapter",
                              "ServicesResolved",
                              "WakeAllowed",
                              "RSSI",
                              "TxPower"}) {
      const UniqueDbusMessage gReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kPropertiesInterface, "Get")
      );
      TEST_CHECK(
          ::dbus_message_append_args(gReq.get(), DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &dprop, DBUS_TYPE_INVALID)
          != 0
      );
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, gReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }

    {
      const UniqueDbusMessage cReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kDeviceInterface, "Connect")
      );
      DBusPendingCall* rawPc = nullptr;
      TEST_CHECK(::dbus_connection_send_with_reply(cliConn, cReq.get(), &rawPc, 5000) != 0);
      const UniqueDbusPendingCall pc(rawPc);
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0011U, .address = testAddr});
      while (::dbus_pending_call_get_completed(pc.get()) == FALSE) {
        ::dbus_connection_read_write_dispatch(cliConn, 10);
      }
      const UniqueDbusMessage cRep(::dbus_pending_call_steal_reply(pc.get()));
      TEST_CHECK(cRep != nullptr && ::dbus_message_get_type(cRep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

      const UniqueDbusMessage dcReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kDeviceInterface, "Disconnect")
      );
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, dcReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0011U, .reason = 0x16U});
    }

    const char* prop = "Trusted";
    const UniqueDbusMessage setReq(
        ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kPropertiesInterface, "Set")
    );
    DBusMessageIter it{};
    ::dbus_message_iter_init_append(setReq.get(), &it);
    ::dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    ::dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    TEST_CHECK(dbus::appendVariantBool(&it, true));
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, setReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    TEST_CHECK(mgr.getDevice(testDevPath)->trusted);

    {
      const UniqueDbusMessage cpReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kDeviceInterface, "ConnectProfile")
      );
      const char* uuid = "111e";
      TEST_CHECK(::dbus_message_append_args(cpReq.get(), DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID) != 0);
      DBusPendingCall* rawPc = nullptr;
      TEST_CHECK(::dbus_connection_send_with_reply(cliConn, cpReq.get(), &rawPc, 5000) != 0);
      const UniqueDbusPendingCall pc(rawPc);
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0012U, .address = testAddr});
      while (::dbus_pending_call_get_completed(pc.get()) == FALSE) {
        ::dbus_connection_read_write_dispatch(cliConn, 10);
      }
      const UniqueDbusMessage cpRep(::dbus_pending_call_steal_reply(pc.get()));
      TEST_CHECK(cpRep != nullptr && ::dbus_message_get_type(cpRep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

      const UniqueDbusMessage dpReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kDeviceInterface, "DisconnectProfile")
      );
      TEST_CHECK(::dbus_message_append_args(dpReq.get(), DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, dpReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0012U, .reason = 0x16U});
    }

    // RSSI was cleared on disconnect -> verify UnknownProperty error branch
    {
      const char* rprop = "RSSI";
      const UniqueDbusMessage rReq(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kPropertiesInterface, "Get")
      );
      TEST_CHECK(
          ::dbus_message_append_args(rReq.get(), DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &rprop, DBUS_TYPE_INVALID)
          != 0
      );
      TEST_CHECK(callMaybeError(cliConn, rReq.get()) == nullptr);
    }

    const UniqueDbusMessage capReq(
        ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kDeviceInterface, "CancelPairing")
    );
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, capReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);

    TEST_CHECK(mgr.updateDeviceBattery(testDevPath, 80U).has_value());
    TEST_CHECK(mgr.updateDeviceBattery(testDevPath, 75U).has_value());
    // Also attach battery to dev_DE_AD_BE_EF_00_01 and remove it while Battery1 is present
    TEST_CHECK(mgr.updateDeviceBattery("/org/bluez/hci0/dev_DE_AD_BE_EF_00_01", 60U).has_value());
    {
      const UniqueDbusMessage rm2(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "RemoveDevice")
      );
      const char* dp2 = "/org/bluez/hci0/dev_DE_AD_BE_EF_00_01";
      TEST_CHECK(::dbus_message_append_args(rm2.get(), DBUS_TYPE_OBJECT_PATH, &dp2, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, rm2.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }

    // Cover GetManagedObjects + Introspect while a device has Battery1 present
    TEST_CHECK(
        ::dbus_message_get_type(
            callSync(
                cliConn,
                UniqueDbusMessage(
                    ::dbus_message_new_method_call("org.bluez", "/", dbus::kObjectManagerInterface, "GetManagedObjects")
                )
                    .get()
            )
                .get()
        )
        == DBUS_MESSAGE_TYPE_METHOD_RETURN
    );
    TEST_CHECK(
        ::dbus_message_get_type(callSync(
                                    cliConn,
                                    UniqueDbusMessage(
                                        ::dbus_message_new_method_call(
                                            "org.bluez", testDevPath.c_str(), dbus::kIntrospectableInterface,
                                            "Introspect"
                                        )
                                    )
                                        .get()
        )
                                    .get())
        == DBUS_MESSAGE_TYPE_METHOD_RETURN
    );

    // Cover Properties.Set on Battery1 (read-only interface), wrong prop types, invalid filter/ConnectDevice/Profile
    // dicts
    {
      const char* bif = dbus::kBatteryInterface;
      const char* bpr = "Percentage";
      const UniqueDbusMessage bSet(
          ::dbus_message_new_method_call("org.bluez", testDevPath.c_str(), dbus::kPropertiesInterface, "Set")
      );
      DBusMessageIter bit{};
      ::dbus_message_iter_init_append(bSet.get(), &bit);
      ::dbus_message_iter_append_basic(&bit, DBUS_TYPE_STRING, &bif);
      ::dbus_message_iter_append_basic(&bit, DBUS_TYPE_STRING, &bpr);
      TEST_CHECK(dbus::appendVariantUint8(&bit, 50U));
      TEST_CHECK(callMaybeError(cliConn, bSet.get()) == nullptr);
    }

    // Cover RemoveDevice when Battery1 is present + ConnectProfile/DisconnectProfile with bad UUID arg
    {
      const char* badUuid = "not-a-uuid";
      const UniqueDbusMessage badCp(
          ::dbus_message_new_method_call(
              "org.bluez", "/org/bluez/hci0/dev_6C_12_70_1E_F8_90", dbus::kDeviceInterface, "ConnectProfile"
          )
      );
      TEST_CHECK(::dbus_message_append_args(badCp.get(), DBUS_TYPE_STRING, &badUuid, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(callMaybeError(cliConn, badCp.get()) == nullptr);

      const UniqueDbusMessage badDp(
          ::dbus_message_new_method_call(
              "org.bluez", "/org/bluez/hci0/dev_6C_12_70_1E_F8_90", dbus::kDeviceInterface, "DisconnectProfile"
          )
      );
      TEST_CHECK(::dbus_message_append_args(badDp.get(), DBUS_TYPE_STRING, &badUuid, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(callMaybeError(cliConn, badDp.get()) == nullptr);
    }

    const UniqueDbusMessage rmReq(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "RemoveDevice")
    );
    const char* dp = testDevPath.c_str();
    TEST_CHECK(::dbus_message_append_args(rmReq.get(), DBUS_TYPE_OBJECT_PATH, &dp, DBUS_TYPE_INVALID) != 0);
    TEST_CHECK(::dbus_message_get_type(callSync(cliConn, rmReq.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    TEST_CHECK(!mgr.getDevice(testDevPath).has_value());

    auth.setAllow(false);
    for (const auto& call : std::vector<std::array<const char*, 3>>{
             {"/org/bluez", dbus::kAgentManagerInterface, "RegisterAgent"},
             {"/org/bluez", dbus::kProfileManagerInterface, "RegisterProfile"},
             {"/org/bluez/hci0", dbus::kAdapterInterface, "StartDiscovery"},
             {"/org/bluez/hci0/dev_6C_12_70_1E_F8_90", dbus::kDeviceInterface, "Connect"},
         }) {
      TEST_CHECK(
          callMaybeError(
              cliConn, UniqueDbusMessage(::dbus_message_new_method_call("org.bluez", call[0], call[1], call[2])).get()
          )
          == nullptr
      );
    }
    // Also deny Properties.Set auth path
    {
      const char* bif2 = dbus::kAdapterInterface;
      const char* bpr2 = "Powered";
      const UniqueDbusMessage deniedSet(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Set")
      );
      DBusMessageIter dsIt{};
      ::dbus_message_iter_init_append(deniedSet.get(), &dsIt);
      ::dbus_message_iter_append_basic(&dsIt, DBUS_TYPE_STRING, &bif2);
      ::dbus_message_iter_append_basic(&dsIt, DBUS_TYPE_STRING, &bpr2);
      TEST_CHECK(dbus::appendVariantBool(&dsIt, true));
      TEST_CHECK(callMaybeError(cliConn, deniedSet.get()) == nullptr);
    }
    auth.setAllow(true);
  }

  void testDirectCodecAndServiceEdgeCases(
      DBusConnection* cliConn, const std::string& dbusAddr, BluetoothManager& mgr, AgentRegistry& agents,
      IAuthPolicy& auth
  ) {
    for (const auto& call : std::vector<std::array<const char*, 3>>{
             {"/missing", dbus::kPropertiesInterface, "GetAll"},
             {"/org/bluez/hci0", dbus::kPropertiesInterface, "Bogus"},
             {"/org/bluez/hci0", "org.bluez.Unknown", "Foo"},
             {"/missing", dbus::kAdapterInterface, "StartDiscovery"},
             {"/org/bluez/hci0", dbus::kAdapterInterface, "Bogus"},
             {"/org/bluez/hci0", dbus::kAdapterInterface, "SetDiscoveryFilter"},
             {"/org/bluez/hci0", dbus::kAdapterInterface, "RemoveDevice"},
             {"/org/bluez/hci0", dbus::kAdapterInterface, "ConnectDevice"},
             {"/missing", dbus::kDeviceInterface, "Connect"},
             {"/org/bluez/hci0/dev_6C_12_70_1E_F8_90", dbus::kDeviceInterface, "Bogus"},
             {"/org/bluez/hci0/dev_6C_12_70_1E_F8_90", dbus::kDeviceInterface, "ConnectProfile"},
             {"/org/bluez/hci0/dev_6C_12_70_1E_F8_90", dbus::kDeviceInterface, "DisconnectProfile"},
             {"/org/bluez", dbus::kAgentManagerInterface, "RegisterAgent"},
             {"/org/bluez", dbus::kAgentManagerInterface, "UnregisterAgent"},
             {"/org/bluez", dbus::kAgentManagerInterface, "RequestDefaultAgent"},
             {"/org/bluez", dbus::kProfileManagerInterface, "RegisterProfile"},
             {"/org/bluez", dbus::kProfileManagerInterface, "UnregisterProfile"},
         }) {
      TEST_CHECK(
          callMaybeError(
              cliConn, UniqueDbusMessage(::dbus_message_new_method_call("org.bluez", call[0], call[1], call[2])).get()
          )
          == nullptr
      );
    }

    const UniqueDbusMessage badProp(
        ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Get")
    );
    const char* aif = dbus::kAdapterInterface;
    const char* np = "NoSuch";
    TEST_CHECK(
        ::dbus_message_append_args(badProp.get(), DBUS_TYPE_STRING, &aif, DBUS_TYPE_STRING, &np, DBUS_TYPE_INVALID) != 0
    );
    TEST_CHECK(callMaybeError(cliConn, badProp.get()) == nullptr);
    TEST_CHECK(
        callMaybeError(
            cliConn,
            UniqueDbusMessage(
                ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Set")
            )
                .get()
        )
        == nullptr
    );
    TEST_CHECK(
        callMaybeError(
            cliConn,
            UniqueDbusMessage(
                ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Get")
            )
                .get()
        )
        == nullptr
    );

    const UniqueDbusMessage msg(::dbus_message_new_method_call("org.bluez", "/", "org.test", "Test"));
    DBusMessageIter it{};
    ::dbus_message_iter_init_append(msg.get(), &it);
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromUint8(42U)));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromUint16(12U)));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromUint32(34U)));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromInt16(-9)));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromObjectPath("/org/bluez/hci0")));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromBool(false)));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromString("abc")));
    TEST_CHECK(dbus::appendPropertyValue(&it, PropertyValue::fromStringArray({"x", "y"})));

    DBusMessageIter rd{};
    TEST_CHECK(::dbus_message_iter_init(msg.get(), &rd) != 0);
    for (int k = 0; k < 8; ++k) {
      TEST_CHECK(dbus::readVariantPropertyValue(&rd).has_value());
      ::dbus_message_iter_next(&rd);
    }
    TEST_CHECK(!dbus::readVariantPropertyValue(&rd).has_value());
    TEST_CHECK(!dbus::readVariantPropertyValue(nullptr).has_value());

    dbus::DbusService auxSvc(mgr, agents, auth);
    TEST_CHECK(!auxSvc.attach(nullptr, "org.bluez").has_value());
    TEST_CHECK(!dbus::getBatteryPropertyValue(BatteryState{.present = false}, "Percentage").has_value());
    TEST_CHECK(!dbus::getBatteryPropertyValue(BatteryState{.present = true}, "Bogus").has_value());
    TEST_CHECK(!dbus::getAudioPropertyValue(AudioState{}, "ActiveProfile").has_value());
    TEST_CHECK(
        !dbus::getAudioPropertyValue(AudioState{.availableProfiles = {"a2dp_sink", "off"}}, "Bogus").has_value()
    );
    TEST_CHECK(!dbus::getAdapterPropertyValue(AdapterState{}, "Bogus").has_value());
    TEST_CHECK(!dbus::getDevicePropertyValue(DeviceState{}, "Bogus").has_value());
    TEST_CHECK(!dbus::getDevicePropertyValue(DeviceState{}, "TxPower").has_value());
    {
      DeviceState modaliasDev{};
      modaliasDev.vendorId = 0x046DU;
      modaliasDev.vendorIdSource = 2U;
      modaliasDev.productId = 0xB023U;
      modaliasDev.productVersion = 0x0102U;
      const auto mUsb = dbus::getDevicePropertyValue(modaliasDev, "Modalias");
      TEST_CHECK(mUsb.has_value() && mUsb->strVal == "bluetooth:v046DpB023d0102");
      modaliasDev.vendorIdSource = 1U;
      const auto mBt = dbus::getDevicePropertyValue(modaliasDev, "Modalias");
      TEST_CHECK(mBt.has_value() && mBt->strVal == "bluetooth:v046DpB023d0102");
      modaliasDev.modalias = "custom:modalias";
      const auto mCust = dbus::getDevicePropertyValue(modaliasDev, "Modalias");
      TEST_CHECK(mCust.has_value() && mCust->strVal == "custom:modalias");
    }

    // Direct handleMessage coverage for Peer (Ping, GetMachineId, Unknown), non-method-call, unknown interface
    {
      const UniqueDbusMessage sig(::dbus_message_new_signal("/org/bluez", "org.test", "Sig"));
      TEST_CHECK(auxSvc.handleMessage(sig.get()) == DBUS_HANDLER_RESULT_NOT_YET_HANDLED);
      for (const char* pm : {"Ping", "GetMachineId", "Unknown"}) {
        const UniqueDbusMessage pMsg(
            ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPeerInterface, pm)
        );
        ::dbus_message_set_serial(pMsg.get(), 1U);
        TEST_CHECK(auxSvc.handleMessage(pMsg.get()) == DBUS_HANDLER_RESULT_HANDLED);
      }
      // Exercise DbusService::currentTimeMs() default clock path
      const UniqueDbusMessage sMsg(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Set")
      );
      ::dbus_message_set_serial(sMsg.get(), 2U);
      const char* aif2 = dbus::kAdapterInterface;
      const char* pr2 = "Address"; // read-only: reaches currentTimeMs() without emitting on srvConn
      DBusMessageIter sit{};
      ::dbus_message_iter_init_append(sMsg.get(), &sit);
      ::dbus_message_iter_append_basic(&sit, DBUS_TYPE_STRING, &aif2);
      ::dbus_message_iter_append_basic(&sit, DBUS_TYPE_STRING, &pr2);
      TEST_CHECK(dbus::appendVariantString(&sit, "B0:60:88:AE:1B:C1"));
      TEST_CHECK(auxSvc.handleMessage(sMsg.get()) == DBUS_HANDLER_RESULT_HANDLED);
    }

    // Exercise codec error decoders on live dict messages
    {
      const UniqueDbusMessage invFilter(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "SetDiscoveryFilter")
      );
      DBusMessageIter it2{};
      DBusMessageIter dict2{};
      ::dbus_message_iter_init_append(invFilter.get(), &it2);
      TEST_CHECK(::dbus_message_iter_open_container(&it2, DBUS_TYPE_ARRAY, "{sv}", &dict2) != 0);
      appendDictKv(&dict2, "UUIDs", PropertyValue::fromStringArray({"invalid-uuid"}));
      TEST_CHECK(::dbus_message_iter_close_container(&it2, &dict2) != 0);
      TEST_CHECK(callMaybeError(cliConn, invFilter.get()) == nullptr);

      const UniqueDbusMessage unkFilter(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "SetDiscoveryFilter")
      );
      DBusMessageIter it3{};
      DBusMessageIter dict3{};
      ::dbus_message_iter_init_append(unkFilter.get(), &it3);
      TEST_CHECK(::dbus_message_iter_open_container(&it3, DBUS_TYPE_ARRAY, "{sv}", &dict3) != 0);
      appendDictKv(&dict3, "UnknownField", PropertyValue::fromBool(true));
      TEST_CHECK(::dbus_message_iter_close_container(&it3, &dict3) != 0);
      TEST_CHECK(callMaybeError(cliConn, unkFilter.get()) == nullptr);

      const UniqueDbusMessage badCd(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "ConnectDevice")
      );
      DBusMessageIter it4{};
      DBusMessageIter dict4{};
      ::dbus_message_iter_init_append(badCd.get(), &it4);
      TEST_CHECK(::dbus_message_iter_open_container(&it4, DBUS_TYPE_ARRAY, "{sv}", &dict4) != 0);
      appendDictKv(&dict4, "AddressType", PropertyValue::fromString("bogus"));
      TEST_CHECK(::dbus_message_iter_close_container(&it4, &dict4) != 0);
      TEST_CHECK(callMaybeError(cliConn, badCd.get()) == nullptr);

      const UniqueDbusMessage noAddrCd(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "ConnectDevice")
      );
      DBusMessageIter it5{};
      DBusMessageIter dict5{};
      ::dbus_message_iter_init_append(noAddrCd.get(), &it5);
      TEST_CHECK(::dbus_message_iter_open_container(&it5, DBUS_TYPE_ARRAY, "{sv}", &dict5) != 0);
      appendDictKv(&dict5, "AddressType", PropertyValue::fromString("public"));
      TEST_CHECK(::dbus_message_iter_close_container(&it5, &dict5) != 0);
      TEST_CHECK(callMaybeError(cliConn, noAddrCd.get()) == nullptr);

      // ConnectDevice zero address (manager rejects -> sendErrorReply on ConnectDevice)
      const UniqueDbusMessage zeroCd(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kAdapterInterface, "ConnectDevice")
      );
      DBusMessageIter it6{};
      DBusMessageIter dict6{};
      ::dbus_message_iter_init_append(zeroCd.get(), &it6);
      TEST_CHECK(::dbus_message_iter_open_container(&it6, DBUS_TYPE_ARRAY, "{sv}", &dict6) != 0);
      appendDictKv(&dict6, "Address", PropertyValue::fromString("00:00:00:00:00:00"));
      TEST_CHECK(::dbus_message_iter_close_container(&it6, &dict6) != 0);
      TEST_CHECK(callMaybeError(cliConn, zeroCd.get()) == nullptr);

      // Unknown interfaces & bad args for GetAll, Get, Set, RegisterProfile
      const char* unkIface = "org.bluez.Unknown";
      const char* someProp = "Name";
      const UniqueDbusMessage badGa(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "GetAll")
      );
      TEST_CHECK(::dbus_message_append_args(badGa.get(), DBUS_TYPE_STRING, &unkIface, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(callMaybeError(cliConn, badGa.get()) == nullptr);

      const UniqueDbusMessage emptyGa(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "GetAll")
      );
      TEST_CHECK(callMaybeError(cliConn, emptyGa.get()) == nullptr);

      const UniqueDbusMessage badGetIf(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Get")
      );
      TEST_CHECK(
          ::dbus_message_append_args(
              badGetIf.get(), DBUS_TYPE_STRING, &unkIface, DBUS_TYPE_STRING, &someProp, DBUS_TYPE_INVALID
          )
          != 0
      );
      TEST_CHECK(callMaybeError(cliConn, badGetIf.get()) == nullptr);

      const UniqueDbusMessage badSetArg(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", dbus::kPropertiesInterface, "Set")
      );
      const dbus_uint32_t badPropNum = 7U;
      TEST_CHECK(
          ::dbus_message_append_args(
              badSetArg.get(), DBUS_TYPE_STRING, &unkIface, DBUS_TYPE_UINT32, &badPropNum, DBUS_TYPE_INVALID
          )
          != 0
      );
      TEST_CHECK(callMaybeError(cliConn, badSetArg.get()) == nullptr);

      const UniqueDbusMessage badRegProfUuid(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kProfileManagerInterface, "RegisterProfile")
      );
      const char* rpPath = "/org/test/ProfBad";
      TEST_CHECK(
          ::dbus_message_append_args(
              badRegProfUuid.get(), DBUS_TYPE_OBJECT_PATH, &rpPath, DBUS_TYPE_UINT32, &badPropNum, DBUS_TYPE_INVALID
          )
          != 0
      );
      TEST_CHECK(callMaybeError(cliConn, badRegProfUuid.get()) == nullptr);

      const UniqueDbusMessage badRegProfVal(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kProfileManagerInterface, "RegisterProfile")
      );
      const char* rpBadUuid = "bad-uuid";
      DBusMessageIter it7{};
      DBusMessageIter dict7{};
      ::dbus_message_iter_init_append(badRegProfVal.get(), &it7);
      ::dbus_message_iter_append_basic(&it7, DBUS_TYPE_OBJECT_PATH, &rpPath);
      ::dbus_message_iter_append_basic(&it7, DBUS_TYPE_STRING, &rpBadUuid);
      TEST_CHECK(::dbus_message_iter_open_container(&it7, DBUS_TYPE_ARRAY, "{sv}", &dict7) != 0);
      TEST_CHECK(::dbus_message_iter_close_container(&it7, &dict7) != 0);
      TEST_CHECK(callMaybeError(cliConn, badRegProfVal.get()) == nullptr);

      // RegisterProfile with missing options dictionary covers decodeProfileRegistration error propagation
      const UniqueDbusMessage badRegProfNoDict(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kProfileManagerInterface, "RegisterProfile")
      );
      const char* rpGoodUuid = "0000110b-0000-1000-8000-00805f9b34fb";
      TEST_CHECK(
          ::dbus_message_append_args(
              badRegProfNoDict.get(), DBUS_TYPE_OBJECT_PATH, &rpPath, DBUS_TYPE_STRING, &rpGoodUuid, DBUS_TYPE_INVALID
          )
          != 0
      );
      TEST_CHECK(callMaybeError(cliConn, badRegProfNoDict.get()) == nullptr);

      // Properties.Get(dev, TxPower) when unset returns DoesNotExist error
      const UniqueDbusMessage getTxMissing(
          ::dbus_message_new_method_call(
              "org.bluez", "/org/bluez/hci0/dev_11_22_33_44_55_66", DBUS_INTERFACE_PROPERTIES, "Get"
          )
      );
      const char* devIfaceStr = dbus::kDeviceInterface;
      const char* txPropStr = "TxPower";
      TEST_CHECK(
          ::dbus_message_append_args(
              getTxMissing.get(), DBUS_TYPE_STRING, &devIfaceStr, DBUS_TYPE_STRING, &txPropStr, DBUS_TYPE_INVALID
          )
          != 0
      );
      TEST_CHECK(callMaybeError(cliConn, getTxMissing.get()) == nullptr);

      // Cover readVariantPropertyValue default (DBUS_TYPE_DOUBLE) + non-string array element type
      const UniqueDbusMessage exoticMsg(::dbus_message_new_method_call("org.bluez", "/", "org.test", "Exotic"));
      DBusMessageIter exIt{};
      DBusMessageIter varD{};
      DBusMessageIter varArr{};
      DBusMessageIter subInt{};
      ::dbus_message_iter_init_append(exoticMsg.get(), &exIt);
      const double dbl = 3.14;
      TEST_CHECK(::dbus_message_iter_open_container(&exIt, DBUS_TYPE_VARIANT, DBUS_TYPE_DOUBLE_AS_STRING, &varD) != 0);
      TEST_CHECK(::dbus_message_iter_append_basic(&varD, DBUS_TYPE_DOUBLE, &dbl) != 0);
      TEST_CHECK(::dbus_message_iter_close_container(&exIt, &varD) != 0);
      TEST_CHECK(::dbus_message_iter_open_container(&exIt, DBUS_TYPE_VARIANT, "au", &varArr) != 0);
      TEST_CHECK(
          ::dbus_message_iter_open_container(&varArr, DBUS_TYPE_ARRAY, DBUS_TYPE_UINT32_AS_STRING, &subInt) != 0
      );
      TEST_CHECK(::dbus_message_iter_close_container(&varArr, &subInt) != 0);
      TEST_CHECK(::dbus_message_iter_close_container(&exIt, &varArr) != 0);
      DBusMessageIter exRd{};
      TEST_CHECK(::dbus_message_iter_init(exoticMsg.get(), &exRd) != 0);
      TEST_CHECK(!dbus::readVariantPropertyValue(&exRd).has_value());
      ::dbus_message_iter_next(&exRd);
      TEST_CHECK(!dbus::readVariantPropertyValue(&exRd).has_value());
    }

    // Live NameOwnerChanged cleanup when an ephemeral client registers an agent + starts discovery then disconnects
    {
      const UniquePrivateDbusConn ephConn(::dbus_connection_open_private(dbusAddr.c_str(), nullptr));
      TEST_CHECK(ephConn != nullptr);
      UniqueDbusError bErr;
      TEST_CHECK(::dbus_bus_register(ephConn.get(), &bErr.err) != 0);
      const char* ephAgent = "/org/eph/Agent";
      const char* ephCap = "NoInputNoOutput";
      const UniqueDbusMessage regE(
          ::dbus_message_new_method_call("org.bluez", "/org/bluez", dbus::kAgentManagerInterface, "RegisterAgent")
      );
      TEST_CHECK(
          ::dbus_message_append_args(
              regE.get(), DBUS_TYPE_OBJECT_PATH, &ephAgent, DBUS_TYPE_STRING, &ephCap, DBUS_TYPE_INVALID
          )
          != 0
      );
      TEST_CHECK(::dbus_message_get_type(callSync(ephConn.get(), regE.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      const std::string ephBusName = ::dbus_bus_get_unique_name(ephConn.get());
      TEST_CHECK(agents.selectAgent(ephBusName)->objectPath == ephAgent);
      // ephConn destructor calls dbus_connection_close -> triggers NameOwnerChanged on daemon -> srvThread cleans up
    }
    for (int i = 0; i < 10 && agents.listAgents().size() > 1U; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    TEST_CHECK(agents.listAgents().size() == 1U);

    const UniquePrivateDbusConn secondConn(::dbus_connection_open_private(dbusAddr.c_str(), nullptr));
    TEST_CHECK(secondConn != nullptr);
    UniqueDbusError bErr;
    TEST_CHECK(::dbus_bus_register(secondConn.get(), &bErr.err) != 0);
    std::ignore = ::dbus_bus_request_name(secondConn.get(), "org.bluez.Ephemeral", 0, &bErr.err);
    TEST_CHECK(auxSvc.attach(secondConn.get(), "org.bluez").error().code == BluezError::AlreadyExists);
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::AdapterAdded, .adapter = AdapterState{}});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::AdapterRemoved});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::AdapterPropertiesChanged, .adapter = AdapterState{}});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::DeviceAdded, .device = DeviceState{}});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::DeviceRemoved});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::DevicePropertiesChanged, .device = DeviceState{}});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::BatteryAdded, .device = DeviceState{}});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::BatteryPropertiesChanged});
    auxSvc.notify(ManagerEvent{.kind = ManagerEventKind::BatteryRemoved});
  }

  void testAgentClientAndAuth(
      DbusAgentClient& agentClient, DBusConnection* cliConn, DBusConnection* srvConn, const std::string& dbusAddr,
      AgentHandlerState& agentSt
  ) {
    // Null D-Bus connection guard paths on DbusAgentClient.
    {
      DbusAgentClient nullClient(nullptr);
      const AgentRegistration dummyReg{.ownerBusName = ":1.0", .objectPath = "/org/test/Null"};
      bool gotFail = false;
      nullClient.request(
          dummyReg, PairingRequest{.kind = PairingKind::Confirmation, .devicePath = "/org/bluez/hci0/dev_1"},
          [&](const PairingReply& rep) { gotFail = !rep.accepted; }
      );
      TEST_CHECK(gotFail);
      nullClient.cancel(dummyReg);
      nullClient.release(dummyReg);
    }

    const char* cliBusName = ::dbus_bus_get_unique_name(cliConn);
    TEST_CHECK(cliBusName != nullptr);
    const AgentRegistration reg{
        .ownerBusName = cliBusName,
        .objectPath = "/org/noctalia/BluetoothAgent",
        .capability = AgentCapability::KeyboardDisplay,
    };

    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::PinCode, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = true, .pinCode = "0000"}
    );
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{
            .kind = PairingKind::DisplayPinCode,
            .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66",
            .pinCode = "9999",
        },
        PairingReply{.accepted = true}
    );
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::Passkey, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = true, .passkey = 654321U}
    );
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{
            .kind = PairingKind::DisplayPasskey,
            .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66",
            .passkey = 123456U,
            .entered = 2U,
        },
        PairingReply{.accepted = true}
    );
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::Authorization, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = true}
    );
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{
            .kind = PairingKind::AuthorizeService,
            .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66",
            .serviceUuid = "0000111e-0000-1000-8000-00805f9b34fb",
        },
        PairingReply{.accepted = true}
    );

    agentSt.rejectWith = "org.bluez.Error.Canceled";
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::Confirmation, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationCanceled}
    );
    agentSt.rejectWith = "org.bluez.Error.Rejected";
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::Confirmation, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationRejected}
    );
    agentSt.rejectWith = "org.freedesktop.DBus.Error.Failed";
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::Confirmation, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed}
    );
    agentSt.rejectWith = nullptr;
    agentSt.sendBadPinReply = true;
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::PinCode, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationRejected}
    );
    agentSt.sendBadPasskeyReply = true;
    runAgentRoundtrip(
        agentClient, cliConn, reg,
        PairingRequest{.kind = PairingKind::Passkey, .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66"},
        PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationRejected}
    );

    agentClient.cancel(reg);
    agentClient.release(reg);
    const auto pumpEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while ((agentSt.cancelCalls == 0 || agentSt.releaseCalls == 0) && std::chrono::steady_clock::now() < pumpEnd) {
      ::dbus_connection_read_write_dispatch(cliConn, 10);
    }
    TEST_CHECK(agentSt.cancelCalls >= 1 && agentSt.releaseCalls >= 1);

    DbusAgentClient nullClient(nullptr);
    bool nullCb = false;
    nullClient.request(reg, PairingRequest{}, [&](const PairingReply& r) {
      TEST_CHECK(!r.accepted);
      nullCb = true;
    });
    TEST_CHECK(nullCb);
    nullClient.cancel(reg);
    nullClient.release(reg);

    // DbusAuthPolicy Root, Wheel, and Polkit mock verification using a single-threaded authConn
    UniqueDbusError aErr;
    const UniquePrivateDbusConn authConn(::dbus_connection_open_private(dbusAddr.c_str(), &aErr.err));
    TEST_CHECK(authConn != nullptr && ::dbus_bus_register(authConn.get(), &aErr.err) != 0);
    DbusAuthPolicy rootAuth(authConn.get(), AuthMode::Root);
    DbusAuthPolicy wheelAuth(authConn.get(), AuthMode::Wheel);
    DbusAuthPolicy polkitAuth(authConn.get(), AuthMode::Polkit);
    if (::geteuid() == 0U) {
      TEST_CHECK(rootAuth.authorize(cliBusName, kActionAdapterControl).has_value());
      TEST_CHECK(wheelAuth.authorize(cliBusName, kActionAdapterControl).has_value());
      TEST_CHECK(polkitAuth.authorize(cliBusName, kActionAdapterControl).has_value());
    } else {
      TEST_CHECK(!rootAuth.authorize(cliBusName, kActionAdapterControl).has_value());
      std::ignore = wheelAuth.authorize(cliBusName, kActionAdapterControl);
      TEST_CHECK(!polkitAuth.authorize(cliBusName, kActionAdapterControl).has_value());
    }
    TEST_CHECK(!rootAuth.authorize(":99.9999", kActionAdapterControl).has_value());
    (void)srvConn;

    UniqueDbusError pkErr;
    const UniquePrivateDbusConn pkConn(::dbus_connection_open_private(dbusAddr.c_str(), &pkErr.err));
    TEST_CHECK(pkConn != nullptr && ::dbus_bus_register(pkConn.get(), &pkErr.err) != 0);
    TEST_CHECK(
        ::dbus_bus_request_name(pkConn.get(), "org.freedesktop.PolicyKit1", DBUS_NAME_FLAG_REPLACE_EXISTING, &pkErr.err)
        == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER
    );
    static std::atomic<bool> pkAllow{true};
    static const DBusObjectPathVTable pkVTable{
        .unregister_function = nullptr,
        .message_function = [](DBusConnection* c, DBusMessage* m, void* ud) -> DBusHandlerResult {
          if (::dbus_message_is_method_call(m, "org.freedesktop.PolicyKit1.Authority", "CheckAuthorization") != 0) {
            const dbus_bool_t allow =
                static_cast<std::atomic<bool>*>(ud)->load(std::memory_order_relaxed) ? TRUE : FALSE;
            const UniqueDbusMessage rep(::dbus_message_new_method_return(m));
            DBusMessageIter it{};
            ::dbus_message_iter_init_append(rep.get(), &it);
            DBusMessageIter st{};
            TEST_CHECK(::dbus_message_iter_open_container(&it, DBUS_TYPE_STRUCT, nullptr, &st) != 0);
            const dbus_bool_t isChallenge = FALSE;
            TEST_CHECK(::dbus_message_iter_append_basic(&st, DBUS_TYPE_BOOLEAN, &allow) != 0);
            TEST_CHECK(::dbus_message_iter_append_basic(&st, DBUS_TYPE_BOOLEAN, &isChallenge) != 0);
            DBusMessageIter det{};
            TEST_CHECK(::dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{ss}", &det) != 0);
            TEST_CHECK(::dbus_message_iter_close_container(&st, &det) != 0);
            TEST_CHECK(::dbus_message_iter_close_container(&it, &st) != 0);
            (void)::dbus_connection_send(c, rep.get(), nullptr);
            ::dbus_connection_flush(c);
            return DBUS_HANDLER_RESULT_HANDLED;
          }
          return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        },
        .dbus_internal_pad1 = nullptr,
        .dbus_internal_pad2 = nullptr,
        .dbus_internal_pad3 = nullptr,
        .dbus_internal_pad4 = nullptr,
    };
    TEST_CHECK(
        ::dbus_connection_register_object_path(
            pkConn.get(), "/org/freedesktop/PolicyKit1/Authority", &pkVTable, &pkAllow
        )
        != 0
    );
    std::atomic<bool> stopPk{false};
    std::thread pkThread([&] { pumpConnectionLoop(pkConn.get(), stopPk); });
    pkAllow.store(true, std::memory_order_relaxed);
    TEST_CHECK(polkitAuth.authorize(cliBusName, kActionAdapterControl).has_value());
    pkAllow.store(false, std::memory_order_relaxed);
    if (::geteuid() == 0U) {
      TEST_CHECK(polkitAuth.authorize(cliBusName, kActionAdapterControl).has_value());
    } else {
      TEST_CHECK(!polkitAuth.authorize(cliBusName, kActionAdapterControl).has_value());
    }
    stopPk.store(true, std::memory_order_relaxed);
    pkThread.join();
  }

  void testAudio1DbusContract(
      DBusConnection* cliConn, BluetoothManager& mgr, test::MockAdapterBackend& backend, test::MockAuthPolicy& auth
  ) {
    const auto devAddr = *BdAddr::parse("AA:BB:CC:DD:EE:11");
    const std::string devPath = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_11";
    backend.m_sdpUuids = {
        "0000110b-0000-1000-8000-00805f9b34fb",
        "0000111e-0000-1000-8000-00805f9b34fb",
    };
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = devAddr}}});
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0300U,
            .address = devAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );

    // 1. Introspect includes org.vaultbsd.bsdbluezd.Audio1
    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kIntrospectableInterface, "Introspect")
      );
      const UniqueDbusMessage rep(callSync(cliConn, req.get()));
      TEST_CHECK(rep != nullptr && ::dbus_message_get_type(rep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      const char* xml = nullptr;
      UniqueDbusError err;
      TEST_CHECK(::dbus_message_get_args(rep.get(), &err.err, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(xml != nullptr && std::string_view(xml).contains(dbus::kAudioInterface));
      TEST_CHECK(std::string_view(xml).contains("SetProfile"));
      TEST_CHECK(std::string_view(xml).contains("SetCodec"));
    }

    // 2. GetManagedObjects includes Audio1 for this device
    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", "/", dbus::kObjectManagerInterface, "GetManagedObjects")
      );
      const UniqueDbusMessage rep(callSync(cliConn, req.get()));
      TEST_CHECK(rep != nullptr && ::dbus_message_get_type(rep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      DBusMessageIter root{};
      TEST_CHECK(::dbus_message_iter_init(rep.get(), &root) != 0);
      bool sawAudioIface = false;
      DBusMessageIter objArr{};
      ::dbus_message_iter_recurse(&root, &objArr);
      while (::dbus_message_iter_get_arg_type(&objArr) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter objEntry{};
        ::dbus_message_iter_recurse(&objArr, &objEntry);
        const char* p = nullptr;
        ::dbus_message_iter_get_basic(&objEntry, &p);
        ::dbus_message_iter_next(&objEntry);
        if (p != nullptr && devPath == p) {
          DBusMessageIter ifArr{};
          ::dbus_message_iter_recurse(&objEntry, &ifArr);
          while (::dbus_message_iter_get_arg_type(&ifArr) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter ifEntry{};
            ::dbus_message_iter_recurse(&ifArr, &ifEntry);
            const char* ifName = nullptr;
            ::dbus_message_iter_get_basic(&ifEntry, &ifName);
            if (ifName != nullptr && std::string_view(ifName) == dbus::kAudioInterface) {
              sawAudioIface = true;
            }
            ::dbus_message_iter_next(&ifArr);
          }
        }
        ::dbus_message_iter_next(&objArr);
      }
      TEST_CHECK(sawAudioIface);
    }

    // 3. Properties.GetAll & Properties.Get on Audio1
    auto getProp = [&](const char* propName) -> PropertyValue {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kPropertiesInterface, "Get")
      );
      const char* iface = dbus::kAudioInterface;
      TEST_CHECK(
          ::dbus_message_append_args(
              req.get(), DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &propName, DBUS_TYPE_INVALID
          )
          != 0
      );
      const UniqueDbusMessage rep(callSync(cliConn, req.get()));
      TEST_CHECK(rep != nullptr && ::dbus_message_get_type(rep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
      DBusMessageIter it{};
      TEST_CHECK(::dbus_message_iter_init(rep.get(), &it) != 0);
      const auto val = dbus::readVariantPropertyValue(&it);
      TEST_CHECK(val.has_value());
      return *val;
    };

    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kPropertiesInterface, "GetAll")
      );
      const char* iface = dbus::kAudioInterface;
      TEST_CHECK(::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID) != 0);
      const UniqueDbusMessage rep(callSync(cliConn, req.get()));
      TEST_CHECK(rep != nullptr && ::dbus_message_get_type(rep.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }

    TEST_CHECK(getProp("ActiveProfile").strVal == "a2dp_sink");
    TEST_CHECK(getProp("AvailableProfiles").strArrayVal == (std::vector<std::string>{"a2dp_sink", "hfp_hf", "off"}));
    TEST_CHECK(getProp("AvailableCodecs").strArrayVal == (std::vector<std::string>{"aac", "sbc"}));
    TEST_CHECK(getProp("ActiveCodec").strVal == "aac");
    TEST_CHECK(getProp("AudioQuality").strVal == "high");
    TEST_CHECK(getProp("DspDevice").strVal == "/dev/dsp.bta2dp");
    TEST_CHECK(getProp("SampleRate").u32Val == 48000U);
    TEST_CHECK(getProp("Channels").u8Val == 2U);

    // 4. Polkit rejection check on SetProfile / SetCodec
    auth.setAllow(false);
    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetProfile")
      );
      const char* prof = "hfp_hf";
      TEST_CHECK(::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &prof, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(callMaybeError(cliConn, req.get()) == nullptr);
    }
    auth.setAllow(true);

    // 5. SetProfile("hfp_hf") + SetCodec("cvsd", "low") + SetProfile("a2dp_sink") + SetCodec("sbc", "medium")
    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetProfile")
      );
      const char* prof = "hfp_hf";
      TEST_CHECK(::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &prof, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, req.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }
    TEST_CHECK(getProp("ActiveProfile").strVal == "hfp_hf");
    TEST_CHECK(getProp("ActiveCodec").strVal == "msbc");
    TEST_CHECK(getProp("DspDevice").strVal == "/dev/dsp.bthfp");
    TEST_CHECK(getProp("SampleRate").u32Val == 16000U);
    TEST_CHECK(getProp("Channels").u8Val == 1U);

    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetCodec")
      );
      const char* codec = "cvsd";
      const char* qual = "low";
      TEST_CHECK(
          ::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &codec, DBUS_TYPE_STRING, &qual, DBUS_TYPE_INVALID)
          != 0
      );
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, req.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }
    TEST_CHECK(getProp("ActiveCodec").strVal == "cvsd");
    TEST_CHECK(getProp("AudioQuality").strVal == "low");
    TEST_CHECK(getProp("SampleRate").u32Val == 8000U);

    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetProfile")
      );
      const char* prof = "a2dp_sink";
      TEST_CHECK(::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &prof, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, req.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }
    {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetCodec")
      );
      const char* codec = "sbc";
      const char* qual = "medium";
      TEST_CHECK(
          ::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &codec, DBUS_TYPE_STRING, &qual, DBUS_TYPE_INVALID)
          != 0
      );
      TEST_CHECK(::dbus_message_get_type(callSync(cliConn, req.get()).get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    }
    TEST_CHECK(getProp("ActiveProfile").strVal == "a2dp_sink");
    TEST_CHECK(getProp("ActiveCodec").strVal == "sbc");
    TEST_CHECK(getProp("AudioQuality").strVal == "medium");
    TEST_CHECK(getProp("DspDevice").strVal == "/dev/dsp.bta2dp");
    TEST_CHECK(getProp("SampleRate").u32Val == 48000U);
    TEST_CHECK(getProp("Channels").u8Val == 2U);

    // Error paths: missing device, read-only Properties.Set, invalid args & unknown method on Audio1
    {
      const UniqueDbusMessage missingSetProf(
          ::dbus_message_new_method_call("org.bluez", "/missing", dbus::kAudioInterface, "SetProfile")
      );
      TEST_CHECK(callMaybeError(cliConn, missingSetProf.get()) == nullptr);

      const UniqueDbusMessage badProfArgs(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetProfile")
      );
      TEST_CHECK(callMaybeError(cliConn, badProfArgs.get()) == nullptr);

      const UniqueDbusMessage audioSet(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kPropertiesInterface, "Set")
      );
      const char* aIface = dbus::kAudioInterface;
      const char* aProp = "ActiveProfile";
      DBusMessageIter aIt{};
      ::dbus_message_iter_init_append(audioSet.get(), &aIt);
      ::dbus_message_iter_append_basic(&aIt, DBUS_TYPE_STRING, &aIface);
      ::dbus_message_iter_append_basic(&aIt, DBUS_TYPE_STRING, &aProp);
      TEST_CHECK(dbus::appendVariantString(&aIt, "off"));
      TEST_CHECK(callMaybeError(cliConn, audioSet.get()) == nullptr);

      const UniqueDbusMessage badArgs(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "SetCodec")
      );
      const char* codec = "sbc";
      TEST_CHECK(::dbus_message_append_args(badArgs.get(), DBUS_TYPE_STRING, &codec, DBUS_TYPE_INVALID) != 0);
      TEST_CHECK(callMaybeError(cliConn, badArgs.get()) == nullptr);

      const UniqueDbusMessage badMethod(
          ::dbus_message_new_method_call("org.bluez", devPath.c_str(), dbus::kAudioInterface, "Bogus")
      );
      TEST_CHECK(callMaybeError(cliConn, badMethod.get()) == nullptr);
    }

    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0300U, .reason = 0x16U});
    TEST_CHECK(mgr.removeDevice("/org/bluez/hci0", devPath).has_value());
    backend.m_sdpUuids.clear();
  }

} // namespace

int main() {
  using namespace bsdbluezd;

  TEST_CHECK(::dbus_threads_init_default() != 0);
  const auto daemon = startPrivateDbus();
  UniqueDbusError sErr;
  const UniquePrivateDbusConn srvConn(::dbus_connection_open_private(daemon.address.c_str(), &sErr.err));
  TEST_CHECK(srvConn != nullptr && ::dbus_bus_register(srvConn.get(), &sErr.err) != 0);

  test::MockAdapterBackend backend;
  MemoryDeviceStore store;
  const auto airpodsAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
  store.setLegacyKeys({HcsecdKeyEntry{.address = airpodsAddr, .name = "AirPods Pro 2", .hasKey = true, .key = {1}}});
  backend.m_adapters.push_back(
      AdapterInfo{
          .id = "hci0",
          .netgraphNode = "ubt0hci",
          .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
          .name = "flowx13",
          .powered = true,
      }
  );

  AgentRegistry agents;
  DbusAgentClient agentClient(srvConn.get());
  test::MockAuthPolicy auth;
  dbus::DbusService* svcPtr = nullptr;
  struct BridgeNotifier final : public IEventNotifier {
    dbus::DbusService* target = nullptr;
    void notify(const ManagerEvent& ev) override {
      if (target != nullptr) {
        target->notify(ev);
      }
    }
  } notifier;

  BluetoothManager mgr(backend, store, agents, agentClient, notifier);
  dbus::DbusService service(mgr, agents, auth);
  svcPtr = &service;
  notifier.target = svcPtr;
  service.setNowMsProvider(100U);
  TEST_CHECK(service.attach(srvConn.get(), "org.bluez").has_value());
  TEST_CHECK(mgr.initialize(100U).has_value());

  std::atomic<bool> stopLoop{false};
  std::thread srvThread([&] { pumpConnectionLoop(srvConn.get(), stopLoop); });

  UniqueDbusError cErr;
  const UniquePrivateDbusConn cliConn(::dbus_connection_open_private(daemon.address.c_str(), &cErr.err));
  TEST_CHECK(cliConn != nullptr && ::dbus_bus_register(cliConn.get(), &cErr.err) != 0);

  AgentHandlerState agentSt{};
  static const DBusObjectPathVTable agentVTable{
      .unregister_function = nullptr,
      .message_function = handleMockAgentMessage,
      .dbus_internal_pad1 = nullptr,
      .dbus_internal_pad2 = nullptr,
      .dbus_internal_pad3 = nullptr,
      .dbus_internal_pad4 = nullptr,
  };
  TEST_CHECK(
      ::dbus_connection_register_object_path(cliConn.get(), "/org/noctalia/BluetoothAgent", &agentVTable, &agentSt) != 0
  );

  testIntrospectPeerAndManagers(cliConn.get());
  testAdapterAndDeviceApis(cliConn.get(), mgr, auth, agentSt);
  testAgentClientAndAuth(agentClient, cliConn.get(), srvConn.get(), daemon.address, agentSt);
  testDirectCodecAndServiceEdgeCases(cliConn.get(), daemon.address, mgr, agents, auth);
  testAudio1DbusContract(cliConn.get(), mgr, backend, auth);

  stopLoop.store(true, std::memory_order_relaxed);
  srvThread.join();
  backend.m_adapters.clear();
  mgr.onAdapterHotplug(200U);
  service.detach();
  return 0;
}

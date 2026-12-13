/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/types.hpp"
#include "core/device_store.hpp"
#include "tests/test_check.hpp"

#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

int main() {
  using namespace bsdbluezd;
  namespace fs = std::filesystem;

  const fs::path tmpDir = fs::temp_directory_path() / ("bsdbluezd_store_" + std::to_string(::getpid()));
  fs::remove_all(tmpDir);
  fs::create_directories(tmpDir);

  const fs::path stateDir = tmpDir / "state";
  const fs::path keysPath = tmpDir / "hcsecd.keys";
  const fs::path confPath = tmpDir / "hcsecd.conf";

  {
    std::ofstream kf(keysPath);
    kf << "bdaddr 6c:12:70:1e:f8:90 00112233445566778899aabbccddeeff\n";
    kf << "bdaddr 00:11:22:33:44:55 00112233445566778899aabbccddeeff\n";
  }
  {
    std::ofstream cf(confPath);
    cf << "device {\n"
          "  bdaddr 00:01:02:03:04:05;\n"
          "  name \"Dummy\";\n"
          "  key nokey;\n"
          "}\n"
          "device {\n"
          "  bdaddr 00:11:22:33:44:55;\n"
          "  name \"Dummy\";\n"
          "  key 0x00112233445566778899aabbccddeeff;\n"
          "}\n"
          "device {\n"
          "  bdaddr 6c:12:70:1e:f8:90;\n"
          "  name \"AirPods Pro 2\";\n"
          "}\n"
          "device {\n"
          "  bdaddr 11:22:33:44:55:66;\n"
          "  name \"Mouse\";\n"
          "  pin \"0000\";\n"
          "}\n";
  }

  FileDeviceStore store(stateDir.string(), keysPath.string(), confPath.string());
  TEST_CHECK(store.openStateRoot().has_value());
  TEST_CHECK(store.openStateRoot().has_value()); // idempotent when already open
  TEST_CHECK(store.rootDirFd() >= 0);

  const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
  const auto otherAddr = *BdAddr::parse("B0:60:88:AE:1B:C2");
  TEST_CHECK(store.loadAdapterAlias(otherAddr).has_value() && !store.loadAdapterAlias(otherAddr)->has_value());
  TEST_CHECK(store.loadDevices("/org/bluez/hci1", otherAddr)->empty());

  AdapterState ad{};
  ad.id = "hci0";
  ad.path = "/org/bluez/hci0";
  ad.address = adapterAddr;
  ad.name = "flowx13";
  ad.alias = "Vasyl FlowX13";
  TEST_CHECK(store.saveAdapter(ad).has_value());

  const auto loadedAlias = store.loadAdapterAlias(adapterAddr);
  TEST_CHECK(loadedAlias.has_value() && *loadedAlias == "Vasyl FlowX13");

  DeviceState dev{};
  dev.adapterPath = ad.path;
  dev.address = *BdAddr::parse("AA:BB:CC:DD:EE:FF");
  dev.path = deviceObjectPath(ad.path, dev.address);
  dev.addressType = AddressType::Random;
  dev.name = "WH-1000XM5";
  dev.alias = "Sony Headphones";
  dev.icon = "audio-headphones";
  dev.deviceClass = 0x240418U;
  dev.appearance = 0x03C2U;
  dev.paired = true;
  dev.bonded = true;
  dev.trusted = true;
  dev.blocked = false;
  dev.wakeAllowed = true;
  dev.uuids = {"0000111e-0000-1000-8000-00805f9b34fb"};
  dev.hasLinkKey = true;
  dev.linkKeyType = 4U;
  dev.linkKey = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  dev.transport = DeviceTransport::Dual;
  dev.vendorIdSource = 2U;
  dev.vendorId = 0x046DU;
  dev.productId = 0xB01EU;
  dev.productVersion = 0x0104U;
  dev.hidControlPsm = 0x0015U;
  dev.hidInterruptPsm = 0x0017U;
  dev.hidBootDevice = true;
  dev.hidReportMap = {0x05U, 0x01U, 0x09U, 0x02U, 0xC0U};
  dev.hasLtk = true;
  dev.ltk = {16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
  dev.ltkEdiv = 0x2468U;
  dev.ltkRand = 0x1122334455667788ULL;
  dev.ltkAuthenticated = true;
  dev.ltkKeySize = 16U;
  dev.hasIrk = true;
  dev.irk = {0xAA, 0xBB, 0xCC, 0xDD, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

  TEST_CHECK(store.saveDevice(adapterAddr, dev).has_value());

  // Also add ignored hidden file & invalid .dev files to test loadDevices & parseKeyHex resilience
  {
    std::ofstream bad(stateDir / adapterAddr.toString() / "corrupt.dev");
    bad << "address=not-a-bdaddr\n";
    std::ofstream badHex(stateDir / adapterAddr.toString() / "AA:BB:CC:DD:EE:11.dev");
    badHex << "\naddress=AA:BB:CC:DD:EE:11\nlink_key=ZZZZ0000000000000000000000000000\n";
    std::ofstream shortHex(stateDir / adapterAddr.toString() / "AA:BB:CC:DD:EE:12.dev");
    shortHex << "address=AA:BB:CC:DD:EE:12\nlink_key=AABB\n";
    std::ofstream badLine(stateDir / adapterAddr.toString() / "AA:BB:CC:DD:EE:13.dev");
    badLine << "not_kv_line\naddress=AA:BB:CC:DD:EE:13\n";
    std::ofstream bigDev(stateDir / adapterAddr.toString() / "AA:BB:CC:DD:EE:99.dev");
    bigDev << "address=AA:BB:CC:DD:EE:99\n" << std::string(70000U, 'x');
    fs::create_directories(stateDir / adapterAddr.toString() / "dirnode.dev");
    std::ofstream okNoName(stateDir / adapterAddr.toString() / "AA:BB:CC:DD:EE:22.dev");
    okNoName << "address=AA:BB:CC:DD:EE:22\nlink_key=AABBCCDDEEFF00112233445566778899\npaired=true\n";
    std::ofstream ign(stateDir / adapterAddr.toString() / ".hidden.dev");
    ign << "address=AA:BB:CC:DD:EE:00\n";
  }

  struct stat st{};
  const fs::path devFile = stateDir / adapterAddr.toString() / (dev.address.toString() + ".dev");
  TEST_CHECK(::stat(devFile.c_str(), &st) == 0);
  TEST_CHECK((st.st_mode & 0777U) == 0600U);

  const auto devs = store.loadDevices(ad.path, adapterAddr);
  TEST_CHECK(devs.has_value() && devs->size() == 5U);
  for (const auto& d : *devs) {
    if (d.address == dev.address) {
      TEST_CHECK(d.addressType == AddressType::Random);
      TEST_CHECK(d.alias == "Sony Headphones");
      TEST_CHECK(d.paired && d.bonded && d.trusted && d.wakeAllowed);
      TEST_CHECK(d.hasLinkKey && d.linkKey == dev.linkKey);
      TEST_CHECK(d.transport == DeviceTransport::Dual);
      TEST_CHECK(d.vendorIdSource == 2U && d.vendorId == 0x046DU && d.productId == 0xB01EU);
      TEST_CHECK(d.productVersion == 0x0104U && d.hidControlPsm == 0x0015U && d.hidInterruptPsm == 0x0017U);
      TEST_CHECK(d.hidBootDevice && d.hidReportMap == dev.hidReportMap);
      TEST_CHECK(d.hasLtk && d.ltk == dev.ltk && d.ltkEdiv == 0x2468U && d.ltkRand == 0x1122334455667788ULL);
      TEST_CHECK(d.ltkAuthenticated && d.ltkKeySize == 16U && d.hasIrk && d.irk == dev.irk);
    } else if (d.address == *BdAddr::parse("AA:BB:CC:DD:EE:22")) {
      TEST_CHECK(d.alias == "AA:BB:CC:DD:EE:22");
      TEST_CHECK(d.hasLinkKey);
    } else {
      TEST_CHECK(!d.hasLinkKey);
    }
  }

  const auto legacy = store.loadLegacyKeys();
  TEST_CHECK(legacy.size() == 2U);
  TEST_CHECK(legacy[0].name == "AirPods Pro 2" && legacy[0].hasKey);

  // Also test legacy key+PIN merge when both files specify the same device
  {
    std::ofstream cf2(confPath, std::ios::app);
    cf2 << "device {\n  bdaddr 6c:12:70:1e:f8:90;\n  pin \"1234\";\n}\n";
  }
  TEST_CHECK(store.loadLegacyKeys().front().hasPin);

  TEST_CHECK(store.removeDevice(adapterAddr, dev.address).has_value());
  TEST_CHECK(store.removeDevice(adapterAddr, *BdAddr::parse("AA:BB:CC:DD:EE:11")).has_value());
  TEST_CHECK(store.removeDevice(adapterAddr, *BdAddr::parse("AA:BB:CC:DD:EE:12")).has_value());
  TEST_CHECK(store.removeDevice(adapterAddr, *BdAddr::parse("AA:BB:CC:DD:EE:13")).has_value());
  TEST_CHECK(store.removeDevice(adapterAddr, *BdAddr::parse("AA:BB:CC:DD:EE:22")).has_value());
  TEST_CHECK(store.removeDevice(adapterAddr, dev.address).has_value()); // removing absent device is ok
  const auto afterRemove = store.loadDevices(ad.path, adapterAddr);
  TEST_CHECK(afterRemove.has_value() && afterRemove->empty());

  // Error paths when state dir subdir is blocked by a regular file
  const auto blockedAddr = *BdAddr::parse("01:02:03:04:05:06");
  {
    std::ofstream blocker(stateDir / blockedAddr.toString());
    blocker << "not a dir";
  }
  TEST_CHECK(!store.saveDevice(blockedAddr, dev).has_value());
  TEST_CHECK(!store.loadAdapterAlias(blockedAddr)->has_value());

  // Symlink & regular-file-as-state-dir protection check in openStateRoot
  const fs::path symState = tmpDir / "symstate";
  fs::create_symlink(stateDir, symState);
  FileDeviceStore badStore(symState.string(), "", "");
  TEST_CHECK(!badStore.openStateRoot().has_value());

  FileDeviceStore fileAsDirStore(keysPath.string(), "", "");
  TEST_CHECK(!fileAsDirStore.openStateRoot().has_value());

  FileDeviceStore uncreatableStore("/proc/1/bsdbluezd_uncreatable_dir", "/nonexistent/keys", "/nonexistent/conf");
  TEST_CHECK(!uncreatableStore.openStateRoot().has_value());
  TEST_CHECK(!uncreatableStore.saveAdapter(ad).has_value());
  TEST_CHECK(!uncreatableStore.loadAdapterAlias(adapterAddr).has_value());
  TEST_CHECK(!uncreatableStore.saveDevice(adapterAddr, dev).has_value());
  TEST_CHECK(!uncreatableStore.removeDevice(adapterAddr, dev.address).has_value());
  TEST_CHECK(!uncreatableStore.loadDevices(ad.path, adapterAddr).has_value());
  TEST_CHECK(uncreatableStore.loadLegacyKeys().empty());

  // Non-directory state root fails with ENOTDIR, permissive dir is tightened to 0700, missing files return nullopt/ok.
  const fs::path regularRoot = tmpDir / "not_a_dir";
  {
    std::ofstream rf(regularRoot);
    rf << "x";
  }
  FileDeviceStore fileAsRoot(regularRoot.string(), "", "");
  TEST_CHECK(!fileAsRoot.openStateRoot().has_value());

  const fs::path permDir = tmpDir / "perm_state";
  fs::create_directories(permDir);
  fs::permissions(permDir, fs::perms::owner_all | fs::perms::group_read | fs::perms::others_read);
  FileDeviceStore permStore(permDir.string(), "", "");
  TEST_CHECK(permStore.openStateRoot().has_value());
  TEST_CHECK(!permStore.loadAdapterAlias(adapterAddr)->has_value());
  TEST_CHECK(permStore.removeDevice(adapterAddr, dev.address).has_value());
  TEST_CHECK(permStore.loadDevices(ad.path, adapterAddr)->empty());
  const fs::path adirPath = permDir / "b0_60_88_ae_1b_c1";
  fs::create_directories(adirPath);
  TEST_CHECK(!permStore.loadAdapterAlias(adapterAddr)->has_value());
  {
    std::ofstream badConf(adirPath / "adapter.conf");
    badConf << "invalid_no_alias=1\n";
  }
  TEST_CHECK(!permStore.loadAdapterAlias(adapterAddr)->has_value());

  // MemoryDeviceStore roundtrip & missing queries
  MemoryDeviceStore memStore;
  TEST_CHECK(!memStore.loadAdapterAlias(adapterAddr)->has_value());
  TEST_CHECK(memStore.loadDevices(ad.path, adapterAddr)->empty());
  TEST_CHECK(memStore.loadLegacyKeys().empty());
  TEST_CHECK(memStore.saveAdapter(ad).has_value());
  TEST_CHECK(*memStore.loadAdapterAlias(adapterAddr) == "Vasyl FlowX13");
  TEST_CHECK(memStore.saveDevice(adapterAddr, dev).has_value());
  TEST_CHECK(memStore.loadDevices(ad.path, adapterAddr)->size() == 1U);
  TEST_CHECK(memStore.removeDevice(adapterAddr, dev.address).has_value());
  TEST_CHECK(memStore.loadDevices(ad.path, adapterAddr)->empty());

  // Per-device audio_profile / a2dp_codec / hfp_codec / audio_quality persistence roundtrip
  DeviceState audioDev{};
  audioDev.adapterPath = ad.path;
  audioDev.address = *BdAddr::parse("11:22:33:44:55:66");
  audioDev.path = deviceObjectPath(ad.path, audioDev.address);
  audioDev.name = "WH-1000XM5";
  audioDev.alias = "WH-1000XM5";
  audioDev.paired = true;
  audioDev.bonded = true;
  audioDev.uuids = {
      "0000110b-0000-1000-8000-00805f9b34fb",
      "0000111e-0000-1000-8000-00805f9b34fb",
  };
  audioDev.audio.activeProfile = AudioProfile::HfpHf;
  audioDev.audio.hasProfileOverride = true;
  audioDev.audio.preferredA2dpCodec = AudioCodec::Sbc;
  audioDev.audio.preferredHfpCodec = AudioCodec::Cvsd;
  audioDev.audio.quality = AudioQuality::Medium;
  TEST_CHECK(store.saveDevice(adapterAddr, audioDev).has_value());
  {
    FileDeviceStore reloadStore(stateDir.string(), "", "");
    const auto reloaded = reloadStore.loadDevices(ad.path, adapterAddr);
    TEST_CHECK(reloaded.has_value());
    bool foundAudio = false;
    for (const auto& d : *reloaded) {
      if (d.address == audioDev.address) {
        foundAudio = true;
        TEST_CHECK(d.audio.present());
        TEST_CHECK(d.audio.availableProfiles == (std::vector<std::string>{"a2dp_sink", "hfp_hf", "off"}));
        TEST_CHECK(d.audio.activeProfile == AudioProfile::HfpHf);
        TEST_CHECK(d.audio.hasProfileOverride);
        TEST_CHECK(d.audio.preferredA2dpCodec == AudioCodec::Sbc);
        TEST_CHECK(d.audio.preferredHfpCodec == AudioCodec::Cvsd);
        TEST_CHECK(d.audio.quality == AudioQuality::Medium);
        TEST_CHECK(d.audio.dspDevice.empty());
        TEST_CHECK(d.audio.sampleRate == 0U);
        TEST_CHECK(d.audio.channels == 0U);
      }
    }
    TEST_CHECK(foundAudio);
  }

  // Default audio profile when audio_profile is not explicitly persisted: A2DP Sink if 0x110B present.
  DeviceState defaultAudioDev{};
  defaultAudioDev.adapterPath = ad.path;
  defaultAudioDev.address = *BdAddr::parse("AA:BB:CC:11:22:33");
  defaultAudioDev.path = deviceObjectPath(ad.path, defaultAudioDev.address);
  defaultAudioDev.name = "DefaultHeadphones";
  defaultAudioDev.uuids = {
      "0000110b-0000-1000-8000-00805f9b34fb",
      "0000111e-0000-1000-8000-00805f9b34fb",
  };
  TEST_CHECK(store.saveDevice(adapterAddr, defaultAudioDev).has_value());
  {
    FileDeviceStore reloadStore(stateDir.string(), "", "");
    const auto reloaded = reloadStore.loadDevices(ad.path, adapterAddr);
    TEST_CHECK(reloaded.has_value());
    bool foundDefault = false;
    for (const auto& d : *reloaded) {
      if (d.address == defaultAudioDev.address) {
        foundDefault = true;
        TEST_CHECK(d.audio.activeProfile == AudioProfile::A2dpSink);
        TEST_CHECK(!d.audio.hasProfileOverride);
        TEST_CHECK(d.audio.preferredA2dpCodec == AudioCodec::Aac);
        TEST_CHECK(d.audio.preferredHfpCodec == AudioCodec::Msbc);
        TEST_CHECK(d.audio.quality == AudioQuality::High);
      }
    }
    TEST_CHECK(foundDefault);
  }

  fs::remove_all(tmpDir);
  return 0;
}

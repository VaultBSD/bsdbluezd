/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/types.hpp"
#include "core/config.hpp"
#include "tests/test_check.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

int main() {
  using namespace bsdbluezd;
  namespace fs = std::filesystem;

  const fs::path tmpDir = fs::temp_directory_path() / ("bsdbluezd_cfg_" + std::to_string(::getpid()));
  fs::remove_all(tmpDir);
  fs::create_directories(tmpDir);

  // 1. Valid INI + defaultConfigOverride + CLI precedence
  const fs::path cfgFile = tmpDir / "bsdbluezd.conf";
  {
    std::ofstream f(cfgFile);
    f << "# comment\n"
         "\n"
         "[daemon]\n"
         "bus = system\n"
         "auth_mode = polkit\n"
         "poll_interval_ms = 500\n"
         "discoverable_timeout = 120\n"
         "pairable_timeout = 60\n"
         "devd = yes\n"
         "sandbox = 0\n"
         "adapter_prefix = ubt\n"
         "hcsecd_keys_path = /tmp/keys\n"
         "hcsecd_conf_path = /tmp/conf\n"
         "state_dir = /tmp/state\n"
         "devd_socket = /tmp/devd.sock\n";
  }
  TEST_CHECK(::chmod(cfgFile.c_str(), 0600) == 0);

  const std::string cfgPathStr = cfgFile.string();
  const std::array<const char*, 2> argvDef = {"bsdbluezd", "-v"};
  const auto resDef = loadConfig(static_cast<int>(argvDef.size()), argvDef.data(), cfgPathStr);
  TEST_CHECK(resDef.has_value());
  TEST_CHECK(resDef->verbose);
  TEST_CHECK(resDef->bus == BusKind::System);
  TEST_CHECK(resDef->authMode == AuthMode::Polkit);
  TEST_CHECK(resDef->devdEnabled);
  TEST_CHECK(!resDef->sandboxEnabled);

  // 2. --config= / --poll-interval / --devd-socket= / -s / --state-dir= / -f / -V
  const std::string eqCfg = "--config=" + cfgPathStr;
  const std::array<const char*, 10> argvEq = {
      "bsdbluezd",          eqCfg.c_str(),          "--bus",         "session",      "--auth=wheel",
      "--state-dir=/tmp/s", "--poll-interval=1500", "--devd-socket", "/tmp/d2.sock", "--foreground",
  };
  const auto resEq = loadConfig(static_cast<int>(argvEq.size()), argvEq.data(), "/nonexistent/cfg");
  TEST_CHECK(resEq.has_value());
  TEST_CHECK(resEq->bus == BusKind::Session);
  TEST_CHECK(resEq->authMode == AuthMode::Wheel);
  TEST_CHECK(resEq->pollIntervalMs == 1500U);
  TEST_CHECK(resEq->stateDir == "/tmp/s");
  TEST_CHECK(resEq->devdSocketPath == "/tmp/d2.sock");
  TEST_CHECK(resEq->foreground);

  const std::array<const char*, 8> argv2 = {
      "bsdbluezd", "--bus=session", "--auth=none", "-s", "/tmp/st2", "--no-devd", "--no-sandbox", "--verbose",
  };
  const auto res2 = loadConfig(static_cast<int>(argv2.size()), argv2.data(), "/nonexistent/cfg");
  TEST_CHECK(res2.has_value());
  TEST_CHECK(res2->authMode == AuthMode::None);
  TEST_CHECK(res2->stateDir == "/tmp/st2");
  TEST_CHECK(res2->verbose);

  const std::string devdEq = "--devd-socket=/tmp/ds3.sock";
  const std::array<const char*, 4> argv3 = {"bsdbluezd", "--auth", "root", devdEq.c_str()};
  const auto res3 = loadConfig(static_cast<int>(argv3.size()), argv3.data(), "/nonexistent/cfg");
  TEST_CHECK(res3.has_value() && res3->authMode == AuthMode::Root && res3->devdSocketPath == "/tmp/ds3.sock");

  const std::array<const char*, 2> argvHelp = {"bsdbluezd", "--help"};
  const auto resHelp = loadConfig(static_cast<int>(argvHelp.size()), argvHelp.data(), "/nonexistent/cfg");
  TEST_CHECK(resHelp.has_value() && resHelp->showHelp && !usageText().empty());

  const std::array<const char*, 2> argvVer1 = {"bsdbluezd", "-V"};
  const auto resVer1 = loadConfig(static_cast<int>(argvVer1.size()), argvVer1.data(), "/nonexistent/cfg");
  TEST_CHECK(resVer1.has_value() && resVer1->showVersion);

  const std::array<const char*, 2> argvVer2 = {"bsdbluezd", "--version"};
  const auto resVer2 = loadConfig(static_cast<int>(argvVer2.size()), argvVer2.data(), "/nonexistent/cfg");
  TEST_CHECK(resVer2.has_value() && resVer2->showVersion);

  // 3. Reject --auth=none on --bus=system and missing explicit config
  const std::array<const char*, 3> argvSysNone = {"bsdbluezd", "--bus=system", "--auth=none"};
  TEST_CHECK(!loadConfig(static_cast<int>(argvSysNone.size()), argvSysNone.data(), "/nonexistent/cfg").has_value());

  const std::array<const char*, 3> argvMissingExplicit = {"bsdbluezd", "--config", "/nonexistent/explicit.conf"};
  TEST_CHECK(!loadConfig(static_cast<int>(argvMissingExplicit.size()), argvMissingExplicit.data()).has_value());

  // 4. Reject unknown options and missing arguments for value flags
  const std::array<const char*, 2> argvBadOpt = {"bsdbluezd", "--bogus"};
  TEST_CHECK(!loadConfig(static_cast<int>(argvBadOpt.size()), argvBadOpt.data(), "/nonexistent/cfg").has_value());

  for (const char* flag : {"-c", "-s", "--bus", "--auth", "--poll-interval", "--devd-socket"}) {
    const std::array<const char*, 2> argvMissingArg = {"bsdbluezd", flag};
    TEST_CHECK(
        !loadConfig(static_cast<int>(argvMissingArg.size()), argvMissingArg.data(), "/nonexistent/cfg").has_value()
    );
  }

  for (const char* badPair : {"--bus=bogus", "--auth=bogus", "--poll-interval=5", "--state-dir=", "--devd-socket="}) {
    const std::array<const char*, 2> argvBadVal = {"bsdbluezd", badPair};
    TEST_CHECK(!loadConfig(static_cast<int>(argvBadVal.size()), argvBadVal.data(), "/nonexistent/cfg").has_value());
  }

  const fs::path badIni = tmpDir / "bad.conf";
  {
    std::ofstream bi(badIni);
    bi << "invalid_ini_line\n";
  }
  TEST_CHECK(::chmod(badIni.c_str(), 0600) == 0);
  const std::string badIniArg = "--config=" + badIni.string();
  const std::array<const char*, 2> argvBadIni = {"bsdbluezd", badIniArg.c_str()};
  TEST_CHECK(!loadConfig(static_cast<int>(argvBadIni.size()), argvBadIni.data()).has_value());

  // 5. Reject symlink config, directory config, oversized config, and world-writable config
  const fs::path symFile = tmpDir / "sym.conf";
  fs::create_symlink(cfgFile, symFile);
  const std::string symStr = symFile.string();
  const std::array<const char*, 3> argvSym = {"bsdbluezd", "-c", symStr.c_str()};
  TEST_CHECK(!loadConfig(static_cast<int>(argvSym.size()), argvSym.data()).has_value());

  const fs::path subDir = tmpDir / "subdir";
  fs::create_directories(subDir);
  const std::string subDirStr = subDir.string();
  const std::array<const char*, 3> argvDir = {"bsdbluezd", "-c", subDirStr.c_str()};
  TEST_CHECK(!loadConfig(static_cast<int>(argvDir.size()), argvDir.data()).has_value());

  const fs::path bigFile = tmpDir / "big.conf";
  {
    std::ofstream bf(bigFile);
    bf << std::string(70000U, ' ');
  }
  TEST_CHECK(::chmod(bigFile.c_str(), 0600) == 0);
  const std::string bigStr = bigFile.string();
  const std::array<const char*, 3> argvBig = {"bsdbluezd", "-c", bigStr.c_str()};
  TEST_CHECK(!loadConfig(static_cast<int>(argvBig.size()), argvBig.data()).has_value());

  TEST_CHECK(::chmod(cfgFile.c_str(), 0666) == 0);
  const std::array<const char*, 3> argvWritable = {"bsdbluezd", "-c", cfgPathStr.c_str()};
  TEST_CHECK(!loadConfig(static_cast<int>(argvWritable.size()), argvWritable.data()).has_value());

  // 6. INI valid & malformed combinations
  DaemonConfig tmpCfg{};
  TEST_CHECK(applyIniContent("; semicolon comment\ndevd = off\nsandbox = true\n", tmpCfg).has_value());
  TEST_CHECK(!tmpCfg.devdEnabled && tmpCfg.sandboxEnabled);
  TEST_CHECK(!applyIniContent("[unclosed\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("[other]\nbus = session\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("badlinewithoutequals\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent(" = empty_key\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("state_dir = \n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("hcsecd_keys_path = \n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("hcsecd_conf_path = \n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("adapter_prefix = \n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("devd_socket = \n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent(std::string(1030U, '\n'), tmpCfg).has_value());
  TEST_CHECK(!applyIniContent(std::string(66000U, ' '), tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("[]\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("poll_interval_ms = 5\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("poll_interval_ms = abc\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("discoverable_timeout = 999999\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("pairable_timeout = 999999\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("unknown_key = 1\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("bus = bogus\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("auth_mode = bogus\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("devd = maybe\n", tmpCfg).has_value());
  TEST_CHECK(!applyIniContent("sandbox = maybe\n", tmpCfg).has_value());

  fs::remove_all(tmpDir);
  return 0;
}

/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  class MemoryDeviceStore final : public IDeviceStore {
  public:
    Result<void> saveAdapter(const AdapterState& adapter) override;
    Result<std::optional<std::string>> loadAdapterAlias(const BdAddr& adapterAddr) override;
    Result<void> saveDevice(const BdAddr& adapterAddr, const DeviceState& device) override;
    Result<void> removeDevice(const BdAddr& adapterAddr, const BdAddr& deviceAddr) override;
    Result<std::vector<DeviceState>> loadDevices(std::string_view adapterPath, const BdAddr& adapterAddr) override;
    std::vector<HcsecdKeyEntry> loadLegacyKeys() override;

    void setLegacyKeys(std::vector<HcsecdKeyEntry> entries);

  private:
    std::map<std::string, std::string> m_adapterAliases;
    std::map<std::string, std::map<std::string, DeviceState>> m_devicesByAdapter;
    std::vector<HcsecdKeyEntry> m_legacyKeys;
  };

  class FileDeviceStore final : public IDeviceStore {
  public:
    FileDeviceStore(std::string stateDir, std::string hcsecdKeysPath, std::string hcsecdConfPath);
    ~FileDeviceStore() override;

    FileDeviceStore(const FileDeviceStore&) = delete;
    FileDeviceStore& operator=(const FileDeviceStore&) = delete;
    FileDeviceStore(FileDeviceStore&&) = delete;
    FileDeviceStore& operator=(FileDeviceStore&&) = delete;

    [[nodiscard]] Result<void> openStateRoot();
    [[nodiscard]] int rootDirFd() const noexcept { return m_rootFd; }

    Result<void> saveAdapter(const AdapterState& adapter) override;
    Result<std::optional<std::string>> loadAdapterAlias(const BdAddr& adapterAddr) override;
    Result<void> saveDevice(const BdAddr& adapterAddr, const DeviceState& device) override;
    Result<void> removeDevice(const BdAddr& adapterAddr, const BdAddr& deviceAddr) override;
    Result<std::vector<DeviceState>> loadDevices(std::string_view adapterPath, const BdAddr& adapterAddr) override;
    std::vector<HcsecdKeyEntry> loadLegacyKeys() override;

  private:
    [[nodiscard]] Result<int> ensureSubdir(const std::string& name);
    [[nodiscard]] static Result<void> writeAtomicFile(int dirFd, const std::string& name, std::string_view content);
    [[nodiscard]] static Result<std::string> readRegularFileAt(int dirFd, const std::string& name);

    std::string m_stateDir;
    std::string m_hcsecdKeysPath;
    std::string m_hcsecdConfPath;
    int m_rootFd = -1;
  };

} // namespace bsdbluezd

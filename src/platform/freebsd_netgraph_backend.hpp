/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  class IFreeBsdBtSyscalls {
  public:
    virtual ~IFreeBsdBtSyscalls() = default;

    [[nodiscard]] virtual Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view prefix) = 0;
    [[nodiscard]] virtual Result<int> openHciSocket(std::string_view netgraphNode) = 0;
    virtual void closeHciSocket(int fd) noexcept = 0;
    [[nodiscard]] virtual Result<void> writeHciPacket(int fd, std::span<const std::uint8_t> pkt) = 0;
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> readHciPacket(int fd) = 0;
    [[nodiscard]] virtual std::vector<std::string> querySdpUuids(const BdAddr& localAddr, const BdAddr& remoteAddr) = 0;
  };

  [[nodiscard]] std::unique_ptr<IFreeBsdBtSyscalls> createPlatformBtSyscalls();

  class FreeBsdNetgraphBackend final : public IAdapterBackend {
  public:
    FreeBsdNetgraphBackend(
        IFreeBsdBtSyscalls& syscalls, std::string adapterPrefix = "ubt", bool disableHotplugAfterSandbox = false
    );
    ~FreeBsdNetgraphBackend() override;

    FreeBsdNetgraphBackend(const FreeBsdNetgraphBackend&) = delete;
    FreeBsdNetgraphBackend& operator=(const FreeBsdNetgraphBackend&) = delete;
    FreeBsdNetgraphBackend(FreeBsdNetgraphBackend&&) = delete;
    FreeBsdNetgraphBackend& operator=(FreeBsdNetgraphBackend&&) = delete;

    [[nodiscard]] Result<std::vector<AdapterInfo>> enumerateAdapters() override;
    [[nodiscard]] Result<void> openAdapter(std::string_view adapterId) override;
    void closeAdapter(std::string_view adapterId) override;

    [[nodiscard]] Result<void> setPowered(std::string_view adapterId, bool powered) override;
    [[nodiscard]] Result<void> setDiscoverable(std::string_view adapterId, bool discoverable) override;
    [[nodiscard]] Result<void> setPairable(std::string_view adapterId, bool pairable) override;
    [[nodiscard]] Result<void> setLocalName(std::string_view adapterId, std::string_view alias) override;

    [[nodiscard]] Result<void> startDiscovery(std::string_view adapterId) override;
    [[nodiscard]] Result<void> stopDiscovery(std::string_view adapterId) override;

    [[nodiscard]] Result<void> connectDevice(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] Result<void> disconnectDevice(std::string_view adapterId, std::uint16_t handle) override;
    [[nodiscard]] Result<void> pairDevice(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] Result<void> cancelPairing(std::string_view adapterId, const BdAddr& addr) override;

    [[nodiscard]] Result<void> sendHciCommand(std::string_view adapterId, std::span<const std::uint8_t> pkt) override;
    [[nodiscard]] std::vector<std::string> querySdpUuids(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] std::vector<int> eventFileDescriptors() const override;
    [[nodiscard]] Result<void> processEvents(int fd) override;

    void setEventCallback(HciEventCallback callback) override;

  private:
    struct OpenAdapter {
      std::string adapterId;
      std::string netgraphNode;
      BdAddr localAddr{};
      int fd = -1;
      bool powered = true;
      bool discoverable = false;
      bool pairable = true;
    };

    [[nodiscard]] Result<void> updateScanEnable(OpenAdapter& ad);

    IFreeBsdBtSyscalls& m_sys;
    std::string m_adapterPrefix;
    bool m_disableHotplug = false;
    std::map<std::string, OpenAdapter> m_openAdapters;
    std::map<std::string, AdapterInfo> m_knownAdapters;
    HciEventCallback m_callback;
  };

} // namespace bsdbluezd

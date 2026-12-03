/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  class AgentRegistry {
  public:
    [[nodiscard]] Result<void>
    registerAgent(std::string_view ownerBusName, std::string_view objectPath, std::string_view capability);
    [[nodiscard]] Result<void> unregisterAgent(std::string_view ownerBusName, std::string_view objectPath);
    [[nodiscard]] Result<void> requestDefaultAgent(std::string_view objectPath);

    [[nodiscard]] Result<void> registerProfile(const ProfileRegistration& profile);
    [[nodiscard]] Result<void> unregisterProfile(std::string_view ownerBusName, std::string_view objectPath);

    void onBusOwnerVanished(std::string_view ownerBusName);

    [[nodiscard]] std::optional<AgentRegistration> selectAgent(std::string_view ownerHint = {}) const;
    [[nodiscard]] std::vector<AgentRegistration> listAgents() const;
    [[nodiscard]] std::vector<ProfileRegistration> listProfiles() const;

  private:
    mutable std::mutex m_mutex;
    std::vector<AgentRegistration> m_agents;
    std::vector<ProfileRegistration> m_profiles;
  };

} // namespace bsdbluezd

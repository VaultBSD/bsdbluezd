/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/agent_registry.hpp"

#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  Result<void> AgentRegistry::registerAgent(
      std::string_view ownerBusName, std::string_view objectPath, std::string_view capability
  ) {
    if (ownerBusName.empty() || !isValidObjectPath(objectPath)) {
      return makeError(BluezError::InvalidArguments, "invalid agent bus name or object path");
    }
    const auto cap = parseAgentCapability(capability);
    if (!cap.has_value()) {
      return makeError(BluezError::InvalidArguments, "unsupported agent capability: " + std::string(capability));
    }

    const std::scoped_lock lock(m_mutex);
    const bool exists =
        std::ranges::any_of(m_agents, [&](const AgentRegistration& a) { return a.objectPath == objectPath; });
    if (exists) {
      return makeError(BluezError::AlreadyExists, "agent already registered at " + std::string(objectPath));
    }
    const bool firstAgent = m_agents.empty();
    m_agents.push_back(
        AgentRegistration{
            .ownerBusName = std::string(ownerBusName),
            .objectPath = std::string(objectPath),
            .capability = *cap,
            .isDefault = firstAgent,
        }
    );
    return {};
  }

  Result<void> AgentRegistry::unregisterAgent(std::string_view ownerBusName, std::string_view objectPath) {
    if (!isValidObjectPath(objectPath)) {
      return makeError(BluezError::InvalidArguments, "invalid agent object path");
    }
    const std::scoped_lock lock(m_mutex);
    const auto it =
        std::ranges::find_if(m_agents, [&](const AgentRegistration& a) { return a.objectPath == objectPath; });
    if (it == m_agents.end()) {
      return makeError(BluezError::DoesNotExist, "agent does not exist: " + std::string(objectPath));
    }
    if (!ownerBusName.empty() && it->ownerBusName != ownerBusName) {
      return makeError(BluezError::NotAuthorized, "caller does not own agent");
    }
    const bool wasDefault = it->isDefault;
    m_agents.erase(it);
    if (wasDefault && !m_agents.empty()) {
      m_agents.front().isDefault = true;
    }
    return {};
  }

  Result<void> AgentRegistry::requestDefaultAgent(std::string_view objectPath) {
    if (!isValidObjectPath(objectPath)) {
      return makeError(BluezError::InvalidArguments, "invalid agent object path");
    }
    const std::scoped_lock lock(m_mutex);
    const auto target =
        std::ranges::find_if(m_agents, [&](const AgentRegistration& a) { return a.objectPath == objectPath; });
    if (target == m_agents.end()) {
      return makeError(BluezError::DoesNotExist, "agent not registered: " + std::string(objectPath));
    }
    for (auto& a : m_agents) {
      a.isDefault = (a.objectPath == objectPath);
    }
    return {};
  }

  Result<void> AgentRegistry::registerProfile(const ProfileRegistration& profile) {
    if (profile.ownerBusName.empty() || !isValidObjectPath(profile.objectPath)) {
      return makeError(BluezError::InvalidArguments, "invalid profile bus name or object path");
    }
    const auto normUuid = normalizeUuid(profile.uuid);
    if (!normUuid.has_value()) {
      return makeError(BluezError::InvalidArguments, "invalid profile UUID: " + profile.uuid);
    }
    const std::scoped_lock lock(m_mutex);
    const bool exists = std::ranges::any_of(m_profiles, [&](const ProfileRegistration& p) {
      return p.objectPath == profile.objectPath;
    });
    if (exists) {
      return makeError(BluezError::AlreadyExists, "profile already registered at " + profile.objectPath);
    }
    ProfileRegistration copy = profile;
    copy.uuid = *normUuid;
    m_profiles.push_back(std::move(copy));
    return {};
  }

  Result<void> AgentRegistry::unregisterProfile(std::string_view ownerBusName, std::string_view objectPath) {
    if (!isValidObjectPath(objectPath)) {
      return makeError(BluezError::InvalidArguments, "invalid profile object path");
    }
    const std::scoped_lock lock(m_mutex);
    const auto it =
        std::ranges::find_if(m_profiles, [&](const ProfileRegistration& p) { return p.objectPath == objectPath; });
    if (it == m_profiles.end()) {
      return makeError(BluezError::DoesNotExist, "profile does not exist: " + std::string(objectPath));
    }
    if (!ownerBusName.empty() && it->ownerBusName != ownerBusName) {
      return makeError(BluezError::NotAuthorized, "caller does not own profile");
    }
    m_profiles.erase(it);
    return {};
  }

  void AgentRegistry::onBusOwnerVanished(std::string_view ownerBusName) {
    if (ownerBusName.empty()) {
      return;
    }
    const std::scoped_lock lock(m_mutex);
    bool removedDefault = false;
    std::erase_if(m_agents, [&](const AgentRegistration& a) {
      if (a.ownerBusName == ownerBusName) {
        if (a.isDefault) {
          removedDefault = true;
        }
        return true;
      }
      return false;
    });
    if (removedDefault && !m_agents.empty()) {
      m_agents.front().isDefault = true;
    }
    std::erase_if(m_profiles, [&](const ProfileRegistration& p) { return p.ownerBusName == ownerBusName; });
  }

  std::optional<AgentRegistration> AgentRegistry::selectAgent(std::string_view ownerHint) const {
    const std::scoped_lock lock(m_mutex);
    if (!ownerHint.empty()) {
      for (const auto& a : m_agents) {
        if (a.ownerBusName == ownerHint) {
          return a;
        }
      }
    }
    for (const auto& a : m_agents) {
      if (a.isDefault) {
        return a;
      }
    }
    if (!m_agents.empty()) {
      return m_agents.front();
    }
    return std::nullopt;
  }

  std::vector<AgentRegistration> AgentRegistry::listAgents() const {
    const std::scoped_lock lock(m_mutex);
    return m_agents;
  }

  std::vector<ProfileRegistration> AgentRegistry::listProfiles() const {
    const std::scoped_lock lock(m_mutex);
    return m_profiles;
  }

} // namespace bsdbluezd

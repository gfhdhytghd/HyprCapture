#pragma once

#include <hyprland/src/sessionLock/SessionLockManager.hpp>
#include "shared/session_lock.hpp"

namespace hyprcapture {

inline bool sessionLocked() {
    return sessionLocked(SessionLock::mgr().get());
}

void initializeSessionLock();
void shutdownSessionLock();
std::string sessionLockGeneration();

} // namespace hyprcapture

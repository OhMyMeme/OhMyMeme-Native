#pragma once

#include "ohmymeme/bridge_dispatcher.h"

namespace ohmymeme {

// Binds the minimal API surface required for the copied main UI to start.
void bind_startup_api(BridgeDispatcher& bridge);

}  // namespace ohmymeme

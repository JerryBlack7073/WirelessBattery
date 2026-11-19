#pragma once

namespace memory_cleanup {

// Used by Setup before it writes, and again before registering or starting the service.
bool IsServiceInstallPathProtected(bool requireBinary);

}  // namespace memory_cleanup

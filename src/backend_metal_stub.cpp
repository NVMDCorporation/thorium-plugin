#include "backend.h"
std::shared_ptr<Backend> metalBackend(void*) { throw GpuError("Metal is only available on macOS"); }

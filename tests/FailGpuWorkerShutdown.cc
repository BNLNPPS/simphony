#include <stdexcept>

namespace simphony
{
// The thread-exit guard still releases the real worker context.
void shutdown_gpu_worker()
{
    throw std::runtime_error("injected GPU worker shutdown failure");
}
} // namespace simphony

#ifndef GPUSELECT_HPP
#define GPUSELECT_HPP

#include <string>

namespace Utilities
{

// On a Linux machine whose default GPU is integrated and which also has a
// dedicated one, asks Mesa (through DRI_PRIME) to render on the dedicated
// GPU.  Must run before anything loads OpenGL or Vulkan.  Does nothing when
// the user has made their own choice through the environment.
//
// Returns a line for the log, empty when there was nothing worth reporting.
std::string PreferDedicatedGpu();

#ifdef __linux__
// The DRI_PRIME value for the dedicated GPU to request, empty for none.
// The directories are parameters so a test can point them at a fake tree.
std::string FindDedicatedGpu(const std::string& sysDrmDirectory,
                             const std::string& devDriDirectory);
#endif // __linux__

} // namespace Utilities

#endif // GPUSELECT_HPP

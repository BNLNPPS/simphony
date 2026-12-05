#include <cstring>
#include <link.h>

unsigned int la_version(unsigned int)
{
    return LAV_CURRENT;
}

// Returning nullptr tells the glibc dynamic loader to ignore this library.
char* la_objsearch(const char* name, uintptr_t*, unsigned int)
{
    const char* slash = std::strrchr(name, '/');
    const char* basename = slash ? slash + 1 : name;
    if (std::strcmp(basename, "libcuda.so.1") == 0)
        return nullptr;
    return const_cast<char*>(name);
}

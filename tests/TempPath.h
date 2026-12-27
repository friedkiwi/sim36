#pragma once

// Names for files and folders the unit tests put in the temporary directory.
//
// ctest gives each test its own TMPDIR, but sim36_tests is also run by hand,
// often from several worktrees at once, and then every copy shares /tmp.  A
// name that is unique only inside one process (a counter, an object's
// address) can meet the same name from another process.  processTag() is
// this process's id, so a name that carries it cannot.

#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace sim36::test {

inline std::string processTag()
{
#ifdef _WIN32
    return std::to_string(_getpid());
#else
    return std::to_string(static_cast<long>(getpid()));
#endif
}

} // namespace sim36::test

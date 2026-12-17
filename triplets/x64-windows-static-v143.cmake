# x64-windows-static with the toolset pinned to v143 (Visual Studio 2022).
# vcpkg would otherwise build the ports with the newest installed toolset,
# and a static library built by a newer toolset can reference STL helpers
# (__std_replace_4, __std_search_1, ...) that an older runtime does not
# provide, so the final link fails.  Everything, ports included, must be
# built with the toolset that links sim36.exe.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_PLATFORM_TOOLSET v143)

# Test isolation: a private network namespace for every test that binds fixed
# ports, and a private temporary directory for every test.
#
# The gates bind fixed loopback ports (2300 for the multiplexer, 2301..2306 for
# the stations, and others).  Where Linux lets an unprivileged user create a
# user + network namespace, such a test runs in one through
# test/netns-exec.py: its loopback is its own, so `ctest -j N` and concurrent
# test suites on one machine cannot collide on a port.  Where it cannot (macOS,
# Windows, Linux with unprivileged user namespaces disabled or restricted by
# AppArmor, most default container profiles), those tests share the CTest
# resource lock `sim36_station_ports` instead and run one at a time.
#
#   SIM36_TEST_NETNS   AUTO (default): use namespaces when the probe succeeds
#                      ON:  require them; configuring fails if they do not work
#                      OFF: never use them (the resource lock serialises)
#                      The environment variable of the same name (0, 1, auto)
#                      overrides the cache value when it is set at configure.
#
# Declaring a test:
#
#   sim36_add_test(NAME <name> [BINDS_PORTS] [NEEDS_NETWORK]
#                  COMMAND <command> [<arg>...] [WORKING_DIRECTORY <dir>])
#
#   BINDS_PORTS    the test binds fixed host ports: isolated in a namespace
#                  when available, else serialised on `sim36_station_ports`
#   NEEDS_NETWORK  the test needs the real host network (outside servers, live
#                  downloads): it is never isolated, and gets the label
#                  `network`.  A test that also BINDS_PORTS keeps the lock.
#
# A test listed in SIM36_STATION_PORT_GATES, or given RESOURCE_LOCK
# sim36_station_ports by hand, without being declared BINDS_PORTS still gets
# the lock (so it stays safe) and a configure warning.  Giving an isolated test
# the label `network` later also opts it out at run time.
#
# Every test gets TMPDIR=<build>/Testing/tmp/<test name>, emptied by the
# `test_tmpdirs` fixture at the start of each ctest run, so nothing a test
# writes to the temporary directory (mktemp, tempfile, temp_directory_path,
# panic dumps) can meet another test's files.

set(_sim36_netns_default AUTO)
if(DEFINED CACHE{SIM36_TEST_NETNS})
    set(_sim36_netns_default "${SIM36_TEST_NETNS}")
endif()
if(DEFINED ENV{SIM36_TEST_NETNS} AND NOT "$ENV{SIM36_TEST_NETNS}" STREQUAL "")
    set(_sim36_netns_default "$ENV{SIM36_TEST_NETNS}")
endif()
string(TOUPPER "${_sim36_netns_default}" _sim36_netns_default)
if(_sim36_netns_default MATCHES "^(1|ON|YES|TRUE)$")
    set(_sim36_netns_default ON)
elseif(_sim36_netns_default MATCHES "^(0|OFF|NO|FALSE)$")
    set(_sim36_netns_default OFF)
elseif(NOT _sim36_netns_default STREQUAL "AUTO")
    message(FATAL_ERROR "SIM36_TEST_NETNS must be AUTO, ON or OFF (or 0, 1, auto), not '${_sim36_netns_default}'")
endif()
set(SIM36_TEST_NETNS "${_sim36_netns_default}" CACHE STRING
    "Run fixed-port tests in private Linux network namespaces: AUTO, ON or OFF" FORCE)
set_property(CACHE SIM36_TEST_NETNS PROPERTY STRINGS AUTO ON OFF)

set(SIM36_NETNS_EXEC "${CMAKE_SOURCE_DIR}/test/netns-exec.py")
set(SIM36_TEST_NETNS_ACTIVE OFF)
if(SIM36_TEST_NETNS STREQUAL "OFF")
    set(_sim36_netns_why "SIM36_TEST_NETNS is OFF")
elseif(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(_sim36_netns_why "network namespaces are Linux-only")
elseif(NOT Python3_Interpreter_FOUND)
    set(_sim36_netns_why "no Python 3 interpreter to set them up")
else()
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${SIM36_NETNS_EXEC}" --probe
        RESULT_VARIABLE _sim36_netns_rc
        OUTPUT_QUIET
        ERROR_VARIABLE _sim36_netns_err
        ERROR_STRIP_TRAILING_WHITESPACE
        TIMEOUT 30)
    if(_sim36_netns_rc EQUAL 0)
        set(SIM36_TEST_NETNS_ACTIVE ON)
    else()
        string(REGEX REPLACE "^netns-exec: " "" _sim36_netns_why "${_sim36_netns_err}")
        if(_sim36_netns_why STREQUAL "")
            set(_sim36_netns_why "the probe exited ${_sim36_netns_rc}")
        endif()
        set(_sim36_netns_why "unavailable here: ${_sim36_netns_why}")
    endif()
endif()
if(SIM36_TEST_NETNS_ACTIVE)
    message(STATUS "Test isolation: fixed-port tests run in private network namespaces (ctest -j is safe)")
elseif(SIM36_TEST_NETNS STREQUAL "ON")
    message(FATAL_ERROR "SIM36_TEST_NETNS is ON but network namespaces cannot be used: ${_sim36_netns_why}")
else()
    message(STATUS "Test isolation: fixed-port tests share the resource lock sim36_station_ports "
                   "and run one at a time (${_sim36_netns_why})")
endif()

function(sim36_add_test)
    cmake_parse_arguments(PARSE_ARGV 0 T "BINDS_PORTS;NEEDS_NETWORK" "NAME;WORKING_DIRECTORY" "COMMAND")
    if(NOT T_NAME OR NOT T_COMMAND OR T_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "sim36_add_test(NAME <name> [BINDS_PORTS] [NEEDS_NETWORK] COMMAND <command>...) "
                            "got: ${ARGN}")
    endif()
    set(command ${T_COMMAND})
    if(T_BINDS_PORTS)
        set_property(GLOBAL APPEND PROPERTY SIM36_PORT_TESTS ${T_NAME})
    endif()
    if(T_NEEDS_NETWORK)
        set_property(GLOBAL APPEND PROPERTY SIM36_NETWORK_TESTS ${T_NAME})
    elseif(T_BINDS_PORTS AND SIM36_TEST_NETNS_ACTIVE)
        # add_test resolves an executable target name only as the first word.
        list(GET command 0 first)
        if(TARGET ${first})
            list(REMOVE_AT command 0)
            list(PREPEND command "$<TARGET_FILE:${first}>")
        endif()
        list(PREPEND command "${Python3_EXECUTABLE}" "${SIM36_NETNS_EXEC}")
        set_property(GLOBAL APPEND PROPERTY SIM36_ISOLATED_TESTS ${T_NAME})
    endif()
    if(T_WORKING_DIRECTORY)
        add_test(NAME ${T_NAME} COMMAND ${command} WORKING_DIRECTORY ${T_WORKING_DIRECTORY})
    else()
        add_test(NAME ${T_NAME} COMMAND ${command})
    endif()
endfunction()

# Runs once the top-level CMakeLists.txt is done, when every test and every
# set_tests_properties() call is known.
function(_sim36_finish_test_isolation)
    get_property(tests DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY TESTS)
    get_property(port_tests GLOBAL PROPERTY SIM36_PORT_TESTS)
    get_property(isolated GLOBAL PROPERTY SIM36_ISOLATED_TESTS)
    get_property(network GLOBAL PROPERTY SIM36_NETWORK_TESTS)

    set(tmp_root "${CMAKE_BINARY_DIR}/Testing/tmp")
    set(script "file(REMOVE_RECURSE \"${tmp_root}\")\n")
    foreach(t IN LISTS tests)
        string(APPEND script "file(MAKE_DIRECTORY \"${tmp_root}/${t}\")\n")
        set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "TMPDIR=${tmp_root}/${t}")
        set_property(TEST ${t} APPEND PROPERTY FIXTURES_REQUIRED sim36_test_tmpdirs)
        if(t IN_LIST network)
            set_property(TEST ${t} APPEND PROPERTY LABELS network)
        endif()

        get_test_property(${t} RESOURCE_LOCK locks)
        if(NOT locks)
            set(locks "")
        endif()
        get_test_property(${t} LABELS labels)
        if(NOT labels)
            set(labels "")
        endif()
        set(binds_ports OFF)
        if(t IN_LIST port_tests OR t IN_LIST SIM36_STATION_PORT_GATES OR "sim36_station_ports" IN_LIST locks)
            set(binds_ports ON)
        endif()
        if(t IN_LIST isolated AND NOT "network" IN_LIST labels)
            list(REMOVE_ITEM locks sim36_station_ports)
            set_property(TEST ${t} PROPERTY RESOURCE_LOCK ${locks})
        elseif(binds_ports)
            if(t IN_LIST isolated)
                # Labelled `network` after it was declared: run it unwrapped.
                set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "SIM36_TEST_NETNS=0")
            elseif(SIM36_TEST_NETNS_ACTIVE AND NOT t IN_LIST port_tests)
                message(WARNING "Test ${t} binds fixed ports but was not added with "
                                "sim36_add_test(... BINDS_PORTS ...): it is serialised on "
                                "sim36_station_ports instead of running in its own network namespace")
            endif()
            if(NOT "sim36_station_ports" IN_LIST locks)
                set_property(TEST ${t} APPEND PROPERTY RESOURCE_LOCK sim36_station_ports)
            endif()
        endif()
    endforeach()

    set(setup "${CMAKE_BINARY_DIR}/sim36-test-tmpdirs.cmake")
    file(WRITE "${setup}" "${script}")
    add_test(NAME test_tmpdirs COMMAND "${CMAKE_COMMAND}" -P "${setup}")
    set_tests_properties(test_tmpdirs PROPERTIES FIXTURES_SETUP sim36_test_tmpdirs)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _sim36_finish_test_isolation)

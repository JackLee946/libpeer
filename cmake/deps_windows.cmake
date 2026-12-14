# Windows (MSVC) dependency wiring for libpeer.
#
# The POSIX build drives cJSON/mbedtls/libsrtp/usrsctp through ExternalProject,
# which installs them into ${CMAKE_BINARY_DIR}/dist and links them by bare name.
# That does not work with MSVC: ExternalProject's CMAKE_ARGS pass GCC-only flags,
# and the multi-config generator would put each configuration's artifacts in a
# per-config subdirectory. Instead this file pulls the same dependencies in as
# ordinary subprojects so that normal CMake target dependencies apply.
#
# Include this only from the Windows branch of the top-level CMakeLists.

include_guard(GLOBAL)

# CMake 4 removed compatibility with cmake_minimum_required() < 3.5, which cJSON
# and usrsctp still declare. Let those subprojects configure.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()

# libsrtp and usrsctp create their library targets without an explicit type, so
# they follow the global BUILD_SHARED_LIBS (which defaults to ON for libpeer).
# A DLL build of usrsctp renames its import library to usrsctp_import.lib, which
# breaks target-based linking. Build the dependencies statically regardless.
#
# Record the caller's intent first so that libpeer itself can still be built as a
# DLL if requested; src/CMakeLists.txt sets that type explicitly.
set(LIBPEER_BUILD_SHARED ${BUILD_SHARED_LIBS} CACHE INTERNAL "Build libpeer as a shared library")
set(BUILD_SHARED_LIBS OFF)

# ---------------------------------------------------------------------------
# cJSON
# ---------------------------------------------------------------------------
set(ENABLE_CJSON_TEST OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_AND_STATIC_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/cJSON
                 ${CMAKE_BINARY_DIR}/third_party/cJSON EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# mbedtls + TF-PSA-Crypto
# ---------------------------------------------------------------------------
# MBEDTLS_SSL_DTLS_SRTP is commented out in the shipped mbedtls_config.h and is
# required by dtls_srtp.c. Rather than rewriting the submodule's config header
# (as the POSIX build does), point mbedtls at a wrapper header generated in the
# build tree that enables it and then includes the stock configuration.
set(MBEDTLS_WIN_CONFIG ${CMAKE_BINARY_DIR}/generated/mbedtls_config_win.h)
configure_file(${CMAKE_CURRENT_LIST_DIR}/mbedtls_config_win.h.in ${MBEDTLS_WIN_CONFIG} @ONLY)

set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
# error.c, ssl_debug_helpers_generated.c and version_features.c are generated at
# build time. GEN_FILES defaults to OFF on Windows hosts, which leaves those
# sources missing and makes the mbedtls targets empty.
set(GEN_FILES ON CACHE BOOL "" FORCE)
# /WX for mbedtls; keep it off so unrelated warnings do not break the build.
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_AS_SUBPROJECT ON CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)

# mbedtls uses an installed header layout; expose the wrapper through the config
# define instead so both the library and libpeer agree on it.
add_compile_definitions(MBEDTLS_CONFIG_FILE="${MBEDTLS_WIN_CONFIG}")
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/mbedtls
                 ${CMAKE_BINARY_DIR}/third_party/mbedtls EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# libsrtp
# ---------------------------------------------------------------------------
set(TEST_APPS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/libsrtp
                 ${CMAKE_BINARY_DIR}/third_party/libsrtp EXCLUDE_FROM_ALL)

# libsrtp installs its public header as <srtp2/srtp.h>; the source tree only has
# include/srtp.h. Recreate the installed layout in the build tree so that
# "#include <srtp2/srtp.h>" resolves the same way it does after install.
set(SRTP2_INCLUDE_DIR ${CMAKE_BINARY_DIR}/generated/srtp2_include)
file(MAKE_DIRECTORY ${SRTP2_INCLUDE_DIR}/srtp2)
configure_file(${CMAKE_CURRENT_LIST_DIR}/../third_party/libsrtp/include/srtp.h
               ${SRTP2_INCLUDE_DIR}/srtp2/srtp.h COPYONLY)

# ---------------------------------------------------------------------------
# usrsctp
# ---------------------------------------------------------------------------
set(sctp_build_programs OFF CACHE BOOL "" FORCE)
# usrsctp defaults to /W4 /WX, which turns its own warnings into errors.
set(sctp_werror OFF CACHE BOOL "" FORCE)
set(sctp_build_shared_lib OFF CACHE BOOL "" FORCE)
set(sctp_inet OFF CACHE BOOL "" FORCE)
set(sctp_inet6 OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/usrsctp
                 ${CMAKE_BINARY_DIR}/third_party/usrsctp EXCLUDE_FROM_ALL)

set(LIBPEER_DEP_TARGETS
    cjson
    mbedtls
    mbedx509
    tfpsacrypto
    srtp2
    usrsctp)

set(LIBPEER_DEP_INCLUDE_DIRS
    ${SRTP2_INCLUDE_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/../third_party/cJSON
    ${CMAKE_CURRENT_LIST_DIR}/../third_party/mbedtls/include
    ${CMAKE_CURRENT_LIST_DIR}/../third_party/usrsctp/usrsctplib)

set(LIBPEER_DEP_SYSTEM_LIBS ws2_32 iphlpapi advapi32)

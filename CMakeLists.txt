cmake_minimum_required(VERSION 3.16)
cmake_policy(VERSION 3.16)

include(${CMAKE_CURRENT_LIST_DIR}/third_party/coreHTTP/httpFilePaths.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/third_party/coreMQTT/mqttFilePaths.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/cmake/public_headers.cmake)

if (DEFINED ENV{IDF_PATH})
  file(GLOB ESP32_CODES "./src/*.c")
  idf_component_register(
   SRCS ${ESP32_CODES} ${HTTP_SOURCES} ${MQTT_SOURCES} ${MQTT_SERIALIZER_SOURCES}
   INCLUDE_DIRS "./include" ${HTTP_INCLUDE_PUBLIC_DIRS} ${MQTT_INCLUDE_PUBLIC_DIRS}
   PRIV_INCLUDE_DIRS "./src"
   REQUIRES mbedtls srtp json esp_netif
  )
  add_definitions("-DCONFIG_USE_LWIP=1" "-DCONFIG_USE_USRSCTP=0" "-DCONFIG_AUDIO_BUFFER_SIZE=8096" "-DCONFIG_DATA_BUFFER_SIZE=102400" "-D__BYTE_ORDER=__LITTLE_ENDIAN" "-DHTTP_DO_NOT_USE_CUSTOM_CONFIG" "-DMQTT_DO_NOT_USE_CUSTOM_CONFIG")
  return()
endif()

# The version is required by subprojects that read CMAKE_PROJECT_VERSION: with a
# bare project(peer), ${CMAKE_PROJECT_VERSION} is empty and libsrtp's
# set_target_properties(VERSION ${CMAKE_PROJECT_VERSION}) fails to configure.
project(peer VERSION 0.1.0 LANGUAGES C)

option(ENABLE_TESTS "Enable tests" OFF)
option(BUILD_SHARED_LIBS "Build shared libraries" ON)
option(ADDRESS_SANITIZER "Build with AddressSanitizer." OFF)
option(MEMORY_SANITIZER "Build with MemorySanitizer." OFF)
option(THREAD_SANITIZER "Build with ThreadSanitizer." OFF)
option(UNDEFINED_BEHAVIOR_SANITIZER "Build with UndefinedBehaviorSanitizer." OFF)
option(LIBPEER_ENABLE_SIGNALING "Enable MQTT/HTTP signaling (needs coreHTTP, coreMQTT, cJSON)" ON)
option(LIBPEER_BUILD_EXAMPLES "Build example programs" ON)

# ---------------------------------------------------------------------------
# Python for mbedtls code generation
# ---------------------------------------------------------------------------
# mbedtls 4.x generates sources at build time (error.c,
# psa_crypto_driver_wrappers.h, ...) and its generator scripts need the Python
# packages jsonschema and Jinja2. Resolve one interpreter here, before either
# platform branch, so that every dependency build uses the same one.
#
# This has to be done up front because a dependency sub-build runs its own
# find_package(Python3) otherwise, which can pick an unrelated interpreter (for
# example a vendor SDK's python in /opt) that lacks those packages.
if(NOT LIBPEER_PYTHON_EXECUTABLE)
  if(Python3_EXECUTABLE)
    set(LIBPEER_PYTHON_EXECUTABLE "${Python3_EXECUTABLE}")
  else()
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
      set(LIBPEER_PYTHON_EXECUTABLE "${Python3_EXECUTABLE}")
    endif()
  endif()
endif()

if(NOT LIBPEER_PYTHON_EXECUTABLE)
  message(WARNING
    "No Python 3 interpreter found. mbedtls needs one with jsonschema and Jinja2 "
    "to generate sources; pass -DLIBPEER_PYTHON_EXECUTABLE=<path>.")
else()
  # Make every sub-build reuse this exact interpreter instead of rediscovering one.
  set(Python3_EXECUTABLE "${LIBPEER_PYTHON_EXECUTABLE}" CACHE FILEPATH "" FORCE)
  message(STATUS "mbedtls code generation Python: ${LIBPEER_PYTHON_EXECUTABLE}")
endif()

# ---------------------------------------------------------------------------
# Windows / MSVC
# ---------------------------------------------------------------------------
# The POSIX path below drives the dependencies through ExternalProject with
# GCC-only flags and a dist/ install prefix. On Windows the same libraries are
# brought in as subprojects instead (see cmake/deps_windows.cmake), and the
# remaining POSIX-specific flags are replaced with their MSVC equivalents.
if(WIN32)
  if(NOT MSVC)
    message(WARNING "Windows builds are only tested with MSVC; the selected compiler may not work.")
  endif()

  include(${CMAKE_CURRENT_LIST_DIR}/cmake/deps_windows.cmake)

  set(CMAKE_C_STANDARD 11)
  set(CMAKE_C_STANDARD_REQUIRED ON)

  add_compile_options(/utf-8)
  # C4200: zero-length arrays in structs (used for wire-format overlays)
  # C4100: unreferenced formal parameter
  # C4245: signed/unsigned conversion in constant initialisers
  # C4389: signed/unsigned comparison
  add_compile_options(/wd4200 /wd4100 /wd4245 /wd4389)

  add_compile_definitions(
    _CRT_SECURE_NO_WARNINGS
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0601
    HTTP_DO_NOT_USE_CUSTOM_CONFIG
    MQTT_DO_NOT_USE_CUSTOM_CONFIG)

  set(DEP_LIBS ${LIBPEER_DEP_TARGETS} ${LIBPEER_DEP_SYSTEM_LIBS})
  include_directories(${LIBPEER_DEP_INCLUDE_DIRS})

  set(LIBPEER_IS_WINDOWS ON)
else()

include(ExternalProject)

include_directories(${CMAKE_BINARY_DIR}/dist/include ${CMAKE_BINARY_DIR}/dist/include/cjson)

link_directories(${CMAKE_BINARY_DIR}/dist/lib)

# Order matters for static linking: a library must come before the libraries it
# depends on. mbedtls uses symbols from mbedx509, which in turn uses mbedcrypto,
# so the list is mbedtls -> mbedx509 -> mbedcrypto, not the other way round.
set(DEP_LIBS "srtp2" "usrsctp" "mbedtls" "mbedx509" "mbedcrypto" "cjson")
# Extended debug information (symbols, source code, and macro definitions)
set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -g3")
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g3")

function(enableSanitizer SANITIZER)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O0 -g -fsanitize=${SANITIZER} -fno-omit-frame-pointer -fno-optimize-sibling-calls" PARENT_SCOPE)
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=${SANITIZER}" PARENT_SCOPE)
endfunction()

if(ADDRESS_SANITIZER)
  enableSanitizer("address")
endif()

if(MEMORY_SANITIZER)
  enableSanitizer("memory")
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fsanitize-memory-track-origins")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize-memory-track-origins")
endif()

if(THREAD_SANITIZER)
  enableSanitizer("thread")
endif()

if(UNDEFINED_BEHAVIOR_SANITIZER)
  enableSanitizer("undefined")
endif()

add_definitions("-Wunused-variable -Werror=sequence-point -Werror=pointer-sign -Werror=return-type -Werror=sizeof-pointer-memaccess -Wincompatible-pointer-types -DHTTP_DO_NOT_USE_CUSTOM_CONFIG -DMQTT_DO_NOT_USE_CUSTOM_CONFIG")

endif()  # WIN32

add_subdirectory(src)
if(LIBPEER_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()

if(ENABLE_TESTS)
  add_subdirectory(tests)
endif()

if(WIN32)
  # Dependencies are subprojects on Windows; nothing further to declare here.
else()

ExternalProject_Add(cjson
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cJSON
  CMAKE_ARGS
    -DCMAKE_C_FLAGS="-fPIC"
    -DBUILD_SHARED_LIBS=off
    -DENABLE_CJSON_TEST=off
    -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}/dist
    -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
)

ExternalProject_Add(mbedtls
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls
  CMAKE_ARGS
    -DCMAKE_C_FLAGS="-fPIC"
    -DENABLE_TESTING=off
    -DENABLE_PROGRAMS=off
    # mbedtls generates error.c, psa_crypto_driver_wrappers.h and friends at
    # build time, and its generator scripts need jsonschema/Jinja2. The
    # sub-build runs its own find_package(Python3), which can pick an unrelated
    # interpreter (for example a vendor SDK's python in /opt) that lacks those
    # packages. Forward the interpreter the top-level build resolved so the
    # whole tree uses the same one.
    -DPython3_EXECUTABLE=${LIBPEER_PYTHON_EXECUTABLE}
    -DPython3_FIND_STRATEGY=LOCATION
    -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}/dist
    -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include/mbedtls/mbedtls_config.h INPUT_CONTENT)
string(REPLACE "//#define MBEDTLS_SSL_DTLS_SRTP" "#define MBEDTLS_SSL_DTLS_SRTP" MODIFIED_CONTENT ${INPUT_CONTENT})
file(WRITE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include/mbedtls/mbedtls_config.h ${MODIFIED_CONTENT})

ExternalProject_Add(srtp2
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libsrtp
  CMAKE_ARGS
    -DCMAKE_C_FLAGS="-fPIC"
    -DTEST_APPS=off
    -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}/dist
    -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
)

ExternalProject_Add(usrsctp
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/usrsctp
  CMAKE_ARGS
    -DCMAKE_C_FLAGS="-fPIC"
    -Dsctp_build_programs=off
    -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}/dist
    -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
)

endif()  # WIN32

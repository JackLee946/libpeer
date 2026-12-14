project(lib)

file(GLOB SRCS "*.c")

file(GLOB HEADERS "peer.h" "peer_connection.h" "peer_signaling.h")

# Signaling depends on coreHTTP (which bundles llhttp) and coreMQTT. Allow it to
# be switched off so the core P2P stack can be built without those sources.
if(LIBPEER_ENABLE_SIGNALING)
  set(LIBPEER_SIGNALING_SOURCES ${HTTP_SOURCES} ${MQTT_SOURCES} ${MQTT_SERIALIZER_SOURCES})
else()
  set(LIBPEER_SIGNALING_SOURCES "")
  add_definitions(-DDISABLE_PEER_SIGNALING=1)
endif()

if(WIN32)
  # Dependencies are built statically on Windows (deps_windows.cmake forces
  # BUILD_SHARED_LIBS OFF for them), so state this target's type explicitly
  # instead of relying on the global default.
  if(LIBPEER_BUILD_SHARED)
    add_library(peer SHARED ${SRCS} ${LIBPEER_SIGNALING_SOURCES})
  else()
    add_library(peer STATIC ${SRCS} ${LIBPEER_SIGNALING_SOURCES})
  endif()
else()
  add_library(peer
    ${SRCS}
    ${LIBPEER_SIGNALING_SOURCES}
  )
endif()

if(LIBPEER_ENABLE_SIGNALING)
  include_directories(${HTTP_INCLUDE_PUBLIC_DIRS} ${MQTT_INCLUDE_PUBLIC_DIRS})
endif()

if(WIN32)
  # Dependencies are ordinary CMake subprojects on Windows, so link the targets
  # directly and let their usage requirements propagate to dependents.
  target_link_libraries(peer ${DEP_LIBS})
  if(LIBPEER_BUILD_SHARED)
    # peer declares no __declspec(dllexport); export the public symbols so that
    # examples and consumers can link against a DLL build.
    set_target_properties(peer PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
  endif()
else()
  add_dependencies(peer cjson mbedtls usrsctp srtp2)
  target_link_libraries(peer ${DEP_LIBS})
endif()

set_target_properties(peer PROPERTIES PUBLIC_HEADER "${HEADERS}")

# Destinations are relative so that CMAKE_INSTALL_PREFIX (and
# `cmake --install --prefix <dir>`) actually controls the layout.
install(TARGETS peer
  LIBRARY DESTINATION lib
  ARCHIVE DESTINATION lib
  RUNTIME DESTINATION bin
  PUBLIC_HEADER DESTINATION include
)

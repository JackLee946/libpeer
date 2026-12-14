project(examples)

# The generic example connects through the signaling layer, so it cannot be built
# when signaling is disabled (there would be undefined references to
# peer_signaling_connect/loop/disconnect).
if(LIBPEER_ENABLE_SIGNALING)
  add_subdirectory(generic)
else()
  message(STATUS "Skipping generic example: requires LIBPEER_ENABLE_SIGNALING=ON")
endif()

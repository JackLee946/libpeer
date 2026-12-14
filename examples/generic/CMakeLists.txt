project(sample)

file(GLOB SRCS "*.c")

include_directories(${CMAKE_SOURCE_DIR}/src)

add_executable(sample ${SRCS})

if(WIN32)
  # The generic example uses Win32 threads on Windows instead of pthreads.
  target_link_libraries(sample peer)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(sample peer Threads::Threads)
endif()


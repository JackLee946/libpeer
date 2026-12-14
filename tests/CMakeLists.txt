project(tests)

file(GLOB SRCS "*.c")

include_directories(${PROJECT_SOURCE_DIR}/../src)

if(WIN32)
  set(TEST_THREAD_LIBS "")
  # test_peer_connection uses pthreads directly; test_peer_connection_loop is
  # the ported equivalent and runs on every platform.
  list(REMOVE_ITEM SRCS ${CMAKE_CURRENT_SOURCE_DIR}/test_peer_connection.c)
else()
  find_package(Threads REQUIRED)
  set(TEST_THREAD_LIBS Threads::Threads)
endif()

foreach(sourcefile ${SRCS})
  string(REPLACE ".c" "" appname ${sourcefile})
  string(REPLACE "${PROJECT_SOURCE_DIR}/" "" appname ${appname})
  add_executable(${appname} ${sourcefile})
  target_link_libraries(${appname} peer ${TEST_THREAD_LIBS})
endforeach(sourcefile ${SRCS})

if(NOT WIN32)
  target_link_libraries(test_peer_connection cjson)
endif()

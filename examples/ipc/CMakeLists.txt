project(ipc_demo)

# 网络摄像机示例：USB 摄像头 + 麦克风 -> H.264/G.711 -> 浏览器。
#
# 依赖独立的 ffmpeg SDK（含 avdevice/dshow 与 h264_mf 编码器）。
# 用 scripts/build_ffmpeg_sdk.bat 生成，然后配置时传入：
#   -DFFMPEG_SDK=<repo>/third_party/ffmpeg-sdk/x64
#
# 未提供 FFMPEG_SDK 时跳过本示例，而不是让整个构建失败。

if(NOT FFMPEG_SDK)
  set(_guess "${CMAKE_SOURCE_DIR}/third_party/ffmpeg-sdk")
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(_guess "${_guess}/x64")
  else()
    set(_guess "${_guess}/x86")
  endif()
  if(EXISTS "${_guess}/include/libavcodec/avcodec.h")
    set(FFMPEG_SDK "${_guess}")
  endif()
endif()

if(NOT FFMPEG_SDK OR NOT EXISTS "${FFMPEG_SDK}/include/libavcodec/avcodec.h")
  message(STATUS "Skipping ipc demo: ffmpeg SDK not found.")
  message(STATUS "  Build one with scripts/build_ffmpeg_sdk.bat and pass -DFFMPEG_SDK=<path>.")
  return()
endif()

message(STATUS "ipc demo: ffmpeg SDK = ${FFMPEG_SDK}")

file(GLOB IPC_SRCS "*.c")

add_executable(ipc_demo ${IPC_SRCS})

target_include_directories(ipc_demo PRIVATE
  ${CMAKE_SOURCE_DIR}/src
  ${FFMPEG_SDK}/include)

# ffmpeg 的目标文件来自独立构建，它们的 config.h 必须以 SDK 里的那份为准。
target_include_directories(ipc_demo PRIVATE ${FFMPEG_SDK}/include)

set(_fflibs
  ${FFMPEG_SDK}/lib/libavdevice.a
  ${FFMPEG_SDK}/lib/libavformat.a
  ${FFMPEG_SDK}/lib/libavcodec.a
  ${FFMPEG_SDK}/lib/libswscale.a
  ${FFMPEG_SDK}/lib/libswresample.a
  ${FFMPEG_SDK}/lib/libavutil.a)

# 顺序很重要：调用方在依赖方之前。avdevice -> avformat -> avcodec -> ...
find_library(_mf_lib mf HINTS "${CMAKE_SOURCE_DIR}" NO_DEFAULT_PATH)
find_library(_mf_lib2 mf)
find_library(_mfplat_lib mfplat)
find_library(_mfuuid_lib mfuuid)
find_library(_strmiids_lib strmiids)
find_library(_ole32_lib ole32)
find_library(_oleaut_lib oleaut32)
find_library(_uuid_lib uuid)
find_library(_bcrypt_lib bcrypt)
find_library(_ws2_lib ws2_32)
find_library(_user32_lib user32)
find_library(_gdi_lib gdi32)
find_library(_secur32_lib secur32)
find_library(_mpr_lib mpr)

target_link_libraries(ipc_demo
  peer
  ${_fflibs}
  mf mfplat mfuuid strmiids
  ole32 oleaut32 uuid shlwapi
  bcrypt ws2_32 user32 gdi32 secur32 mpr
  vfw32
  winmm
  kernel32)

# 静态链接 ffmpeg 时需要它的 vc 运行时约定与主程序一致。
target_compile_options(ipc_demo PRIVATE /utf-8)

if(BUILD_SHARED_LIBS)
  # peer 是 DLL 时，ipc_demo 需要能找到它。
  add_custom_command(TARGET ipc_demo POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:peer> $<TARGET_FILE_DIR:ipc_demo>)
endif()

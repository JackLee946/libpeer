@echo off
REM ============================================================================
REM build_ffmpeg_sdk.bat —— build ffmpeg SDKs (x64 + x86) for the libpeer IPC demo
REM
REM Produces, inside this repository only:
REM   third_party\ffmpeg-sdk\x64\{include,lib}
REM   third_party\ffmpeg-sdk\x86\{include,lib}
REM   build_ffmpeg\{x64,x86}       (intermediate objects, safe to delete)
REM
REM The ffmpeg source tree is read-only: the build is out-of-tree so nothing is
REM written into the source checkout.
REM
REM Enabled components and why:
REM   avdevice + dshow   capture from a USB camera and microphone on Windows
REM   avformat           dshow is reached through avformat's device layer
REM   swscale            pixel-format conversion before the encoder
REM   swresample         audio to 8 kHz mono s16 before G.711 encoding
REM   h264_mf            Media Foundation H.264 MFT; on Intel GPUs the MFT is
REM                      backed by Quick Sync, so this is hardware encoding
REM
REM h264_qsv is deliberately not used: it needs the oneVPL/libmfx runtime,
REM whereas h264_mf ships with Windows and still reaches QSV.
REM
REM Usage:
REM   scripts\build_ffmpeg_sdk.bat                 build both architectures
REM   scripts\build_ffmpeg_sdk.bat -Arch x64       build one architecture
REM   scripts\build_ffmpeg_sdk.bat -Src E:\ffmpeg  use another source tree
REM   scripts\build_ffmpeg_sdk.bat -HeadersOnly    only stage headers (fast)
REM
REM The default source path can also be set with FFMPEG_SRC.
REM ============================================================================
setlocal EnableDelayedExpansion

set "ROOT_DIR=%~dp0.."
for %%I in ("%ROOT_DIR%") do set "ROOT_DIR=%%~fI"

set "SRCROOT=E:\project\git\TRTC_Windows\third_party\ffmpeg-7.1.1-src"
if defined FFMPEG_SRC set "SRCROOT=%FFMPEG_SRC%"
set "ARCHS=x64 x86"
set "BUILDBASE=%ROOT_DIR%\build_ffmpeg"
set "SDKBASE=%ROOT_DIR%\third_party\ffmpeg-sdk"
set "MSYSBASH=D:\msys64\usr\bin\bash.exe"
set "HEADERS_ONLY=0"
set "PATH_ORIG=%PATH%"

:parse
if "%~1"=="" goto parsed
if /I "%~1"=="-Src"         ( set "SRCROOT=%~2" & shift & shift & goto parse )
if /I "%~1"=="-Arch"        ( set "ARCHS=%~2" & shift & shift & goto parse )
if /I "%~1"=="-HeadersOnly" ( set "HEADERS_ONLY=1" & shift & goto parse )
if /I "%~1"=="-h"           goto usage
if /I "%~1"=="--help"       goto usage
echo Unknown option: %~1
goto usage

:parsed

if not exist "%SRCROOT%\configure" (
  echo ERROR: ffmpeg source not found at "%SRCROOT%".
  echo        Pass -Src ^<path^> or set FFMPEG_SRC.
  goto fail
)

set "VCTOOLS=C:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\VC\Tools\MSVC\14.29.30133"
if not exist "%VCTOOLS%\bin\Hostx64\x64\cl.exe" (
  echo ERROR: MSVC 14.29 tools not found at "%VCTOOLS%".
  goto fail
)
set "WINSDK=C:\Program Files (x86)\Windows Kits\10"
set "SDKVER="
for /f "delims=" %%V in ('dir /b /ad /o-n "%WINSDK%\Include" 2^>nul') do (
  if not defined SDKVER set "SDKVER=%%V"
)
if not defined SDKVER (
  echo ERROR: no Windows 10 SDK found under "%WINSDK%\Include".
  goto fail
)

echo ^>^>^> source : "%SRCROOT%"
echo ^>^>^> sdk    : "%SDKBASE%\{x64,x86}"
echo ^>^>^> sdk ver: %SDKVER%

REM POSIX forms of the source path, needed by the configure script.
for %%I in ("%SRCROOT%") do set "SRC_POSIX=%%~fI"
set "SRC_POSIX=!SRC_POSIX:\=/!"
set "SRC_POSIX=/!SRC_POSIX::=!"

for %%A in (%ARCHS%) do (
  call :build_one %%A
  if errorlevel 1 goto fail
)

echo.
echo ^>^>^> all done
for %%A in (%ARCHS%) do (
  echo     %%A  include: %SDKBASE%\%%A\include
  if "%HEADERS_ONLY%"=="0" echo     %%A  lib    : %SDKBASE%\%%A\lib
)
echo.
echo Configure libpeer with -DFFMPEG_SDK="%SDKBASE%\<arch>" .
endlocal
exit /b 0

REM ---------------------------------------------------------------------------
:build_one
set "ARCH=%~1"
set "BUILDDIR=%BUILDBASE%\%ARCH%"
set "SDKDIR=%SDKBASE%\%ARCH%"

if /I "%ARCH%"=="x64" (
  set "TOOLBIN=Hostx64\x64"
  set "SDKARCH=x64"
) else (
  set "TOOLBIN=Hostx64\x86"
  set "SDKARCH=x86"
)

echo.
echo ^>^>^> [%ARCH%] staging headers into "%SDKDIR%"
if not exist "%SDKDIR%\include" mkdir "%SDKDIR%\include"
if not exist "%SDKDIR%\lib" mkdir "%SDKDIR%\lib"

for %%M in (libavutil libavcodec libavformat libavdevice libswscale libswresample) do (
  if exist "%SRCROOT%\%%M" xcopy /E /I /Y /Q "%SRCROOT%\%%M\*.h" "%SDKDIR%\include\%%M\" >nul 2>&1
)

if "%HEADERS_ONLY%"=="1" (
  REM Headers alone are enough to compile against the API, but avconfig.h and
  REM ffversion.h are generated, so borrow them from any existing build tree.
  call :copy_generated_headers
  echo ^>^>^> [%ARCH%] headers staged (no libraries built^)
  goto :eof
)

if not exist "%MSYSBASH%" (
  echo ERROR: MSYS2 bash not found at "%MSYSBASH%".
  goto :build_failed
)

set "PATH=%VCTOOLS%\bin\%TOOLBIN%;%PATH_ORIG%"
set "INCLUDE=%VCTOOLS%\include;%WINSDK%\Include\%SDKVER%\ucrt;%WINSDK%\Include\%SDKVER%\shared;%WINSDK%\Include\%SDKVER%\um"
set "LIB=%VCTOOLS%\lib\%SDKARCH%;%WINSDK%\Lib\%SDKVER%\ucrt\%SDKARCH%;%WINSDK%\Lib\%SDKVER%\um\%SDKARCH%"

REM MSYS2 needs POSIX-style paths inside the environment block.
set "VS_POSIX=/c/Program Files (x86)/Microsoft Visual Studio/2019/Professional/VC/Tools/MSVC/14.29.30133"
set "SDK_POSIX=/c/Program Files (x86)/Windows Kits/10"
REM Generate a small shell script holding the MSVC environment. cl.exe needs
REM Windows paths (backslash), not the POSIX paths MSYS2 would normally offer:
REM with POSIX paths it cannot find inttypes.h or LIBCMT.lib.
set "ENVSH=%BUILDDIR%\ffenv.sh"
if not exist "%BUILDDIR%" mkdir "%BUILDDIR%"
(
  echo export PATH="/usr/bin:/c/Program Files ^(x86^)/Microsoft Visual Studio/2019/Professional/VC/Tools/MSVC/14.29.30133/bin/!TOOLBIN!:$PATH"
  echo export INCLUDE="%VCTOOLS%\include;%WINSDK%\Include\%SDKVER%\ucrt;%WINSDK%\Include\%SDKVER%\shared;%WINSDK%\Include\%SDKVER%\um"
  echo export LIB="%VCTOOLS%\lib\!SDKARCH!;%WINSDK%\Lib\%SDKVER%\ucrt\!SDKARCH!;%WINSDK%\Lib\%SDKVER%\um\!SDKARCH!"
) > "!ENVSH!"

for %%I in ("%BUILDDIR%") do set "BUILD_POSIX=%%~fI"
set "BUILD_POSIX=!BUILD_POSIX:\=/!"
set "BUILD_POSIX=/!BUILD_POSIX::=!"

if not exist "%BUILDDIR%" mkdir "%BUILDDIR%"

echo ^>^>^> [%ARCH%] configuring
"%MSYSBASH%" -c "source '!ENVSH!'; cd '!BUILD_POSIX!' && '%SRC_POSIX%/configure' --toolchain=msvc --arch=!FFARCH! --target-os=win32 --disable-shared --enable-static --disable-programs --disable-doc --disable-network --disable-avfilter --disable-postproc --disable-autodetect --disable-everything --enable-avdevice --enable-avformat --enable-swscale --enable-swresample --enable-indev=dshow --enable-demuxer=rawvideo --enable-decoder=rawvideo --enable-decoder=mjpeg --enable-encoder=h264_mf --enable-parser=h264 --enable-parser=hevc --enable-decoder=hevc --enable-mediafoundation --enable-protocol=file > configure.log 2>&1; status=$?; /usr/bin/tail -20 configure.log 2>/dev/null || /usr/bin/cat configure.log; exit $status"
if errorlevel 1 goto :build_failed

echo ^>^>^> [%ARCH%] building
"%MSYSBASH%" -c "source '!ENVSH!'; cd '!BUILD_POSIX!' && make -j8 > build.log 2>&1; status=$?; /usr/bin/tail -15 build.log 2>/dev/null || /usr/bin/cat build.log; exit $status"
if errorlevel 1 goto :build_failed

echo ^>^>^> [%ARCH%] installing libraries into "%SDKDIR%\lib"
for %%M in (libavutil libavcodec libavformat libavdevice libswscale libswresample) do (
  if exist "%BUILDDIR%\%%M\%%M.a" copy /Y "%BUILDDIR%\%%M\%%M.a" "%SDKDIR%\lib\" >nul
)
REM Generated headers describe the enabled feature set, so they must come from
REM this architecture's build tree rather than the source tree.
if exist "%BUILDDIR%\config.h" copy /Y "%BUILDDIR%\config.h" "%SDKDIR%\include\" >nul
for %%H in (config_components.h config_avutil.h config_avcodec.h config_avformat.h config_avdevice.h config_swscale.h config_swresample.h) do (
  if exist "%BUILDDIR%\%%H" copy /Y "%BUILDDIR%\%%H" "%SDKDIR%\include\" >nul
)
if exist "%BUILDDIR%\libavutil\avconfig.h" copy /Y "%BUILDDIR%\libavutil\avconfig.h" "%SDKDIR%\include\libavutil\" >nul
if exist "%BUILDDIR%\libavutil\ffversion.h" copy /Y "%BUILDDIR%\libavutil\ffversion.h" "%SDKDIR%\include\libavutil\" >nul

goto :eof

REM Copy generated headers from whichever build tree already exists. Used by the
REM -HeadersOnly path, where no compile happens.
:copy_generated_headers
for %%B in (x64 x86) do (
  if exist "%BUILDBASE%\%%B\libavutil\avconfig.h" (
    if not exist "%SDKDIR%\include\libavutil\avconfig.h" (
      copy /Y "%BUILDBASE%\%%B\libavutil\avconfig.h" "%SDKDIR%\include\libavutil\" >nul
      if exist "%BUILDBASE%\%%B\libavutil\ffversion.h" copy /Y "%BUILDBASE%\%%B\libavutil\ffversion.h" "%SDKDIR%\include\libavutil\" >nul
    )
  )
)
goto :eof

:build_failed
exit /b 1

:usage
echo Usage: scripts\build_ffmpeg_sdk.bat [options]
echo   -Src ^<path^>        ffmpeg source tree (default: TRTC checkout, or FFMPEG_SRC)
echo   -Arch "x64 x86"    architectures to build (default both)
echo   -HeadersOnly       stage headers only, skip configure/make
endlocal
exit /b 1

:fail
echo.
echo BUILD FAILED
endlocal
exit /b 1

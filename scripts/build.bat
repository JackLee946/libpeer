@echo off
setlocal EnableDelayedExpansion

rem Build libpeer on Windows (MSVC / Visual Studio).
rem
rem   build\   CMake build tree (generated files, object files)
rem   out\     deliverables: library, headers, examples and test binaries
rem
rem Both directories are created if missing. out\ is recreated on every run so it
rem never contains stale artifacts from a previous configuration.
rem
rem Usage:
rem   scripts\build.bat                      Release, x64, all targets
rem   scripts\build.bat -Arch Win32          Win32 (x86)
rem   scripts\build.bat -Config Debug
rem   scripts\build.bat -Generator "Visual Studio 16 2019"
rem   scripts\build.bat -NoTests
rem   scripts\build.bat -NoExamples
rem   scripts\build.bat -NoSignaling         peer-to-peer only, no MQTT/HTTP
rem   scripts\build.bat -Clean
rem   scripts\build.bat -Python C:\venv\Scripts\python.exe
rem   scripts\build.bat -D BUILD_SHARED_LIBS=OFF    extra CMake definitions
rem
rem Anything else on the command line is forwarded to CMake unchanged, so
rem "-DBUILD_SHARED_LIBS=OFF" also works. Note that cmd splits its numbered
rem argument expansion on "=", so a -D value is collected from %* instead.
rem
rem Run from a normal command prompt; the Visual Studio generator finds the
rem toolchain by itself, so no vcvarsall.bat is required.

set "ROOT_DIR=%~dp0.."
for %%I in ("%ROOT_DIR%") do set "ROOT_DIR=%%~fI"
set "BUILD_DIR=%ROOT_DIR%\build"
set "OUT_DIR=%ROOT_DIR%\out"

set "CONFIG=Release"
set "ARCH=x64"
set "GENERATOR=Visual Studio 16 2019"
set "ENABLE_TESTS=ON"
set "ENABLE_EXAMPLES=ON"
set "ENABLE_SIGNALING=ON"
set "PYTHON_EXE="
set "CLEAN=0"
set "JOBS="

:parse
if "%~1"=="" goto parsed
rem Note: no parenthesised blocks here. Inside ( ) cmd parses the whole block
rem before executing it, so "%1" and "shift" would not reflect each other.
if /I "%~1"=="-Config"     goto opt_Config
if /I "%~1"=="-Arch"       goto opt_Arch
if /I "%~1"=="-Generator"  goto opt_Generator
if /I "%~1"=="-Python"     goto opt_Python
if /I "%~1"=="-Jobs"       goto opt_Jobs
if /I "%~1"=="-Debug"      goto opt_Debug
if /I "%~1"=="-Release"    goto opt_Release
if /I "%~1"=="-NoTests"    goto opt_NoTests
if /I "%~1"=="-NoExamples" goto opt_NoExamples
if /I "%~1"=="-NoSignaling" goto opt_NoSignaling
if /I "%~1"=="-Clean"      goto opt_Clean
if /I "%~1"=="-h"          goto usage
if /I "%~1"=="--help"      goto usage
if /I "%~1"=="-Help"       goto usage
rem Anything unrecognised is forwarded to CMake. It is taken from %* rather
rem than from the numbered argument, because cmd splits the numbering on "="
rem and would turn -DBUILD_SHARED_LIBS=OFF into two arguments.
goto opt_forward

:opt_forward
set "EXTRA_ARGS=!EXTRA_ARGS! %*"
goto parsed

:opt_Config
set "CONFIG=%~2"
shift & shift & goto parse

:opt_Arch
set "ARCH=%~2"
shift & shift & goto parse

:opt_Generator
set "GENERATOR=%~2"
shift & shift & goto parse

:opt_Python
set "PYTHON_EXE=%~2"
shift & shift & goto parse

:opt_Jobs
set "JOBS=%~2"
shift & shift & goto parse

:opt_Debug
set "CONFIG=Debug"
shift & goto parse

:opt_Release
set "CONFIG=Release"
shift & goto parse

:opt_NoTests
set "ENABLE_TESTS=OFF"
shift & goto parse

:opt_NoExamples
set "ENABLE_EXAMPLES=OFF"
shift & goto parse

:opt_NoSignaling
set "ENABLE_SIGNALING=OFF"
shift & goto parse

:opt_Clean
set "CLEAN=1"
shift & goto parse

:parsed

if "%CLEAN%"=="1" (
  echo ^>^>^> removing "%BUILD_DIR%" and "%OUT_DIR%"
  if exist "%BUILD_DIR%" rmdir /S /Q "%BUILD_DIR%"
  if exist "%OUT_DIR%" rmdir /S /Q "%OUT_DIR%"
)

rem The dependencies are vendored in third_party, so nothing needs fetching.
rem Fail early with a clear message if the tree is incomplete.
for %%D in (mbedtls libsrtp usrsctp cJSON coreHTTP coreMQTT) do (
  if not exist "%ROOT_DIR%\third_party\%%D" (
    echo ERROR: third_party\%%D is missing. >&2
    echo        The dependencies are tracked in this repository; re-checkout or >&2
    echo        copy the tree again. >&2
    goto fail
  )
)

if not exist "%BUILD_DIR%" mkdir "%BUILD_DIR%"
rem Recreate out\ so a previous configuration's files do not linger.
if exist "%OUT_DIR%" rmdir /S /Q "%OUT_DIR%"
mkdir "%OUT_DIR%"

rem mbedtls 4.x generates a few sources at build time (error.c,
rem psa_crypto_driver_wrappers.h, ...) and its generator scripts need the Python
rem packages jsonschema and Jinja2.
rem
rem Use the system interpreter when it already has them, which is the common
rem case. Only when it does not is a virtual environment created inside the
rem repository (<root>\.venv-win) and the packages installed there, so the build
rem stays self-contained without touching the system Python. The "-win" suffix
rem keeps this apart from the POSIX script's .venv-linux, whose layout
rem (bin/python vs Scripts/python.exe) is incompatible.
rem
rem Note: this block deliberately avoids nesting parentheses groups. Inside a
rem ( ) block cmd expands %VAR% when the whole block is parsed, so a variable
rem set earlier in the same block would still be empty here. All reads use !VAR!
rem with delayed expansion instead.
if not "%PYTHON_EXE%"=="" goto python_ready

call :find_base_python
if not defined BASE_PYTHON goto python_missing

rem The interpreter on PATH is already usable as-is.
"!BASE_PYTHON!" -c "import jsonschema, jinja2" >nul 2>&1
if not errorlevel 1 goto python_use_system

set "VENV_DIR=%ROOT_DIR%\.venv-win"
set "VENV_PY=%VENV_DIR%\Scripts\python.exe"

rem Only reuse an existing venv if it has the packages; a partially created
rem environment would fail later.
if not exist "!VENV_PY!" goto python_make_venv
"!VENV_PY!" -c "import jsonschema, jinja2" >nul 2>&1
if not errorlevel 1 goto python_use_venv
echo ^>^>^> discarding unusable virtual environment: "!VENV_DIR!"
rmdir /S /Q "!VENV_DIR!" 2>nul

:python_make_venv
echo ^>^>^> system Python lacks jsonschema/Jinja2; preparing "!VENV_DIR!"
"!BASE_PYTHON!" -m venv "!VENV_DIR!"
if errorlevel 1 goto python_venv_failed
if not exist "!VENV_PY!" goto python_venv_failed
"!VENV_PY!" -m pip --version >nul 2>&1
if errorlevel 1 goto python_venv_failed

echo ^>^>^> installing mbedtls code generation dependencies
"!VENV_PY!" -m pip install --quiet --disable-pip-version-check ^
  "jsonschema>=3.2.0" "Jinja2>=2.10.3"
if errorlevel 1 goto python_pip_failed
"!VENV_PY!" -c "import jsonschema, jinja2" >nul 2>&1
if errorlevel 1 goto python_pip_failed

:python_use_venv
set "PYTHON_EXE=!VENV_PY!"
echo ^>^>^> using virtual environment: "!PYTHON_EXE!"
goto python_ready

:python_use_system
set "PYTHON_EXE=!BASE_PYTHON!"
echo ^>^>^> using system Python: "!PYTHON_EXE!"
goto python_ready

:python_venv_failed
if exist "!VENV_DIR!" rmdir /S /Q "!VENV_DIR!" 2>nul
echo ERROR: cannot create a virtual environment. >&2
echo        Install the packages into the system Python instead: >&2
echo          "!BASE_PYTHON!" -m pip install "jsonschema>=3.2.0" "Jinja2>=2.10.3" >&2
echo        or pass -Python ^<path to an interpreter that already has them^>. >&2
goto python_fail

:python_pip_failed
echo ERROR: failed to install jsonschema/Jinja2 into "!VENV_DIR!". >&2
echo        mbedtls cannot generate sources without them. >&2
goto python_fail

:python_missing
echo ERROR: mbedtls needs Python 3 to generate sources, but none was found. >&2
echo        Install Python 3, or pass -Python ^<path^>. >&2
goto python_fail

:python_fail
endlocal
exit /b 1

:python_ready
set "PYTHON_ARG="
if not "%PYTHON_EXE%"=="" goto python_set_arg
goto python_arg_done

:python_set_arg
echo ^>^>^> using Python: "%PYTHON_EXE%"
rem The path must be quoted inside the -D value: without it cmd splits
rem "C:\Program Files\..." into multiple arguments and CMake receives a
rem truncated interpreter path.
rem LIBPEER_PYTHON_EXECUTABLE is forwarded by the top-level CMakeLists to the
rem mbedtls sub-build. Passing only Python3_EXECUTABLE would let that sub-build
rem run its own discovery and pick a different interpreter.
set PYTHON_ARG=-DLIBPEER_PYTHON_EXECUTABLE="%PYTHON_EXE%"

:python_arg_done

rem CMake refuses to reuse an existing build tree that was configured for a
rem different architecture or generator. Detect that here and drop the stale
rem cache instead of failing with "generator platform ... does not match".
if exist "%BUILD_DIR%\CMakeCache.txt" goto check_cache
goto do_configure

:check_cache
set "CACHED_ARCH="
set "CACHED_GEN="
for /f "tokens=1,* delims==" %%A in ('findstr /B /C:"CMAKE_GENERATOR_PLATFORM:INTERNAL=" "%BUILD_DIR%\CMakeCache.txt" 2^>nul') do set "CACHED_ARCH=%%B"
for /f "tokens=1,* delims==" %%A in ('findstr /B /C:"CMAKE_GENERATOR:INTERNAL=" "%BUILD_DIR%\CMakeCache.txt" 2^>nul') do set "CACHED_GEN=%%B"
if /I not "!CACHED_ARCH!"=="%ARCH%" goto cache_mismatch
if /I not "!CACHED_GEN!"=="%GENERATOR%" goto cache_mismatch
goto do_configure

:cache_mismatch
echo ^>^>^> build tree was configured for "!CACHED_GEN!" / "!CACHED_ARCH!"
echo ^>^>^> reconfiguring for "%GENERATOR%" / "%ARCH%"
rmdir /S /Q "%BUILD_DIR%"
mkdir "%BUILD_DIR%"

:do_configure
echo ^>^>^> configuring (%CONFIG%, %ARCH%)
call :run_configure
if not errorlevel 1 goto do_build

rem A build tree left behind by an interrupted run (or a dependency sub-build in
rem a half-configured state) fails in ways that look like code errors. Retrying
rem once from a clean tree distinguishes the two.
echo ^>^>^> configure failed; retrying once from a clean build tree
rmdir /S /Q "%BUILD_DIR%" 2>nul
mkdir "%BUILD_DIR%"
call :run_configure
if errorlevel 1 goto fail

:do_build
if "%JOBS%"=="" (
  echo ^>^>^> building
  cmake --build "%BUILD_DIR%" --config %CONFIG% --parallel
) else (
  echo ^>^>^> building with %JOBS% jobs
  cmake --build "%BUILD_DIR%" --config %CONFIG% --parallel %JOBS%
)
if errorlevel 1 goto fail

echo ^>^>^> installing to "%OUT_DIR%"
cmake --install "%BUILD_DIR%" --config %CONFIG%
if errorlevel 1 goto fail
rem cmake --install covers install() rules: the library and public headers.
rem Collect the example and test binaries too so out\ is a complete set.
if not exist "%OUT_DIR%\bin" mkdir "%OUT_DIR%\bin"
for /r "%BUILD_DIR%\examples" %%F in (sample.exe ipc_demo.exe) do (
  if exist "%%F" copy /Y "%%F" "%OUT_DIR%\bin\" >nul
)
for /r "%BUILD_DIR%\tests" %%F in (test_*.exe) do (
  if exist "%%F" copy /Y "%%F" "%OUT_DIR%\bin\" >nul
)

echo.
echo ^>^>^> done: "%OUT_DIR%"
if exist "%OUT_DIR%\bin" (
  for %%F in ("%OUT_DIR%\bin\*") do echo     bin\%%~nxF
)
if exist "%OUT_DIR%\lib" (
  for %%F in ("%OUT_DIR%\lib\*") do echo     lib\%%~nxF
)
if exist "%OUT_DIR%\include" (
  for %%F in ("%OUT_DIR%\include\*") do echo     include\%%~nxF
)
endlocal
exit /b 0

:usage
echo Usage: scripts\build.bat [options]
echo   -Config ^<Release^|Debug^>       build configuration (default Release)
echo   -Arch ^<x64^|Win32^>             target architecture (default x64)
echo   -Generator ^<name^>              CMake generator (default "Visual Studio 16 2019")
echo   -Python ^<path^>                 Python interpreter used for mbedtls codegen
echo   -Jobs ^<n^>                       parallel build level
echo   -Debug / -Release              shorthand for -Config
echo   -NoTests / -NoExamples / -NoSignaling
echo   -Clean                         remove build\ and out\ first
echo   -h / -Help                     show this message
endlocal
exit /b 1

rem Find a base interpreter able to create a virtual environment. The python.org
rem launcher ("py") is preferred over PATH entries, which on Windows often
rem resolve to the Microsoft Store stub.
:find_base_python
set "BASE_PYTHON="
for /f "delims=" %%P in ('py -3 -c "import sys; print(sys.executable)" 2^>nul') do (
  if not defined BASE_PYTHON set "BASE_PYTHON=%%P"
)
if not defined BASE_PYTHON (
  for /f "delims=" %%P in ('where python 2^>nul') do (
    if not defined BASE_PYTHON (
      "%%P" -c "import sys" >nul 2>&1
      if not errorlevel 1 set "BASE_PYTHON=%%P"
    )
  )
)
goto :eof

rem Configure step, factored out so it can be retried after clearing the tree.
:run_configure
cmake -S "%ROOT_DIR%" -B "%BUILD_DIR%" ^
  -G "%GENERATOR%" -A "%ARCH%" ^
  -DCMAKE_INSTALL_PREFIX="%OUT_DIR%" ^
  -DENABLE_TESTS=%ENABLE_TESTS% ^
  -DLIBPEER_BUILD_EXAMPLES=%ENABLE_EXAMPLES% ^
  -DLIBPEER_ENABLE_SIGNALING=%ENABLE_SIGNALING% ^
  %PYTHON_ARG% %EXTRA_ARGS%
goto :eof

:fail
echo.
echo BUILD FAILED
endlocal
exit /b 1

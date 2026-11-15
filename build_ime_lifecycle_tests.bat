@echo off
setlocal enabledelayedexpansion
pushd "%~dp0"
for /f "usebackq tokens=*" %%i in (`"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do set "LIFECYCLE_VS=%%i"
if not defined LIFECYCLE_VS (
    echo Visual Studio C++ tools were not found.
    popd
    exit /b 1
)
if not defined OUT_DIR set "OUT_DIR=%~dp0build\ime-lifecycle-tests"
call :build_one amd64 x64
if errorlevel 1 goto failed
call :build_one x86 x86
if errorlevel 1 goto failed
popd
exit /b 0

:build_one
set "LIFECYCLE_OBJ=!OUT_DIR!\ime-lifecycle-%~2"
if not exist "!LIFECYCLE_OBJ!" mkdir "!LIFECYCLE_OBJ!"
call "!LIFECYCLE_VS!\VC\Auxiliary\Build\vcvarsall.bat" %~1 >nul
if errorlevel 1 exit /b 1
cl.exe /nologo /std:c++latest /utf-8 /EHsc /MT /Od /guard:cf /Isrc/core /Isrc/shared /Isrc/ime-dll /Fo"!LIFECYCLE_OBJ!\\" /Fe"!OUT_DIR!\ime_lifecycle_tests_%~2.exe" tests\ime_lifecycle_tests.cpp src\core\rules.cpp src\core\engine.cpp src\core\free_typing.cpp src\core\free_typing_repair.cpp src\core\speller.cpp src\core\fuzzy_input.cpp uuid.lib ole32.lib oleaut32.lib user32.lib advapi32.lib comctl32.lib /link /guard:cf /DYNAMICBASE /NXCOMPAT
if errorlevel 1 exit /b 1
"!OUT_DIR!\ime_lifecycle_tests_%~2.exe"
exit /b !errorlevel!

:failed
popd
exit /b 1

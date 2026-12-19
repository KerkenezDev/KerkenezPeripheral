@echo off

set "PATH=%PATH:"=%"

echo =======================================================
echo Compiling KerkenezRazer (Pure Native Win32)
echo =======================================================

set "VCVARS="

:: Check via vswhere (standard Visual Studio installer locator)
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
    for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
)

:: Fallback check standard installation paths
if not defined VCVARS (
    if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    ) else if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    ) else if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
    ) else if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
    )
)

if not defined VCVARS (
    echo [ERROR] Visual Studio C++ build environment not found!
    pause
    exit /b 1
)

call "%VCVARS%"
echo Compiling Windows Resource Icon...
rc /nologo /fo"%~dp0resource.res" "%~dp0resource.rc"
cl /nologo /O2 /MT /W3 /DNDEBUG /Fe:"%~dp0KerkenezRazer.exe" "%~dp0main.cpp" "%~dp0resource.res" /link /SUBSYSTEM:WINDOWS

if errorlevel 1 (
    echo [ERROR] Compilation failed.
) else (
    echo.
    echo [SUCCESS] KerkenezRazer.exe compiled successfully!
    del "%~dp0main.obj" 2>nul
    del "%~dp0resource.res" 2>nul
)

pause

@echo off
REM Build ledger.exe with MSVC (static CRT, ~250 KB, no runtime dependency).
setlocal
set "ROOT=%~dp0"

if not "%VSCMD_ARG_TGT_ARC%"=="" goto build

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [!] vswhere not found. Run this from a "x64 Native Tools Command Prompt for VS 2022".
  exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" (
  echo [!] Visual Studio with C++ tools not found.
  exit /b 1
)
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul

:build
pushd "%ROOT%"
cl /nologo /std:c++17 /O2 /MT /GS- /EHsc /DNDEBUG /utf-8 ledger.cpp /Fe:ledger.exe /link /OPT:REF /OPT:ICF ws2_32.lib
set RC=%ERRORLEVEL%
popd
if %RC%==0 (echo [ok] built %ROOT%ledger.exe) else (echo [!] build failed)
exit /b %RC%

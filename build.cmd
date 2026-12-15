@echo off
rem Builds GhostbarTAP.dll (C++, runs inside Explorer) and Ghostbar.exe
rem (C#, the tray app). Needs the Visual Studio C++ Build Tools + Windows SDK
rem for the DLL; the exe uses the C# compiler that ships with Windows.
setlocal
cd /d "%~dp0"

set VCVARS=
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%i in (`call "%%VSWHERE%%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
)
if not defined VCVARS (
  echo Could not find the Visual Studio C++ Build Tools.
  exit /b 1
)

if not exist obj mkdir obj
rem Explorer keeps the helper loaded until it restarts. A loaded DLL can't be
rem deleted, but it can be renamed out of the way.
del GhostbarTAP.*.old 2>nul
if exist GhostbarTAP.dll del GhostbarTAP.dll 2>nul
if exist GhostbarTAP.dll ren GhostbarTAP.dll GhostbarTAP.%RANDOM%.old
call "%VCVARS%" >nul 2>&1 || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++20 /permissive- /W3 /DUNICODE /D_UNICODE /LD ^
   /Foobj\ GhostbarTAP.cpp /Fe:GhostbarTAP.dll ^
   /link /DEF:GhostbarTAP.def /IMPLIB:obj\GhostbarTAP.lib ^
   windowsapp.lib user32.lib advapi32.lib ole32.lib oleaut32.lib
if errorlevel 1 exit /b 1

set CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe
if not exist "%CSC%" (
  echo Could not find the 64-bit csc.exe from .NET Framework 4.x.
  exit /b 1
)
rem Same for the tray app: a running Ghostbar.exe can't be overwritten, but it
rem can be renamed, so the build works while Ghostbar is running.
del Ghostbar.*.old 2>nul
if exist Ghostbar.exe del Ghostbar.exe 2>nul
if exist Ghostbar.exe ren Ghostbar.exe Ghostbar.%RANDOM%.old
"%CSC%" /nologo /optimize+ /target:winexe /platform:x64 ^
  /r:System.Windows.Forms.dll /r:System.Drawing.dll ^
  /out:Ghostbar.exe Ghostbar.cs
if errorlevel 1 exit /b 1
echo Built GhostbarTAP.dll and Ghostbar.exe

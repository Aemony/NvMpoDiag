@echo off
rem Builds NvMpoDiag.exe, NvMpoMon.exe and NvMpoConfig.exe into bin, all statically linked 64-bit executables.
setlocal
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "usebackq tokens=*" %%i in (`vswhere.exe -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do set "MSBUILD=%%i"
if not defined MSBUILD (echo Visual Studio with the C++ tools was not found. & exit /b 1)
"%MSBUILD%" "%~dp0NvMpoDiag.sln" /nologo /m /v:minimal /p:Configuration=Release /p:Platform=x64
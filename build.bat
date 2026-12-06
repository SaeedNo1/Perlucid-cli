@echo off
rem Perlucid-cli 构建脚本（MinGW-w64 g++）
setlocal
set GCC=g++
set OUTDIR=%~dp0bin
set INC=-I"%~dp0src\common"
set CXXFLAGS=-std=c++17 -O2 -municode -Wno-unknown-pragmas
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

echo [1/4] perlucid_core.dll ...
%GCC% %CXXFLAGS% -shared -o "%OUTDIR%\perlucid_core.dll" ^
  "%~dp0src\core\uia_engine.cpp" ^
  "%~dp0src\core\cdp_client.cpp" ^
  "%~dp0src\core\mouse.cpp" ^
  "%~dp0src\core\screen.cpp" ^
  "%~dp0src\core\overlay.cpp" ^
  "%~dp0src\core\telluser.cpp" ^
  "%~dp0src\core\pipe_server.cpp" ^
  "%~dp0src\core\svc_install.cpp" ^
  "%~dp0src\core\core.def" ^
  %INC% -lole32 -loleaut32 -luuid -luser32 -lgdi32 -lgdiplus -ladvapi32 -lshell32 -lntdll -lws2_32 || exit /b 1

echo [2/4] perlucid_engine.exe ...
%GCC% %CXXFLAGS% -Wl,--subsystem,windows -o "%OUTDIR%\perlucid_engine.exe" "%~dp0src\engine\engine.cpp" -lole32 -luser32 || exit /b 1

echo [3/4] perlucid.exe ...
%GCC% %CXXFLAGS% -o "%OUTDIR%\perlucid.exe" "%~dp0src\cli\cli.cpp" "%~dp0src\cli\record.cpp" %INC% -luser32 -lgdi32 -ladvapi32 -lshell32 -lws2_32 -ldwmapi -lgdiplus || exit /b 1

echo [4/4] remote\perlucid_remote.exe ...
if not exist "%OUTDIR%\remote" mkdir "%OUTDIR%\remote"
%GCC% %CXXFLAGS% -Wl,--subsystem,windows -o "%OUTDIR%\remote\perlucid_remote.exe" "%~dp0src\remote\remote.cpp" ^
  %INC% -luser32 -lgdi32 -ladvapi32 -lshell32 -lws2_32 || exit /b 1

rem --- mods（可选）：有源码就顺手编译，缺源码不报错 ---
if exist "%~dp0bin\mods\qq\qqmod.cpp" (
  echo [mod] mods\qq\qqmod.dll ...
  %GCC% %CXXFLAGS% -shared -o "%OUTDIR%\mods\qq\qqmod.dll" "%~dp0bin\mods\qq\qqmod.cpp" %INC% -luser32 || exit /b 1
)
echo.
echo Build OK -^> %OUTDIR%
endlocal

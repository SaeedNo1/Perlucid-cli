@echo off
rem EasyGUI-cli 构建脚本（MinGW-w64 g++）
setlocal
set GCC=g++
set OUTDIR=%~dp0bin
set INC=-I"%~dp0src\common"
set CXXFLAGS=-std=c++17 -O2 -municode -Wno-unknown-pragmas
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

echo [1/5] easygui_core.dll ...
%GCC% %CXXFLAGS% -shared -o "%OUTDIR%\easygui_core.dll" ^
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

echo [2/5] easygui_engine.exe ...
%GCC% %CXXFLAGS% -Wl,--subsystem,windows -o "%OUTDIR%\easygui_engine.exe" "%~dp0src\engine\engine.cpp" -lole32 -luser32 || exit /b 1

echo [3/5] easygui_svc.exe ...
%GCC% %CXXFLAGS% -o "%OUTDIR%\easygui_svc.exe" "%~dp0src\svc\svc.cpp" -ladvapi32 -lwtsapi32 -luser32 || exit /b 1

echo [4/5] easygui.exe ...
%GCC% %CXXFLAGS% -o "%OUTDIR%\easygui.exe" "%~dp0src\cli\cli.cpp" "%~dp0src\cli\record.cpp" %INC% -luser32 -lgdi32 -ladvapi32 -lshell32 -lws2_32 -ldwmapi -lgdiplus || exit /b 1

echo [5/5] remote\easygui_remote.exe ...
if not exist "%OUTDIR%\remote" mkdir "%OUTDIR%\remote"
%GCC% %CXXFLAGS% -Wl,--subsystem,windows -o "%OUTDIR%\remote\easygui_remote.exe" "%~dp0src\remote\remote.cpp" ^
  %INC% -luser32 -lgdi32 -ladvapi32 -lshell32 -lws2_32 || exit /b 1
echo.
echo Build OK -^> %OUTDIR%
endlocal

@echo off
chcp 65001 >nul
setlocal EnableExtensions

cd /d "%~dp0"

echo ============================================================
echo   本地 Debug 开发循环（增量编译 + 启动，不打包、不提交 git）
echo ============================================================
echo.

set "QT=C:\Qt\6.8.3\msvc2022_64"
set "DBG=build-gui\Debug"
set "JOBS=8"

echo [0/3] 关闭上次遗留的 Debug 程序（否则链接器写不进 CSDStudio.exe，报 LNK1168）...
powershell -NoProfile -Command "& {$p = Get-CimInstance Win32_Process -Filter 'name=''CSDStudio.exe''' | Where-Object { $_.ExecutablePath -like '*build-gui\Debug\CSDStudio.exe' }; foreach ($x in $p) { Stop-Process -Id $x.ProcessId -Force -ErrorAction SilentlyContinue; Write-Host ('  已关闭旧进程 PID ' + $x.ProcessId) }}"

echo [1/3] 增量编译 Debug 版（只编主程序 + helper，改哪个编哪个）...
cmake --build build-gui --config Debug --target CSDStudio csd2csb310_helper --parallel %JOBS%
if errorlevel 1 (
  echo.
  echo 编译失败，请看上面的错误。
  pause
  exit /b 1
)

echo.
echo [2/3] 部署 Qt Debug 运行库（每次覆盖，确保版本一致）...
if not exist "%DBG%" mkdir "%DBG%"
for %%D in (Qt6Cored Qt6Guid Qt6Widgetsd Qt6Networkd Qt6Svgd Qt6SvgWidgetsd Qt6Xmld) do (
  copy /Y "%QT%\bin\%%D.dll" "%DBG%\" >nul
)
if not exist "%DBG%\platforms" mkdir "%DBG%\platforms"
copy /Y "%QT%\plugins\platforms\qwindowsd.dll" "%DBG%\platforms\" >nul
if not exist "%DBG%\csd2csb" mkdir "%DBG%\csd2csb"
copy /Y "build-gui\csd2csb\Debug\csd2csb310_helper.exe" "%DBG%\csd2csb\" >nul

echo.
echo [3/3] 启动 CSDStudio（Debug）...
start "" "%DBG%\CSDStudio.exe"

echo.
echo 已启动。要重新看效果：改完代码，再双击本文件即可（增量编译，很快）。
pause

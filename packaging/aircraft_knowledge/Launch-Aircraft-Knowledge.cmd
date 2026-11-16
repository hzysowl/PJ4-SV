@echo off
setlocal
set "APP=%~dp0..\bin\PlotJuggler4.exe"
set "LAYOUT=%~dp0..\share\aircraft-knowledge\default-layout.pj4.xml"
set "PLUGINS=%~dp0..\lib\plotjuggler\plugins"
if not exist "%APP%" (
  echo PlotJuggler4.exe not found beside this launcher.
  pause
  exit /b 1
)
if not exist "%LAYOUT%" (
  echo Aircraft knowledge default layout not found.
  pause
  exit /b 1
)
if not exist "%PLUGINS%" (
  echo Aircraft knowledge plugins not found.
  pause
  exit /b 1
)
rem PlotJuggler only restores a workspace after at least one source exists.
rem The built-in deterministic test source keeps the trial entry self-contained.
start "" "%APP%" --plugin-dir "%PLUGINS%" --test-data --layout "%LAYOUT%"

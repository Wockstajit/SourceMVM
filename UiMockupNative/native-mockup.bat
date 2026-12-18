@echo off
setlocal
rem ---------------------------------------------------------------------------
rem  SOURCE:MVM -- CS2 native UI mockup
rem
rem  Double-click to run the native UI's C++ in the browser. Saving a UI source
rem  file rebuilds the WebAssembly; reload the page to see it.
rem
rem  Needs Node.js and Emscripten (emsdk in %USERPROFILE%\emsdk, or set
rem  SOURCEMVM_EMSDK). The fonts are read from the CS2 install. Optional first
rem  argument overrides the port: native-mockup.bat 9000
rem ---------------------------------------------------------------------------

pushd "%~dp0"
title SOURCE:MVM native UI mockup

set "PORT=%~1"
if "%PORT%"=="" set "PORT=8826"

where node >nul 2>nul
if errorlevel 1 (
  echo  [X] Node.js was not found on PATH.
  echo      Install it from https://nodejs.org and run this again.
  echo.
  pause & popd & exit /b 1
)

call node ..\Automation\ui\preview.mjs native --port %PORT% --open
if errorlevel 1 pause

popd
endlocal

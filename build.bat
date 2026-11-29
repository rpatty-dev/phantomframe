@echo off
rem Builds build\PhantomFrame.exe and build\PhantomFrame-Setup.exe with MinGW-w64 (g++, windres).
cd /d "%~dp0"
if not exist build mkdir build
rem 1. shaders: src\shaders.hlsl -> build\shaders.h (bytecode, so the app never loads the HLSL compiler)
g++ -O2 tools\gen_shaders.cpp -o build\gen_shaders.exe -ld3dcompiler || exit /b 1
build\gen_shaders.exe || exit /b 1
rem 2. app
windres -I src res\app.rc -O coff -o build\app.res || exit /b 1
g++ -O2 -std=c++17 -municode -mwindows -static -s -I build src\phantomframe.cpp build\app.res -o build\PhantomFrame.exe ^
  -ld3d11 -ldxgi -lmfplat -lmf -lmfreadwrite -lmfuuid -lole32 -loleaut32 -luuid -lwinmm -lavrt -lshell32 ^
  -ld2d1 -ldwrite -lurlmon || exit /b 1
rem 3. installer (embeds the app)
windres -I src res\installer.rc -O coff -o build\installer.res || exit /b 1
g++ -O2 -std=c++17 -municode -mwindows -static -s src\installer.cpp build\installer.res -o build\PhantomFrame-Setup.exe ^
  -ld2d1 -ldwrite -ldwmapi -lole32 -luuid -lshell32 -ladvapi32 || exit /b 1
echo Built build\PhantomFrame.exe and build\PhantomFrame-Setup.exe

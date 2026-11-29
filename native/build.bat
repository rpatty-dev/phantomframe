@echo off
rem Builds build\PhantomFrame.exe and build\PhantomFrame-Setup.exe (MinGW-w64 g++ / windres)
cd /d "%~dp0"
if not exist build mkdir build
windres app.rc -O coff -o build\app.res || exit /b 1
g++ -O2 -std=c++17 -municode -mwindows -static -s phantomframe.cpp build\app.res -o build\PhantomFrame.exe ^
  -ld3d11 -ldxgi -ld3dcompiler -lmfplat -lmf -lmfreadwrite -lmfuuid -lole32 -loleaut32 -luuid -lwinmm -lavrt -lshell32 ^
  -ld2d1 -ldwrite -lurlmon || exit /b 1
windres installer.rc -O coff -o build\installer.res || exit /b 1
g++ -O2 -std=c++17 -municode -mwindows -static -s installer.cpp build\installer.res -o build\PhantomFrame-Setup.exe ^
  -ld2d1 -ldwrite -ldwmapi -lole32 -luuid -lshell32 -ladvapi32 || exit /b 1
echo Built build\PhantomFrame.exe and build\PhantomFrame-Setup.exe

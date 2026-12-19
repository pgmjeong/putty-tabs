@echo off
rem PuTTY 0.85 (수정본) 빌드 - MinGW
rem   빌드 폴더: 이 폴더 바깥의 ..\build
rem   결과물:    ..\dist\putty.exe
setlocal
set PATH=D:\Tools\mingw64\bin;%PATH%
set SRC=%~dp0
if "%SRC:~-1%"=="\" set SRC=%SRC:~0,-1%
set OUT=%SRC%\..\build
set DIST=%SRC%\..\dist

if not exist "%OUT%\build.ninja" (
    cmake -G Ninja -S "%SRC%" -B "%OUT%" -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static
    if errorlevel 1 goto :fail
)
cmake --build "%OUT%" --target putty
if errorlevel 1 goto :fail

if not exist "%DIST%" mkdir "%DIST%"
copy /y "%OUT%\putty.exe" "%DIST%\putty.exe" >nul
if errorlevel 1 (
    echo dist\putty.exe 를 덮어쓰지 못했습니다. 실행 중인 putty 를 닫고 다시 하세요.
    goto :fail
)
echo.
echo 빌드 완료: %DIST%\putty.exe
exit /b 0

:fail
echo.
echo 빌드 실패
exit /b 1

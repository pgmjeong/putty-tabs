@echo off
rem PuTTY 0.85 (수정본) 빌드 - Visual Studio 2022
rem   빌드 폴더: 이 폴더 바깥의 ..\build-vs
rem   결과물:    ..\dist\putty.exe
rem   C 런타임을 실행 파일에 넣으므로(/MT) 다른 PC에 따로 설치할 것이 없다.
setlocal
set SRC=%~dp0
if "%SRC:~-1%"=="\" set SRC=%SRC:~0,-1%
set OUT=%SRC%\..\build-vs
set DIST=%SRC%\..\dist

if not exist "%OUT%\CMakeCache.txt" (
    cmake -G "Visual Studio 17 2022" -A x64 -S "%SRC%" -B "%OUT%" -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
    if errorlevel 1 goto :fail
)
cmake --build "%OUT%" --config Release --target putty
if errorlevel 1 goto :fail

if not exist "%DIST%" mkdir "%DIST%"
copy /y "%OUT%\Release\putty.exe" "%DIST%\putty.exe" >nul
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

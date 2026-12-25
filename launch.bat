@echo off
setlocal
set "PROJECT_DIR=%~dp0"
pushd "%PROJECT_DIR%" || (
    echo [ERROR] Could not open the project directory.
    pause
    exit /b 1
)

if not defined ALLOY_PYTHON_EXE goto find_python
call :try_python "%ALLOY_PYTHON_EXE%"
if defined PYTHON_EXE goto python_found

:find_python
call :try_python "%PROJECT_DIR%.venv\Scripts\python.exe"
if defined PYTHON_EXE goto python_found
call :try_python "%PROJECT_DIR%..\.venv\Scripts\python.exe"
if defined PYTHON_EXE goto python_found

for /f "delims=" %%P in ('python -c "import sys; print(sys.executable)" 2^>nul') do call :try_python "%%P"
if defined PYTHON_EXE goto python_found
for /f "delims=" %%P in ('py -3 -c "import sys; print(sys.executable)" 2^>nul') do call :try_python "%%P"
if defined PYTHON_EXE goto python_found

echo [ERROR] No Python interpreter with customtkinter and Pillow was found.
echo Install the GUI dependencies with:
echo   python -m pip install -r requirements.txt
echo Or set ALLOY_PYTHON_EXE to the path of the Python executable to use.
popd
pause
exit /b 1

:python_found
echo Using Python: "%PYTHON_EXE%"
where cmake >nul 2>nul
if errorlevel 1 (
    echo [ERROR] CMake was not found on PATH. Install CMake and reopen this window.
    popd
    pause
    exit /b 1
)

echo.
echo Configuring CMake and checking dependencies...
cmake -S "%PROJECT_DIR%." -B "%PROJECT_DIR%build" -DPython_EXECUTABLE="%PYTHON_EXE%"
if errorlevel 1 goto build_failed

echo.
echo Building the C++ calculation module...
cmake --build "%PROJECT_DIR%build" --config Release --target _alloy_native --parallel
if errorlevel 1 goto build_failed

echo.
if /i "%~1"=="--build-only" (
    echo Native module built successfully.
    popd
    exit /b 0
)

echo Starting Alloy Calculator...
"%PYTHON_EXE%" launch.py
set "EXIT_CODE=%ERRORLEVEL%"
popd
if not "%EXIT_CODE%"=="0" (
    echo.
    echo [ERROR] The application exited with code %EXIT_CODE%.
    pause
)
exit /b %EXIT_CODE%

:build_failed
echo.
echo [ERROR] CMake configuration or build failed.
echo Check that a C++ build toolchain and Git are installed and that
echo CMake can access the internet to download HiGHS and pybind11.
popd
pause
exit /b 1

:try_python
if not exist "%~1" exit /b 0
"%~1" -c "import customtkinter, PIL" >nul 2>nul
if errorlevel 1 exit /b 0
set "PYTHON_EXE=%~1"
exit /b 0

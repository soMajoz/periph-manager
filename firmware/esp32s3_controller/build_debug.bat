@echo off
setlocal

set IDF_PATH=C:\Espressif\esp-idf-v5.5.5-clean
set IDF_PYTHON_ENV_PATH=C:\Users\gagar\.espressif\python_env\idf5.5_py3.10_env
set PATH=%IDF_PYTHON_ENV_PATH%\Scripts;%IDF_PATH%\tools;C:\Users\gagar\.espressif\tools\ninja\1.12.1;C:\Users\gagar\.espressif\tools\cmake\3.30.2\bin;C:\Users\gagar\.espressif\tools\xtensa-esp-elf\esp-14.2.0_20241119\xtensa-esp-elf\bin;%PATH%

cd /d E:\PycharmProjects\periph_manager\firmware\esp32s3_controller
python %IDF_PATH%\tools\idf.py build > build_out.txt 2>&1
if %ERRORLEVEL% == 0 (
    echo BUILD_OK >> build_out.txt
) else (
    echo BUILD_FAIL >> build_out.txt
)
endlocal

@echo off
set MSYSTEM=
set MSYS=
set TERM=
set IDF_PYTHON_ENV_PATH=C:\Users\XWS13\.espressif\python_env\idf6.0_py3.12_env
set ESP_IDF_VERSION=6.0.1
set PATH=C:\Espressif\tools\cmake\4.0.3\bin;C:\Espressif\tools\ninja\1.12.1;C:\Espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin;%PATH%
cd /d C:\Users\XWS13\main_project\main_project-fen
C:\Users\XWS13\.espressif\python_env\idf6.0_py3.12_env\Scripts\python.exe C:\esp\v6.0.1\esp-idf\tools\idf.py fullclean
C:\Users\XWS13\.espressif\python_env\idf6.0_py3.12_env\Scripts\python.exe C:\esp\v6.0.1\esp-idf\tools\idf.py build

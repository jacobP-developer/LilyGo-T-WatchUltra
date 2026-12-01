@echo off
set MSYSTEM=
set IDF_PATH=C:\Espressif\frameworks\esp-idf-v5.5.5
set IDF_PYTHON_ENV_PATH=C:\Espressif\python_env\idf5.5_py3.11_env
set PATH=%IDF_PYTHON_ENV_PATH%\Scripts;C:\Espressif\tools\ninja\1.12.1;C:\Espressif\tools\cmake\3.30.2\bin;C:\Espressif\tools\xtensa-esp-elf\esp-14.2.0_20260121\xtensa-esp-elf\bin;C:\Espressif\tools\ccache\4.10.2;C:\Espressif\tools\idf-git\2.44.0\cmd;%PATH%
cd /d C:\M4NT1S\Watch-Ultra
if "%~1"=="" (python %IDF_PATH%\tools\idf.py build) else (python %IDF_PATH%\tools\idf.py %*)

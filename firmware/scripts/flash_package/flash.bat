@echo off
chcp 65001 >nul
title Hyperspectra Sensor Firmware Flasher

echo.
echo  ======================================
echo   Hyperspectra Sensor - 固件烧录工具
echo  ======================================
echo.

REM --- Check Python ---
python --version >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] 未找到 Python！请从 https://python.org 下载安装
    echo         安装时请勾选 "Add Python to PATH"
    pause
    exit /b 1
)
echo [OK] Python 已检测到

REM --- Check / install esptool ---
python -c "import esptool" >nul 2>&1
if %errorlevel% neq 0 (
    echo [INFO] 正在安装 esptool ...
    pip install esptool >nul 2>&1
    if %errorlevel% neq 0 (
        echo [ERROR] esptool 安装失败！请手动运行: pip install esptool
        pause
        exit /b 1
    )
    echo [OK] esptool 安装成功
) else (
    echo [OK] esptool 已安装
)

REM --- Prompt for COM port ---
set /p PORT="请输入开发板端口号 (如 COM5): "
if "%PORT%"=="" (
    echo [ERROR] 端口号不能为空
    pause
    exit /b 1
)

echo.
echo 正在烧录 %PORT% @ 115200 baud ...
echo.

python -m esptool --chip esp32s3 -p %PORT% --baud 115200 ^
    write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 hyperspectra_sensor.bin

if %errorlevel% equ 0 (
    echo.
    echo  ======================================
    echo   烧录成功！请重启开发板
    echo  ======================================
) else (
    echo.
    echo  [ERROR] 烧录失败，请检查：
    echo   1. 端口号是否正确（设备管理器查看）
    echo   2. USB 线是否连接
    echo   3. 开发板是否上电
)
echo.
pause

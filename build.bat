@echo off
setlocal
if not exist dist mkdir dist
g++ -std=c++17 -O2 -Wall -shared -static -static-libgcc -static-libstdc++ src\AgyUsagePlugin.cpp -o dist\AgyUsage.dll
if %errorlevel% neq 0 (
    echo Build failed!
    exit /b %errorlevel%
)
echo Build succeeded: dist\AgyUsage.dll

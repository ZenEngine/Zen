@echo off
call "%~dp0Engine\Binaries\tools\Sharpmake.Application.exe" /sources('Engine/Zen.Main.sharpmake.cs') /generateDebugSolution()
pause
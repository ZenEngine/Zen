@echo off
set local

call Binaries\Sharpmake\Windows\Sharpmake.Application.exe /sources('Engine/Zen.Main.sharpmake.cs') /outputdir('Intermediate')

pause
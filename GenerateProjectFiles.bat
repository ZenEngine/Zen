@echo off
set local

call %~dp0Enginr\Binaries\dotnet\Sharpmake.Application.exe /sources('Engine/Zen.Main.sharpmake.cs')
pause
@echo off

%~dp0Engine\binaries\tools\ZenDependencies.exe install "%~dp0ZenDeps.json" --platform Windows

REM ZenDependencies は Slang を Thirdparty\Slang へ展開するだけ。シェーダビルドが参照する
REM binaries\tools には slangc.exe が置かれないため、ツール群(slangc.exe + 依存DLL・ロケール)を
REM ここへコピーする。これが無いとクリーンなチェックアウト(CI)で slangc が見つからずシェーダビルドが失敗する。
xcopy /Y /E /I "%~dp0Engine\Thirdparty\Slang\bin" "%~dp0Engine\binaries\tools"

dotnet publish "%~dp0Engine\Tools\Sharpmake\Sharpmake.Application\Sharpmake.Application.csproj" -c Release -r win-x64 -o "%~dp0Engine\binaries\tools"
dotnet publish "%~dp0Engine\Tools\ZenDependencies\ZenDependencies.csproj" -c Release -r win-x64 --self-contained false /p:PublishSingleFile=true /p:UseAppHost=true -o "%~dp0Engine\binaries\tools"

pause

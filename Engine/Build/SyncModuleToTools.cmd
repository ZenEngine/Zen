@echo off
rem Sync a module DLL (+pdb) into binaries/tools. Called from the post-build event of every Debug
rem module DLL (Zen.CommonProject.ConfigureBinaryArtifacts). The module build is the source of truth,
rem so tools never goes stale when only a module is rebuilt (no host tool relink required).
rem
rem   SyncModuleToTools.cmd <srcDir> <dstDir> <file> [<file> ...]
rem
rem robocopy skips files with identical size+timestamp (destination is not opened). If the file differs
rem but cannot be replaced, the destination is loaded by a process (editor P/Invoke). Windows allows
rem renaming a loaded DLL, so the old image is parked as *.stale-N and the new file is copied in place;
rem the running process keeps its old image until restart. Parked files are cleaned on the next sync.
rem
rem ASCII only: cmd parses this file with the system code page.
setlocal
set "SRC=%~1"
set "DST=%~2"
if "%SRC%"=="" exit /b 1
if "%DST%"=="" exit /b 1
if not exist "%DST%" mkdir "%DST%"
shift
shift
:next
if "%~1"=="" exit /b 0
set "FILE=%~1"
shift
if not exist "%SRC%\%FILE%" goto next
del /q "%DST%\%FILE%.stale-*" >nul 2>&1
robocopy "%SRC%" "%DST%" "%FILE%" /R:0 /W:0 /NJH /NJS /NDL /NP >nul
if errorlevel 8 goto locked
goto next

:locked
ren "%DST%\%FILE%" "%FILE%.stale-%RANDOM%" >nul 2>&1
if errorlevel 1 (
    echo SyncModuleToTools: cannot update %DST%\%FILE% ^(locked^)
    exit /b 1
)
robocopy "%SRC%" "%DST%" "%FILE%" /R:0 /W:0 /NJH /NJS /NDL /NP >nul
if errorlevel 8 (
    echo SyncModuleToTools: cannot update %DST%\%FILE%
    exit /b 1
)
echo SyncModuleToTools: %FILE% was loaded by a process; old image parked, new file copied ^(restart to pick it up^)
goto next

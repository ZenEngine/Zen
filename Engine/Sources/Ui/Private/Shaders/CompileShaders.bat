@echo off
rem Compile ImGui shaders to DXIL headers. Run manually after editing ImGui.hlsl.
rem DXC is the one in the repository (Engine/binaries/tools, placed by Setup) so the result does not depend on the installed Windows SDK.
setlocal
set DXC="%~dp0..\..\..\..\binaries\tools\dxc.exe"
if not exist %DXC% (
	echo dxc.exe not found: %DXC% 1>&2
	echo Run Setup to place the engine tools first. 1>&2
	exit /b 1
)
%DXC% -T vs_6_6 -E VsMain -Fh "%~dp0ImGuiVS.h" -Vn g_ImGuiVS "%~dp0ImGui.hlsl" || exit /b 1
%DXC% -T ps_6_6 -E PsMain -Fh "%~dp0ImGuiPS.h" -Vn g_ImGuiPS "%~dp0ImGui.hlsl" || exit /b 1
%DXC% -T vs_6_6 -E VsMain -Fh "%~dp0ZenUiVS.h" -Vn g_ZenUiVS "%~dp0ZenUi.hlsl" || exit /b 1
%DXC% -T ps_6_6 -E PsMain -Fh "%~dp0ZenUiPS.h" -Vn g_ZenUiPS "%~dp0ZenUi.hlsl" || exit /b 1
endlocal

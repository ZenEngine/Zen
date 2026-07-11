@echo off
rem Compile ImGui shaders to DXIL headers. Run manually after editing ImGui.hlsl.
setlocal
set DXC="C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe"
%DXC% -T vs_6_6 -E VsMain -Fh "%~dp0ImGuiVS.h" -Vn g_ImGuiVS "%~dp0ImGui.hlsl"
%DXC% -T ps_6_6 -E PsMain -Fh "%~dp0ImGuiPS.h" -Vn g_ImGuiPS "%~dp0ImGui.hlsl"
%DXC% -T vs_6_6 -E VsMain -Fh "%~dp0ZenUiVS.h" -Vn g_ZenUiVS "%~dp0ZenUi.hlsl"
%DXC% -T ps_6_6 -E PsMain -Fh "%~dp0ZenUiPS.h" -Vn g_ZenUiPS "%~dp0ZenUi.hlsl"
endlocal

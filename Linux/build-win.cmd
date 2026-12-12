@echo off
rem build-win.cmd - the Linux engine's layer built for Windows from the same code, to test it on this PC's own card:
rem out-win\mfgsm_vk.dll + its manifest (an explicit layer: VK_ADD_LAYER_PATH=out-win, VK_INSTANCE_LAYERS=
rem VK_LAYER_MFGSM_frame_generation), and the Vulkan stand-in game out-win\vkgame.exe. The shaders are made first
rem (tools\build_spirv.py, from Engine\msm_fg.h). Not part of the Linux product.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set VH=%~dp0third_party\vh\Vulkan-Headers-vulkan-sdk-1.4.363.0\include
if not exist out-win mkdir out-win
"C:\dev\ARMO\ARMO\ai learning\work\venv\Scripts\python.exe" -I tools\build_spirv.py third_party\dxc\bin\x64\dxc.exe ..\Engine\msm_fg.h engine\spirv >nul || exit /b 1
"C:\dev\ARMO\ARMO\ai learning\work\venv\Scripts\python.exe" -I tools\build_tri_spirv.py third_party\dxc\bin\x64\dxc.exe ..\Engine\msm_tri.h engine\spirv >nul || exit /b 1
cl /nologo /O2 /EHsc /std:c++17 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /LD /I "%VH%" /I engine engine\layer.cpp /Fo:out-win\ /Fe:out-win\mfgsm_vk.dll /link user32.lib || exit /b 1
cl /nologo /O2 /EHsc /std:c++17 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /I "%VH%" tests\vkgame.cpp /Fo:out-win\ /Fe:out-win\vkgame.exe || exit /b 1
copy /y engine\VkLayer_mfgsm_windows.json out-win\VkLayer_mfgsm.json >nul
del /q out-win\*.obj out-win\*.exp out-win\*.lib 2>nul
exit /b 0

@echo off
rem build-win.cmd - the Linux engine's layer built for Windows from the same code, to test it on this PC's own card:
rem out-win\mfgsm_vk.dll + its manifest (an explicit layer: VK_ADD_LAYER_PATH=out-win, VK_INSTANCE_LAYERS=
rem VK_LAYER_MFGSM_frame_generation), the Vulkan stand-in game out-win\vkgame.exe, and SMFG alone, out-win\vkbench.exe (1.1.5: the
rem same frames as Engine\tests\msmbench.exe's, and what they cost). The shaders are made first (tools\build_spirv.py, from
rem Engine\msm_fg.h; SMAI's: tools\build_smai_spirv.py). SMAI's networks: MFGSM_AI=<folder>, or ai\ beside the layer. Not part of the Linux
rem product.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set VH=%~dp0third_party\vh\Vulkan-Headers-vulkan-sdk-1.4.363.0\include
if not exist out-win mkdir out-win
rem (Python of the training's folder - moved there from "ai learning\work" - or the PC's own.)
set PY=%~dp0..\ai learning\venv\Scripts\python.exe
if not exist "%PY%" set PY=python
"%PY%" -I tools\build_spirv.py third_party\dxc\bin\x64\dxc.exe ..\Engine\msm_fg.h engine\spirv >nul || exit /b 1
"%PY%" -I tools\build_smai_spirv.py third_party\dxc\bin\x64\dxc.exe engine\smai_vk.hlsl ..\Engine\msm_ai12.h engine\spirv >nul || exit /b 1
"%PY%" -I tools\build_small_spirv.py "%~dp0third_party\dxc\bin\x64\dxc.exe" engine\small_vk.hlsl engine\spirv >nul || exit /b 1
"%PY%" -I tools\build_tri_spirv.py third_party\dxc\bin\x64\dxc.exe ..\Engine\msm_tri.h engine\spirv >nul || exit /b 1
cl /nologo /O2 /EHsc /std:c++17 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /LD /I "%VH%" /I engine engine\layer.cpp /Fo:out-win\ /Fe:out-win\mfgsm_vk.dll /link user32.lib || exit /b 1
cl /nologo /O2 /EHsc /std:c++17 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /I "%VH%" tests\vkgame.cpp /Fo:out-win\ /Fe:out-win\vkgame.exe || exit /b 1
cl /nologo /O2 /EHsc /std:c++17 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /I "%VH%" tests\vkbench.cpp /Fo:out-win\ /Fe:out-win\vkbench.exe || exit /b 1
copy /y engine\VkLayer_mfgsm_windows.json out-win\VkLayer_mfgsm.json >nul
del /q out-win\*.obj out-win\*.exp out-win\*.lib 2>nul
exit /b 0

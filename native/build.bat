@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%TEMP%\fbx_build" mkdir "%TEMP%\fbx_build"
cl /nologo /O2 /EHsc /std:c++17 /MT /W3 /D_CRT_SECURE_NO_WARNINGS /Fo:"%TEMP%\fbx_build\\" /Fe:"%TEMP%\fbx_build\FBXViewer.exe" "%~dp0main.cpp" "%~dp0fbx_scene.cpp" /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib opengl32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib dwmapi.lib
if %ERRORLEVEL% NEQ 0 exit /b %ERRORLEVEL%
copy /Y "%TEMP%\fbx_build\FBXViewer.exe" "%~dp0FBXViewer.exe"
echo Built "%~dp0FBXViewer.exe"

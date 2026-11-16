@echo off
rem 编译 spike_dtm_verify.c（与 dtm_swdtm 的 build_test.bat 保持同样的编译参数）
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
cl /nologo /MD /W3 /O2 /utf-8 /DNDEBUG /DWIN32 /DBC_NOMDLENV /DBCGEOM_EXPORTS /D_VISCXX /DDTMSTATICLIB /D_CRT_SECURE_NO_DEPRECATE /D_CRT_NONSTDC_NO_DEPRECATE /I "D:\FreeCadDevelopment\dtm_swdtm\include" spike_dtm_verify.c "D:\FreeCadDevelopment\dtm_swdtm\lib\swdtm.lib" /Fe:spike_dtm_verify.exe

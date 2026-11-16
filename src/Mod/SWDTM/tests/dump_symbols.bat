@echo off
rem 导出 swdtm.lib 的公开符号，用于确认库里到底有哪些函数
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "%~dp0"
dumpbin /LINKERMEMBER:1 "D:\FreeCadDevelopment\dtm_swdtm\lib\swdtm.lib" > swdtm_symbols.txt 2>&1
echo done & find /c "bcdtm" swdtm_symbols.txt

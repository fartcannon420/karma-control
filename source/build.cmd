@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
cl /nologo /LD /O2 /MT /W3 /EHa karma_control.cpp /Fe:karma_control.asi /link /NOLOGO user32.lib kernel32.lib

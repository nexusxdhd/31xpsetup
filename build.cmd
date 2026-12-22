@echo off
rem Builds
rem   out\nt31.exe  desktop host (window, or headless with -shot)
rem   out\smss.exe  native NT host for XP text-mode setup
rem Needs WDK 7.1 (override with WDK=...).
setlocal
if "%WDK%"=="" set WDK=C:\WinDDK\7600.16385.1
set ROOT=%~dp0
set BIN=%WDK%\bin\x86\x86
set EMU="%ROOT%emu\cpu.c" "%ROOT%emu\pc.c" "%ROOT%emu\vga.c" "%ROOT%emu\bios.c" "%ROOT%emu\xms.c" "%ROOT%emu\dos.c" "%ROOT%emu\jmp.c"
if not exist "%ROOT%out\win" mkdir "%ROOT%out\win"
if not exist "%ROOT%out\nat" mkdir "%ROOT%out\nat"

rem ---- desktop host (EMU_TRACE keeps a ring of recent instructions for crash dumps)
"%BIN%\cl.exe" /nologo /O2 /W3 /wd4996 /DEMU_TRACE /I"%WDK%\inc\crt" /I"%WDK%\inc\api" ^
  /Fo"%ROOT%out\win\\" /Fe"%ROOT%out\nt31.exe" %EMU% "%ROOT%host\host_win.c" ^
  /link /LIBPATH:"%WDK%\lib\Crt\i386" /LIBPATH:"%WDK%\lib\wxp\i386" user32.lib gdi32.lib || exit /b 1

rem ---- native host: no C runtime DLL, ntdll + the WDK's static kernel-mode CRT
"%BIN%\cl.exe" /nologo /c /O2 /Oi /GS- /W3 /wd4996 /I"%WDK%\inc\crt" /I"%WDK%\inc\api" ^
  /Fo"%ROOT%out\nat\\" %EMU% "%ROOT%host\host_nt.c" || exit /b 1
"%BIN%\link.exe" /nologo /subsystem:native,5.01 /entry:NtProcessStartup /nodefaultlib /machine:x86 ^
  /release /swaprun:cd /out:"%ROOT%out\smss.exe" "%ROOT%out\nat\*.obj" ^
  "%WDK%\lib\wxp\i386\Libcntpr.lib" "%WDK%\lib\wxp\i386\ntdll.lib" || exit /b 1
echo Built out\nt31.exe and out\smss.exe

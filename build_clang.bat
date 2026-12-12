@echo off
rem Builds 32-bit dsound.dll for BioShock 2 Remastered with Clang + VS 2022 BuildTools (x86).
rc /nologo /fo version.res version.rc || exit /b 1
clang -m32 -O2 -Wall -D_CRT_SECURE_NO_WARNINGS -shared -o dsound.dll b2_audio_fix.c spatial_atmos.c version.res -Wl,/DEF:dsound.def -luser32 -lole32 -luuid || exit /b 1
echo Built dsound.dll

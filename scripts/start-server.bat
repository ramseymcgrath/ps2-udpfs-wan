@echo off
rem Start the server for a home network. Ships next to udpfsd.exe in the server zip.
rem Double-click it to use the games folder next to it, or drag your games folder onto it.
setlocal
set "GAMES=%~1"
if not defined GAMES set "GAMES=%~dp0games"
rem A path that ends in a backslash, like E:\, would hide the quote after it
if "%GAMES:~-1%"=="\" set "GAMES=%GAMES%."
for %%d in (DVD CD ART VMC nhddl) do if not exist "%GAMES%\%%d" mkdir "%GAMES%\%%d"
echo Games folder: "%GAMES%"
echo Put PS2 games in DVD or CD. Close this window to stop the server.
echo If Windows asks, allow udpfsd on private networks.
echo.
"%~dp0udpfsd.exe" -v2 -fsroot "%GAMES%" -writable "VMC,nhddl,POPS/*/*.VMC"
echo.
echo The server has stopped. If you didn't stop it, the reason is above.
pause

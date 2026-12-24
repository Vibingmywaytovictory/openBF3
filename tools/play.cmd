@echo off
setlocal
if /i "%~1"=="--help" goto help
set "ROOT=%~dp0.."
if "%OPENBF3_GODOT%"=="" for %%G in ("%ROOT%\..\Godot_v4.8-beta2_win64_console.exe" "%ROOT%\..\..\Godot_v4.8-beta2_win64_console.exe") do if not defined OPENBF3_GODOT if exist "%%~G" set "OPENBF3_GODOT=%%~G"
if "%OPENBF3_GODOT%"=="" set "OPENBF3_GODOT=%ROOT%\..\Godot_v4.8-beta2_win64_console.exe"
if not exist "%OPENBF3_GODOT%" (
    echo play.cmd: Godot not found at "%OPENBF3_GODOT%" ^(set OPENBF3_GODOT^)
    exit /b 2
)
set "SCENE=res://scenes/metro_tdm.tscn"
set "BOTS=--bots=31"
echo  %* | findstr /c:" --firefight " /c:" --tdm " >nul && (
    set "SCENE=res://scenes/metro_firefight.tscn"
    set "BOTS=--bots=24"
)
echo %* | findstr /c:"--bots=" >nul && set "BOTS="
echo %* | findstr /c:"--connect=" >nul && set "BOTS="
"%OPENBF3_GODOT%" --path "%ROOT%\bf3-opensource" %SCENE% -- %BOTS% %*
exit /b %ERRORLEVEL%
:help
echo Usage: tools\play.cmd [user args]
echo The TDM scene ^(default^): a Metro TDM round, you and 31 bots ^(16 v 16^), teams by the game.
echo   Spawn screen: 1-4 pick the kit ^(assault, engineer, support, recon^) or click it, Enter or Deploy spawns.
echo   In game: Tab scoreboard, 3 the next kit gadget, slots 4, 5 and 2 in turn ^(assault: the medkit and the defibrillator; support: the ammo bag; recon: the radio beacon^), the weapon keys otherwise.
echo   --bots=0..31 ^(default 31^) --kill-limit=N ^(data: 100^) --preround=S ^(data: 10^) --min-players=N ^(data: 4^) --deploy-screen=0 ^(automatic respawn^)
echo   --firefight   the firefight scene instead: --kit=0..3 --team=1^|2 --bots=N ^(default 24^) --respawn=S
echo   --tdm   TDM rules on the firefight scene without the spawn screen; the bots are the TDM bots
echo           ^(config\bot_tuning.cfg^), at most 31; try: tools\play.cmd --tdm --bots=31
echo   --kill-limit=0..100000 --preround=0..600   with --tdm: the kill limit ^(data: 100^) and the pre-round seconds ^(data: 10^)
echo   --connect=host:port   join a running server ^(tools\server.cmd^) instead of starting one; no local bots;
echo           the server names the level, the mode and the rules; --connect=NAME@HOST:PORT asks the master at HOST:PORT for the server NAME
echo   --name=NAME   your player name on the scoreboard, the kill feed and the nametags ^(default: player; the server keeps 16 bytes^);
echo           a listen game with --master also registers its server under it
echo   --bf3-install=DIR   the retail install ^(default: OPENBF3_INSTALL, then C:\Program Files\EA Games\Battlefield 3^); both PCs need the same install
echo   --maplist=file   this game's own server rotates the map list ^(try bf3-opensource\config\maplist.cfg^); without it a round restarts in place
echo   --unlock-list=res://config/unlock_list_all.cfg   every weapon and accessory unlocked in the Customize tab
echo   --weapon-detail=0   the weapons as retail models them, without the added geometry ^(rails, holes, bevels and round parts on the first-person guns, gadgets and knives^)
echo   --ai-debug   the AI debugger: bot drivers' paths, goals, steer targets and controls drawn in the world, a label over each bot and
echo           bot-driven vehicle within 60 m, the last 20 AI events on screen and in user://ai_debug/ai-debug-^<time^>.log ^(--ai-debug-log=FILE^);
echo           F11 shows or hides it, F12 focuses the next bot-driven vehicle ^(Shift+F12 the nearest^), End draws the focused hull's vehicle mesh
echo With --tdm the match state prints as "[tdm] match: ..." console lines ^(no TDM HUD in the firefight scene^).
echo At exit the console prints the prediction line: corrections and those over 1 mm per predicted minute, motor_hash_mismatch,
echo and apart from the corrections the server-ordered moves ^(dev teleports^).
exit /b 0

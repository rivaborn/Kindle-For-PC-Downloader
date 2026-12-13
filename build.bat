@echo off
:: Usage: build.bat [release|debug]
:: Defaults to release if no argument given.

set CONFIG=%~1
if /i "%CONFIG%"=="debug" (
    set CONFIG=debug
) else (
    set CONFIG=release
)

echo [build] Configuration: %CONFIG%

call "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\VsDevCmd.bat"

if not exist build\%CONFIG% mkdir build\%CONFIG%

:: Do not taskkill by image name: that would also kill a copy deployed elsewhere
:: (e.g. C:\KindleDownloader) in the middle of a long run. If the build's own
:: exe is running, the delete fails and we say so.
if exist "build\%CONFIG%\KindleDownloader.exe" (
    del /f /q "build\%CONFIG%\KindleDownloader.exe" >nul 2>&1
    if exist "build\%CONFIG%\KindleDownloader.exe" (
        echo [build] build\%CONFIG%\KindleDownloader.exe is in use - close it and try again.
        exit /b 1
    )
)

rc.exe /fo "build\%CONFIG%\Kindle Downloader.res" "Kindle Downloader.rc"
if errorlevel 1 exit /b %errorlevel%

:: uiautomationcore/ole32/oleaut32 are needed by the new-Kindle-app engine
:: (KindleUia.cpp), which drives the Store app through UI Automation.
:: KindleContent.cpp checks Kindle's content folder to verify downloads.
if /i "%CONFIG%"=="debug" (
    :: Debug: no optimisation, full debug symbols, debug runtime, _DEBUG defined
    cl.exe /EHsc /W4 /std:c++17 ^
        /Od /Zi /D_DEBUG /MDd ^
        /D_UNICODE /DUNICODE /DWIN32 /D_WINDOWS ^
        "Kindle Downloader.cpp" KindleUia.cpp KindleContent.cpp ^
        /Fo:"build\debug\\" ^
        /Fd:"build\debug\KindleDownloader.pdb" ^
        /Fe:"build\debug\KindleDownloader.exe" ^
        /link /DEBUG ^
        user32.lib kernel32.lib comctl32.lib shell32.lib ^
        ole32.lib oleaut32.lib uiautomationcore.lib ^
        "build\debug\Kindle Downloader.res"
) else (
    :: Release: full optimisation, no debug symbols, release runtime, NDEBUG defined
    cl.exe /EHsc /W4 /std:c++17 ^
        /O2 /DNDEBUG /MD ^
        /D_UNICODE /DUNICODE /DWIN32 /D_WINDOWS ^
        "Kindle Downloader.cpp" KindleUia.cpp KindleContent.cpp ^
        /Fo:"build\release\\" ^
        /Fe:"build\release\KindleDownloader.exe" ^
        /link ^
        user32.lib kernel32.lib comctl32.lib shell32.lib ^
        ole32.lib oleaut32.lib uiautomationcore.lib ^
        "build\release\Kindle Downloader.res"
)
if errorlevel 1 exit /b %errorlevel%

echo [build] Built build\%CONFIG%\KindleDownloader.exe

@echo off
setlocal
cd /d "%~dp0"
set "JAVA_HOME=C:\Users\maxam\.jdks\jbr-17.0.14"
set "GRADLE=C:\Users\maxam\.gradle\wrapper\dists\gradle-8.11.1-bin\eac4u065zwes5phgltp5f9b9e\gradle-8.11.1\bin\gradle.bat"
if not exist "%JAVA_HOME%\bin\java.exe" set "JAVA_HOME=C:\Program Files\Android\Android Studio\jbr"
if not exist "%GRADLE%" set "GRADLE=%~dp0gradlew.bat"
echo Building anodize dlc APK. Please keep this window open.
echo Build log: %~dp0build-apk.log
call "%GRADLE%" --no-daemon :app:assembleDebug > "%~dp0build-apk.log" 2>&1
if errorlevel 1 goto failed
copy /y "app\build\outputs\apk\debug\app-debug.apk" "anodize v1.apk" >nul
if errorlevel 1 goto failed
echo.
echo APK ready: %~dp0anodize v1.apk
pause
exit /b 0
:failed
echo.
echo Build failed. No new APK was produced by this run.
type "%~dp0build-apk.log"
echo.
echo Log saved: %~dp0build-apk.log
pause
exit /b 1

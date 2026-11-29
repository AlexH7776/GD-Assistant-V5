@echo off
rem Runs the Build Assistant helper from source (needs Python 3.10+ from python.org).
cd /d "%~dp0"
python claude_gd_helper.py %*
if errorlevel 1 pause

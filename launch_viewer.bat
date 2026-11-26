@echo off
cd /d "%~dp0"
python "tools\adc_waveform_viewer.py" %*
if errorlevel 1 pause

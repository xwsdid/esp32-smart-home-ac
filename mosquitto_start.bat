@echo off
net stop mosquitto
"C:\Program Files\mosquitto\mosquitto.exe" -c "C:\Users\XWS13\main_project\main_project-fen\mosquitto_clean.conf" -v
pause

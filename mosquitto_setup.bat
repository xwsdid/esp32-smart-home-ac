@echo off
echo listener 1883 0.0.0.0 >> "C:\Program Files\mosquitto\mosquitto.conf"
echo allow_anonymous true >> "C:\Program Files\mosquitto\mosquitto.conf"
net stop mosquitto
net start mosquitto
echo Mosquitto configured
pause

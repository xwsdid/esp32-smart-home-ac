@echo off
echo listener 1883 0.0.0.0 > "C:\Program Files\mosquitto\listener.conf"
echo allow_anonymous true >> "C:\Program Files\mosquitto\listener.conf"
net start mosquitto
sc query mosquitto | findstr STATE
echo Done
pause

# Hexon: AI Desk Buddy

Hexon is a small voice assistant built around an ESP32-S3. Touch it, ask it a question, and it answers out loud. It also runs a 25-minute Pomodoro timer and monitors the air quality and temperature of your room.

## Project website
👉 [https://hexonx.netlify.app]

## Features
- Voice question and answer
- Pomodoro focus timer on the screen
- Temperature (BMP280) and air quality (MQ-135) readings
- ThingSpeak cloud charts, updated every 20 seconds
- Animated face that shows listening, thinking, speaking and stuffy-air moods

## Hardware
ESP32-S3, BMP280, MQ-135, TTP223 touch sensor, INMP441 microphone, MAX98357A amplifier, speaker, 2.4" ILI9341 TFT display

## Code
The Arduino firmware is in `Hexon_Firmware_v3.ino`.

## How it works
Touch the pad, then the ESP32 records your voice and sends it to a Python server on a laptop. The server uses Whisper for speech-to-text, Groq for the answer and edge-tts for the voice, then streams the audio back to the ESP32 to play.

import serial
import time

try:
    ser = serial.Serial('COM11', 115200, timeout=1)
    ser.setDTR(False)
    ser.setRTS(False)
    with open('esp32_serial.log', 'a') as f:
        while True:
            line = ser.readline()
            if line:
                f.write(line.decode('utf-8', errors='replace'))
                f.flush()
except Exception as e:
    print(f"Error: {e}")

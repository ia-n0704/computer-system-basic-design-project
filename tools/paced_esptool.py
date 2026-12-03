#!/usr/bin/env python3
"""esptool with small, drained writes for macOS CH343 USB-UART burst loss.

Uses the installed esptool API and unchanged verification/security checks.
All esptool arguments pass through. Requires pyserial and esptool in this Python environment.
"""
import sys
import time
import serial
import esptool

write_original = serial.Serial.write


def paced_write(port, data):
    sent = 0
    while sent < len(data):
        block = data[sent:sent + 64]
        n = write_original(port, block)
        if not n:
            raise serial.SerialTimeoutException('USB-UART write made no progress')
        sent += n
        port.flush()
        # Some macOS drivers return from tcdrain before the USB-UART FIFO is empty.
        time.sleep(n * 10.0 / port.baudrate + 0.004)
    return sent


if __name__ == '__main__':
    serial.Serial.write = paced_write
    esptool.main(sys.argv[1:])

#!/usr/bin/env python3
# Copyright (c) 2026 die.internauten.ch GmbH
# SPDX-License-Identifier: MIT
"""Liest Tasten-Events vom Pico (I2C-Slave 0x42). INT-Leitung an GPIO24.

Installation:  sudo raspi-config  -> Interface Options -> I2C aktivieren
               pip install smbus2 gpiozero
Test:          i2cdetect -y 1   (zeigt 0x42)
"""
from threading import Event
from smbus2 import SMBus, i2c_msg
from gpiozero import DigitalInputDevice

I2C_BUS = 1
I2C_ADDR = 0x42
INT_GPIO = 24

EVENTS = {1: "PRESS_START", 2: "SHORT_PRESS", 3: "LONG_PRESS", 4: "RELEASE",
          5: "DOUBLE_CLICK"}


def on_event(name: str, button: int) -> None:
    print(f"Taste {button}: {name}")


def drain(bus: SMBus) -> None:
    """FIFO leerlesen (0x00 = leer)."""
    while True:
        msg = i2c_msg.read(I2C_ADDR, 1)
        bus.i2c_rdwr(msg)
        b = list(msg)[0]
        if b == 0:
            return
        name = EVENTS.get(b >> 4)
        if name:
            on_event(name, b & 0x0F)


def main() -> None:
    wake = Event()
    # Pico zieht INT aktiv LOW, solange Events anstehen
    irq = DigitalInputDevice(INT_GPIO, pull_up=None, active_state=False)
    irq.when_activated = wake.set

    with SMBus(I2C_BUS) as bus:
        drain(bus)  # Altlasten beim Start
        while True:
            wake.wait(timeout=1.0)  # Timeout = Sicherheitsnetz, falls eine Flanke verpasst wurde
            wake.clear()
            drain(bus)


if __name__ == "__main__":
    main()

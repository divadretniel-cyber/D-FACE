"""Find the interface's console port for the host tools.

'auto' (the default of the tools) = the running application's USB console: VID 1209, PID A417
(audio + console) or A418 (network-audio mode, console only). Any other value is used as given,
e.g. COM5 for a USB-UART adapter on header H3 (the MCU's USART1 console).
"""
import serial.tools.list_ports

VID = 0x1209
APP_PIDS = (0xA417, 0xA418)


def resolve(port='auto'):
    if port and port.lower() != 'auto':
        return port
    ports = [p.device for p in serial.tools.list_ports.comports() if p.vid == VID and p.pid in APP_PIDS]
    if not ports:
        raise SystemExit('no USB console (1209:A417/A418) found - is the interface connected and running? '
                         '(or pass --port COMx)')
    return ports[0]

"""The GameCube controller adapter (WUP-028, or a clone in that mode) through Windows' WinUSB driver, which is what
Dolphin's setup (Zadig) installs.  Only one program can hold the adapter at a time.

ports[n] is None, or (buttons, stick x, stick y, C x, C y, L, R) as the console's PADRead would give them."""
import ctypes as C
import threading
import time
import winreg
from ctypes import wintypes as W

DEVICE = r'SYSTEM\CurrentControlSet\Enum\USB\VID_057E&PID_0337'
IN, OUT = 0x81, 0x02
# report bits -> PADStatus bits
BYTE1 = [0x100, 0x200, 0x400, 0x800, 0x0001, 0x0002, 0x0004, 0x0008]     # A B X Y left right down up
BYTE2 = [0x1000, 0x0010, 0x0020, 0x0040]                                  # Start Z R L


class GUID(C.Structure):
    _fields_ = [('a', W.DWORD), ('b', W.WORD), ('c', W.WORD), ('d', C.c_ubyte * 8)]


def device_paths():
    """Paths of the adapters that are plugged in."""
    guids = set()
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, DEVICE) as top:
            for i in range(winreg.QueryInfoKey(top)[0]):
                try:
                    with winreg.OpenKey(top, winreg.EnumKey(top, i) + r'\Device Parameters') as k:
                        for name in ('DeviceInterfaceGUIDs', 'DeviceInterfaceGUID'):
                            try:
                                v = winreg.QueryValueEx(k, name)[0]
                                guids.update([v] if isinstance(v, str) else v)
                            except OSError:
                                pass
                except OSError:
                    pass
    except OSError:
        return []
    cm, ole, paths = C.WinDLL('cfgmgr32'), C.WinDLL('ole32'), []
    for text in guids:
        guid, size = GUID(), W.ULONG()
        if ole.CLSIDFromString(C.c_wchar_p(text), C.byref(guid)):
            continue
        if cm.CM_Get_Device_Interface_List_SizeW(C.byref(size), C.byref(guid), None, 0) or size.value < 2:
            continue
        buf = C.create_unicode_buffer(size.value)
        if not cm.CM_Get_Device_Interface_ListW(C.byref(guid), None, buf, size, 0):
            paths += [p for p in buf[:].split('\0') if 'vid_057e&pid_0337' in p.lower()]
    return paths


def parse(report, origin):
    """37 bytes: 0x21, then 9 per port.  origin[n] holds the resting position read when the pad appeared."""
    ports = [None] * 4
    for n in range(4):
        status, b1, b2, *axes = report[1 + 9 * n:10 + 9 * n]
        if not status & 0x30:
            origin[n] = None
            continue
        if origin[n] is None:
            origin[n] = axes
        buttons = sum(bit for i, bit in enumerate(BYTE1) if b1 >> i & 1)
        buttons |= sum(bit for i, bit in enumerate(BYTE2) if b2 >> i & 1)
        sticks = [max(-127, min(127, a - o)) for a, o in zip(axes[:4], origin[n][:4])]
        triggers = [max(0, min(255, a - o)) for a, o in zip(axes[4:], origin[n][4:])]
        ports[n] = (buttons, *sticks, *triggers)
    return ports


class Adapter:
    def __init__(self):
        self.ports, self.state = [None] * 4, 'not plugged in'
        self.motors, self.usb, self.file = [0] * 4, None, None
        self.lock, self.stopping = threading.Lock(), False
        k, u = C.WinDLL('kernel32', use_last_error=True), C.WinDLL('winusb', use_last_error=True)
        k.CreateFileW.restype = W.HANDLE
        k.CreateFileW.argtypes = [W.LPCWSTR, W.DWORD, W.DWORD, C.c_void_p, W.DWORD, W.DWORD, W.HANDLE]
        k.CloseHandle.argtypes = [W.HANDLE]
        u.WinUsb_Initialize.argtypes = [W.HANDLE, C.POINTER(C.c_void_p)]
        u.WinUsb_Free.argtypes = [C.c_void_p]
        u.WinUsb_SetPipePolicy.argtypes = [C.c_void_p, C.c_ubyte, W.ULONG, W.ULONG, C.c_void_p]
        for f in (u.WinUsb_ReadPipe, u.WinUsb_WritePipe):
            f.argtypes = [C.c_void_p, C.c_ubyte, C.c_void_p, W.ULONG, C.POINTER(W.ULONG), C.c_void_p]
        self.k, self.u = k, u
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def open(self):
        paths = device_paths()
        if not paths:
            self.state = 'not plugged in'
            return False
        file = self.k.CreateFileW(paths[0], 0xC0000000, 3, None, 3, 0x40000080, None)     # read/write, overlapped
        usb = C.c_void_p()
        if file == W.HANDLE(-1).value or not self.u.WinUsb_Initialize(file, C.byref(usb)):
            if file != W.HANDLE(-1).value:
                self.k.CloseHandle(file)
            self.state = 'in use by another program (close Dolphin)'
            return False
        timeout = W.ULONG(100)
        for pipe in (IN, OUT):
            self.u.WinUsb_SetPipePolicy(usb, pipe, 3, 4, C.byref(timeout))
        self.file, self.usb = file, usb
        self.write(b'\x13')                                          # start sending reports
        return True

    def write(self, data):
        with self.lock:
            if self.usb:
                done = W.ULONG()
                buf = C.create_string_buffer(data, len(data))
                self.u.WinUsb_WritePipe(self.usb, OUT, buf, len(data), C.byref(done), None)

    def rumble(self, port, on):
        if 0 <= port < 4 and self.motors[port] != int(on):
            self.motors[port] = int(on)
            self.write(bytes([0x11] + self.motors))

    def stop_rumble(self):
        for port in range(4):
            self.rumble(port, False)

    def release(self):
        self.ports = [None] * 4
        with self.lock:
            if self.usb:
                self.u.WinUsb_Free(self.usb)
                self.k.CloseHandle(self.file)
                self.usb = self.file = None

    def run(self):
        report, got, origin, failures = C.create_string_buffer(37), W.ULONG(), [None] * 4, 0
        while not self.stopping:
            if not self.usb:
                origin, failures = [None] * 4, 0
                if not self.open():
                    time.sleep(1)                                    # plugged in later: pick it up
                    continue
            if self.u.WinUsb_ReadPipe(self.usb, IN, report, 37, C.byref(got), None) and got.value == 37 and report.raw[0] == 0x21:
                self.ports, failures = parse(report.raw, origin), 0
                used = [str(n + 1) for n, p in enumerate(self.ports) if p]
                self.state = f'controllers in port {", ".join(used)}' if used else 'no controller in it'
            else:
                failures += 1
                if failures > 10:                                    # unplugged
                    self.release()
        self.release()

    def close(self):
        self.stop_rumble()
        self.stopping = True
        self.thread.join(1)

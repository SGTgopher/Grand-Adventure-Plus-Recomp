"""Launcher for the recompiled game: which disc to play, display settings, controller help, and gamepad pass-through.
The game is a Windows program of its own (builds/<id>/boot.exe; without the MinGW compiler it is built and run in WSL,
see run.sh) with its own window; this program starts it, stops it, plays its sound and forwards gamepads to it."""
import collections, ctypes, glob, json, os, queue, runpy, shlex, subprocess, sys, threading, time, traceback, zlib, struct
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import gamesetup
import library
import look
import sharp
from games_ui import Games
from gcadapter import Adapter
from speaker import Speaker

HERE = gamesetup.HERE
SETTINGS = os.path.join(HERE, 'launcher.json')
VERSION = '0.3.0'
CRASHES = os.path.join(HERE, 'crash_logs')                   # one text file for each crash or freeze, the newest ten
ICON = os.path.join(HERE, 'GA_Recomp.ico')
NOWIN = 0x08000000
RESOLUTIONS = {'Native (matches the screen or window)': 0, **{f'{n}x  ({512 * n} x {448 * n})': n for n in range(1, 7)}}
SCREENS = ['Full screen, widescreen', 'Full screen, 4:3', 'Window, 4:3', 'Window, 16:9', 'Window, 21:9']
# window sizes for each shape, small to large; full screen has no use for them and keeps showing the 4:3 ones
WINDOWS = {'4:3': ['640 x 480', '1280 x 960', '1920 x 1440'], '16:9': ['1280 x 720', '1920 x 1080', '2560 x 1440'],
           '21:9': ['1720 x 720', '2560 x 1080', '3440 x 1440']}
RENDERERS = {'Direct3D 11': 'd3d11', 'Vulkan': 'vulkan', 'OpenGL': 'gl'}       # RENDERER, see gpu.c; the first is the default; read when the game starts
COUNTERS = {'Off': 0, 'Top left': 1, 'Top right': 2, 'Bottom left': 3, 'Bottom right': 4}
SMOOTH = {'4x': 4, 'Off': 0, '2x': 2, '8x': 8}                # samples a pixel (multisampling)
# The game itself always runs at 60 steps a second.  Original: its own pictures (30: every second one).  Above that, two ways:
# Interpolated: the renderer makes pictures in between (interp.h).  Native: in fights the game draws each one itself (realdraw.c)
RATES = {'Original': 'Original', 'Interpolated': 'Interpolated', 'Native': 'Native (experimental)'}
OWN_CAPS = {'60': 60, '30': 30}
CAPS = {'Match the monitor': 0, **{str(n): n for n in (75, 90, 100, 120, 144, 165, 240)}}
# recoloured textures, made from the player's own game: file of differences in textures/ (diffs.h)
TEXTURES = {'Stock': '', 'Anime Colors (by Remote_Performer2021)': 'anime_colors.bin'}
SHARP = 'Anime Colors, sharp (by Remote_Performer2021)'     # the same, with the pictures of his mod where it has them (sharp.py)
TEXTURES[SHARP] = 'anime_colors.bin'
VOLUMES = {'Off': 0, '25 %': 25, '50 %': 50, '75 %': 75, '100 %': 100}
# GameCube button, XInput pad, keyboard
CONTROLS = [('A', 'A', 'J'), ('B', 'X', 'K'), ('X', 'B', 'L'), ('Y', 'Y', 'I'), ('Z', 'RB', 'H'), ('L / R', 'LT / RT', 'U / O'),
            ('Start', 'Start', 'Enter'), ('Control stick', 'Left stick', 'W A S D'), ('C-stick', 'Right stick', '-'),
            ('D-pad', 'D-pad', 'Arrow keys'), ('Close the game', '-', 'Esc')]


def window_sizes(screen):
    return WINDOWS[screen.split(', ')[1]] if screen.startswith('Window') else WINDOWS['4:3']


def crash_log(code, about, lines, folder=''):
    """keep what the game said last, in the folder chosen for it or beside the program; returns the file"""
    folder = folder or CRASHES
    try:
        os.makedirs(folder, exist_ok=True)
    except OSError:                                          # a drive that is not there now
        folder = CRASHES
        os.makedirs(folder, exist_ok=True)
    name = time.strftime('crash_%Y-%m-%d_%H-%M-%S.txt')
    with open(os.path.join(folder, name), 'w', encoding='utf-8') as f:
        f.write(f'GA+ Recomp {VERSION}, {time.strftime("%Y-%m-%d %H:%M:%S")}\nexit code {code} ({code & 0xffffffff:#x})\n')
        f.write(''.join(f'{k}: {v}\n' for k, v in about.items()) + '\nThe last things the game said:\n' + '\n'.join(lines) + '\n')
    for old in sorted(glob.glob(os.path.join(glob.escape(folder), 'crash_????-??-??_??-??-??.txt')))[:-10]:
        os.remove(old)
    return os.path.join(folder, name)


class XState(ctypes.Structure):
    _fields_ = [('packet', ctypes.c_uint32), ('buttons', ctypes.c_uint16), ('lt', ctypes.c_uint8), ('rt', ctypes.c_uint8),
                ('lx', ctypes.c_int16), ('ly', ctypes.c_int16), ('rx', ctypes.c_int16), ('ry', ctypes.c_int16)]


def load_xinput():
    for name in ('xinput1_4', 'xinput9_1_0'):
        try:
            return ctypes.WinDLL(name)
        except OSError:
            pass


# XInput button bit -> GameCube PADStatus bit (face buttons by position)
BUTTONS = [(0x0001, 0x8), (0x0002, 0x4), (0x0004, 0x1), (0x0008, 0x2), (0x0010, 0x1000), (0x0200, 0x10),
           (0x1000, 0x100), (0x2000, 0x400), (0x4000, 0x200), (0x8000, 0x800)]


def xinput_state(s):
    b = 0
    for x, gc in BUTTONS:
        if s.buttons & x:
            b |= gc
    stick = lambda v: 0 if abs(v) < 6000 else max(-100, min(100, v * 100 // 32000))
    b |= (0x40 if s.lt > 180 else 0) | (0x20 if s.rt > 180 else 0)
    return b, stick(s.lx), stick(s.ly), stick(s.rx), stick(s.ry), s.lt * 200 // 255, s.rt * 200 // 255


def monitor_rate():
    """pictures a second of the main monitor, as the game asks for it (plat_win.c)"""
    try:
        gdi, user = ctypes.windll.gdi32, ctypes.windll.user32
        user.GetDC.restype = ctypes.c_void_p
        dc = ctypes.c_void_p(user.GetDC(None))
        rate = gdi.GetDeviceCaps(dc, 116)                    # VREFRESH
        user.ReleaseDC(None, dc)
    except (AttributeError, OSError):
        rate = 0
    return rate if rate > 1 else 60


def write_png(name, width, height, pixels):
    """pixels: RGB, the bottom row first, as the graphics card gives them"""
    chunk = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    rows = b''.join(b'\0' + pixels[y * width * 3:(y + 1) * width * 3] for y in range(height - 1, -1, -1))
    with open(name, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', width, height, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))


def pad_lines(xstate, ports):
    """What to tell the game: controller 1 is the XInput pad and the adapter's port 1 together."""
    states = [(0,) * 7 if xstate is None else xstate, *ports[:1]]
    states = [s for s in states if s is not None]
    buttons = 0
    for s in states:
        buttons |= s[0]
    one = [max((s[i] for s in states), key=abs) for i in range(1, 7)]
    lines = ['P %x %d %d %d %d %d %d\n' % (buttons, *one)]
    for n in range(1, 4):
        lines.append(f'C {n} -\n' if ports[n] is None else 'C %d %x %d %d %d %d %d %d\n' % (n, *ports[n]))
    return lines


class App:
    def __init__(self, root):
        self.root, self.proc, self.lines, self.last = root, None, queue.Queue(), [None] * 4
        self.mute = False
        root.title('GA+ Recomp')
        if os.path.exists(ICON):
            root.iconbitmap(default=ICON)
        root.protocol('WM_DELETE_WINDOW', self.quit)
        try:
            saved = json.load(open(SETTINGS))
        except (OSError, ValueError):
            saved = {}
        self.saved = saved
        self.busy, self.done, self.child = False, None, None
        self.reader = self.speaker = None
        self.asked, self.again = queue.Queue(), False            # what the game's menu wants of the launcher
        look.dress(root)
        self.window = look.Window(root, (('play', 'Play'), ('graphics', 'Graphics'), ('saves', 'Saves'), ('discs', 'Discs'), ('controller', 'Controller')), self.toggle)
        f, g = self.window.page('play'), self.window.page('graphics')
        self.play, self.log = self.window.button, self.window.log       # the button says Play, then Stop
        self.play['text'] = 'Play'
        for page in (f, g):
            page.columnconfigure(0, minsize=132)
            page.columnconfigure(1, weight=1)
        self.vars = {}
        for key, choices, default in (('screen', SCREENS, 1), ('res', RESOLUTIONS, 0), ('win', sum(WINDOWS.values(), []), 1), ('rate', RATES, 0), ('own', OWN_CAPS, 0), ('fps', CAPS, 0), ('aa', SMOOTH, 0),
                                      ('renderer', RENDERERS, 0), ('counter', COUNTERS, 0), ('textures', TEXTURES, 0), ('sound', VOLUMES, 4)):
            names = [n for n in choices if n != SHARP or sharp.have()]
            self.vars[key] = tk.StringVar(value=saved.get(key) if saved.get(key) in names else names[default])
        if saved.get('sound') == 'On':
            self.vars['sound'].set('100 %')
        if 'own' not in saved and saved.get('generate') is True:           # settings of 0.2.0 and before: one list for all caps
            self.vars['rate'].set('Interpolated' if saved.get('fps') in CAPS else 'Original')
            self.vars['own'].set('30' if saved.get('fps') == '30' else '60')
        # stock shows them, the patcher takes them out: until you choose, as the build you had
        self.vars['logos'] = tk.BooleanVar(value=saved.get('logos', saved.get('build', 'stock') == 'stock') is True)
        self.rows = {}
        for n, (key, text, note) in enumerate((
                ('full', 'Display', ''), ('shape', 'Shape', ''), ('win', 'Window size', ''), ('res', 'Resolution', ''), ('aa', 'Edge smoothing', ''),
                ('rate', 'Frame rate', 'Interpolated: extra pictures are made between the game\'s own 60, everywhere.\n'
                 'Native: in fights the game draws every picture itself; menus and cutscenes stay at 60.'),
                ('fps', 'Frame cap', f'This monitor shows {monitor_rate()} a second; higher caps are held to that.'),
                ('renderer', 'Renderer', 'All three look the same. OpenGL is the most work for the graphics card; it is the fallback for the others.'),
                ('counter', 'Frame counter', ''), ('sound', 'Sound', ''))):
            self.rows[key] = look.row(g, n, text, note, pick=lambda v, k=key: self.choose(k, v), explain=self.say)
        self.xinput = load_xinput()
        self.adapter = Adapter()
        self.controller_page(self.window.page('controller'))
        self.games = Games(self, f, self.window.page('discs'), self.window.page('saves'))
        self.show_choices()
        if not library.have_game('stock'):
            self.say('Choose your discs on the Discs tab and press Install. Grand Adventure is needed, the others add to it.')
            self.window.show('discs')
        self.tick()

    def show_choices(self):
        """what is chosen on the Graphics page, and the textures on the Play page"""
        v = {k: x.get() for k, x in self.vars.items()}
        full, shape = v['screen'].split(', ')
        plain = lambda names: [(n, str(n), '') for n in names]
        self.rows['full'].show(plain(('Full screen', 'Window')), full)
        self.rows['shape'].show([(n, n.capitalize(), '') for n in ('4:3', 'widescreen')] if full == 'Full screen' else plain(WINDOWS), shape)
        why = '' if full == 'Window' else 'only for a window, full screen uses the whole monitor'
        self.rows['win'].show([(n, n, why) for n in window_sizes(v['screen'])], v['win'] if full == 'Window' else None)
        self.rows['res'].show([(n, n.split(' ')[0], '') for n in RESOLUTIONS], v['res'])
        self.rows['aa'].show(plain(sorted(SMOOTH, key=SMOOTH.get)), v['aa'])
        self.rows['rate'].show([(k, text, '') for k, text in RATES.items()], v['rate'])
        cap, near = v['fps'], ['75', '100', '120', '144', 'Match the monitor']
        if v['rate'] == 'Original':
            self.rows['fps'].show(plain(('30', '60')), v['own'])
        else:
            self.rows['fps'].show([(n, 'Monitor' if n == 'Match the monitor' else n, '') for n in near + [cap] * (cap not in near)] + [('more', 'More...', '')], cap)
        self.rows['renderer'].show(plain(RENDERERS), v['renderer'])
        self.rows['counter'].show(plain(COUNTERS), v['counter'])
        self.rows['sound'].show(plain(VOLUMES), v['sound'])
        self.games.rows_play['credits'].show([(True, 'Show', ''), (False, 'Skip', '')], v['logos'], self.games.fixed())
        self.games.rows_play['textures'].show([('Stock', 'Original', ''), *((n, n.replace(' (by Remote_Performer2021)', ''), '') for n in TEXTURES if n != 'Stock' and n != SHARP),
            (SHARP, 'Anime Colors, sharp', '') if sharp.have() else ('add', 'Add full-size mod...', '')], v['textures'], self.games.fixed())

    def choose(self, key, value):
        """a button on the Play or Graphics page was pressed"""
        full, shape = self.vars['screen'].get().split(', ')
        if value == 'add':
            return self.add_menu()
        if value == 'more':
            return self.more_caps()
        if key == 'full':
            shape = '4:3' if shape == '4:3' else 'widescreen' if value == 'Full screen' else self.saved.get('shape', '16:9')
            self.vars['screen'].set(f'{value}, {shape}')
            self.show_sizes()
        elif key == 'shape':
            self.vars['screen'].set(f'{full}, {value}')
            if full == 'Window' and value != '4:3':
                self.saved['shape'] = value
            self.show_sizes()
        elif key == 'fps':
            self.vars['own' if value in OWN_CAPS else 'fps'].set(value)
        else:
            self.vars['logos' if key == 'credits' else key].set(value)
        self.show_choices()
        self.save()
        self.games.later({'credits': 'Developer credits', 'renderer': 'Renderer'}[key]) if key in ('credits', 'renderer') else self.tell_game()

    def settings_now(self):
        """what the Graphics page and Textures come to, as numbers for the game (gpu.c, Settings)"""
        s = {k: v.get() for k, v in self.vars.items()}
        cap, full = 60 if s['rate'] == 'Original' else CAPS[s['fps']], s['screen'].startswith('Full screen')
        w, h = (0, 0) if full else map(int, s['win'].split(' x '))                      # 0: the screen's own size
        look = 0 if s['textures'] == 'Stock' else 2 if s['textures'] == SHARP and sharp.have() else 1
        return {'scale': RESOLUTIONS[s['res']], 'wide': int(not s['screen'].endswith('4:3')), 'w': w, 'h': h, 'full': int(full), 'aa': SMOOTH[s['aa']],
                'fps': cap, 'show': 30 if s['rate'] == 'Original' and s['own'] == '30' else 60, 'counter': COUNTERS[s['counter']], 'look': look, 'volume': VOLUMES[s['sound']],
                'native': int(s['rate'] == 'Native')}

    def tell_game(self):
        """a setting changed: the running game takes it over"""
        if not self.proc:
            return
        ctypes.windll.user32.AllowSetForegroundWindow(self.proc.pid)       # full screen comes to the front
        self.send('S ' + ' '.join(map(str, self.settings_now().values())) + '\n')

    def told_by_game(self, values):
        """the game's own menu changed a setting: show and remember it"""
        s = dict(zip(('scale', 'wide', 'w', 'h', 'full', 'aa', 'fps', 'show', 'counter', 'look', 'volume', 'native'), values))
        key = lambda table, value: next((k for k, v in table.items() if v == value), None)
        size = f'{s["w"]} x {s["h"]}'
        shape = next((k for k, sizes in WINDOWS.items() if size in sizes), '4:3')
        new = {'screen': f'Full screen, {"widescreen" if s["wide"] else "4:3"}' if s['full'] else f'Window, {shape}', 'win': None if s['full'] else size,
               'res': key(RESOLUTIONS, s['scale']), 'aa': key(SMOOTH, s['aa']), 'counter': key(COUNTERS, s['counter']), 'sound': key(VOLUMES, s['volume']),
               'rate': 'Original' if s['show'] == 30 or s['fps'] == 60 else 'Native' if s.get('native') else 'Interpolated',
               'own': '30' if s['show'] == 30 else '60', 'fps': key(CAPS, s['fps']), 'textures': list(TEXTURES)[s['look']]}
        for k, value in new.items():
            if value:
                self.vars[k].set(value)
        if s['full']:
            self.show_sizes()
        self.show_choices()
        self.save()

    def picture(self, words):
        """the game left a picture's bytes in screenshots/: make a PNG of it (its own thread)"""
        width, height, name = int(words[0]), int(words[1]), os.path.join(HERE, words[2])
        try:
            with open(name, 'rb') as f:
                pixels = f.read()
            write_png(name + '.png', width, height, pixels)
            os.remove(name)
            self.lines.put(f'Screenshot saved: screenshots\\{os.path.basename(name)}.png')
        except OSError as error:
            self.lines.put(f'The screenshot could not be saved: {error}')

    def more_caps(self):
        menu, at = tk.Menu(self.root, tearoff=False), self.rows['fps']
        for name in CAPS:
            menu.add_command(label=name, command=lambda n=name: self.choose('fps', n))
        menu.tk_popup(at.winfo_rootx() + at.winfo_width() - 80, at.winfo_rooty() + at.winfo_height())

    def add_menu(self):
        """the texture mod itself: the file as downloaded, or its folder"""
        menu = tk.Menu(self.root, tearoff=False)
        menu.add_command(label='Choose the downloaded file (.rar, .zip)...', command=lambda: self.add_sharp(filedialog.askopenfilename(
            parent=self.root, title="Remote_Performer2021's One Piece Grand Adventure Texture Mod",
            filetypes=[('Archives', '*.rar *.zip *.7z'), ('All files', '*.*')])))
        menu.add_command(label='Choose the unpacked folder...', command=lambda: self.add_sharp(filedialog.askdirectory(
            parent=self.root, title="Remote_Performer2021's One Piece Grand Adventure Texture Mod", mustexist=True)))
        at = self.games.rows_play['textures']
        menu.tk_popup(at.winfo_rootx(), at.winfo_rooty() + at.winfo_height())

    def add_sharp(self, source):
        def then():
            self.vars['textures'].set(SHARP)
            self.show_choices()
            self.save()

        if source:
            self.busy_with(lambda: sharp.add(source, self.lines.put), 'Adding...', then)

    def controller_page(self, f):
        """what is plugged in, and which button is which"""
        ttk.Label(f, text='Connected now', style='Bold.TLabel').grid(row=0, column=0, columnspan=3, sticky='w', pady=(0, 2))
        self.padlabel = ttk.Label(f, justify='left')
        self.padlabel.grid(row=1, column=0, columnspan=3, sticky='w', pady=(0, 12))
        for column, text in enumerate(('GameCube button', 'Xbox-style pad (player 1)', 'Keyboard (player 1)')):
            ttk.Label(f, text=text, style='Bold.TLabel').grid(row=2, column=column, sticky='w', pady=(0, 3))
            f.columnconfigure(column, weight=1, uniform='controls')
        for row, names in enumerate(CONTROLS):
            for column, text in enumerate(names):
                ttk.Label(f, text=text).grid(row=3 + row, column=column, sticky='w', pady=1)
        ttk.Label(f, style='Small.TLabel', justify='left', wraplength=680, text=(
            'GameCube controllers on the USB adapter work as printed, with rumble: ports 1-4 are players 1-4. Close Dolphin first, '
            'only one program can use the adapter. For the keyboard, click the game window first.')).grid(
            row=3 + len(CONTROLS), column=0, columnspan=3, sticky='w', pady=(12, 0))

    def show_sizes(self):
        """the sizes of the chosen window shape; changing the shape keeps small, medium or large, if the screen has room for it"""
        sizes, now = window_sizes(self.vars['screen'].get()), self.vars['win'].get()
        if now not in sizes:
            at = next(group.index(now) for group in WINDOWS.values() if now in group)
            metric = ctypes.windll.user32.GetSystemMetrics
            room = metric(16), metric(17)                   # inside a maximized window: without title bar and taskbar
            while at and any(int(n) > most for n, most in zip(sizes[at].split(' x '), room)):
                at -= 1
            self.vars['win'].set(sizes[at])

    def save(self):
        self.saved.update({k: v.get() for k, v in self.vars.items()})
        self.saved.update(self.games.settings())
        for old in ('patcher', 'setup', 'generate'):              # settings of earlier versions
            self.saved.pop(old, None)
        with open(SETTINGS, 'w') as f:
            json.dump(self.saved, f, indent=1)

    def helper(self, process):
        self.child = process

    def busy_with(self, work, text, then=None):
        """run a setup job in the background, then call then() if it went well"""
        if self.busy or self.proc:
            self.say('Wait for the current game or setup to finish first.')
            return False

        def run():
            try:
                work()
                self.done = (then,)
            except (OSError, ValueError, RuntimeError) as error:
                self.lines.put(f'STOPPED: {error}')
                self.done = (None,)

        self.busy = True
        self.play.configure(text=text, state='disabled')
        self.games.lock(True)
        threading.Thread(target=run, daemon=True).start()
        return True

    def start(self):
        if self.busy or self.proc:
            return
        self.save()
        game = self.games.play()
        if not game:
            return
        code, disc = game
        s = {k: v.get() for k, v in self.vars.items()}
        try:
            card = self.games.active_card()
        except (OSError, ValueError) as error:
            self.say(f'STOPPED: save file: {error}')
            return
        self.save()
        now = self.settings_now()
        env = {'PLAY': '1', 'SCALE': now['scale'], 'WINDOW': s['win'].replace(' ', ''), 'WIDE': now['wide'], 'AA': now['aa'], 'FPS': now['fps'], 'NATIVE': now['native'],
               'RENDERER': RENDERERS[s['renderer']], 'SHOW_FPS': now['show'], 'COUNTER': now['counter'], 'LOOK': now['look'], 'VOLUME': now['volume'], 'LOGOS': int(s['logos']), 'AUTOLOAD': 1,
               'INTRO': int(self.games.vars['intro'].get() != 'none')}
        help_line = library.help_line()
        if help_line:
            env['HELPLINE'] = help_line
        # the game is always told where they are, so that they can be switched on later; LOOK says whether they show now
        stock, file = self.games.vars['build'].get() == 'stock', 'textures/' + TEXTURES[SHARP]
        if os.path.isfile(os.path.join(HERE, file)):
            env['RECOLOUR'] = file
            env['RECOLOUR_STOCK'] = int(stock)               # Grand Adventure+ keeps its own look for some
        elif now['look']:
            self.say(f'The file {file} is missing: playing with the stock textures.')
        if sharp.have():
            env['TEXTURES'] = sharp.folders(stock)
        user32 = ctypes.windll.user32
        if s['screen'].startswith('Full screen'):
            user32.SetProcessDPIAware()                     # real pixels, not scaled ones
            env['OUT'] = f'{user32.GetSystemMetrics(0)}x{user32.GetSystemMetrics(1)}'
        speaker, native = None, bool(gamesetup.compiler())
        if native:                                           # the game plays its sound itself (plat_win.c), also when it is turned off: it can be switched on while playing
            env['AUDIO'] = 2
            if self.mute:
                env['SILENT'] = 1
        else:
            try:
                speaker = Speaker(mute=self.mute)
                env['AUDIO'] = 1
            except OSError as error:
                self.say(f'No sound: {error}')
        self.speaker = speaker
        if native:
            env['MEMCARD'] = card
            os.makedirs(os.path.join(HERE, 'frames'), exist_ok=True)
            os.makedirs(os.path.join(HERE, 'screenshots'), exist_ok=True)
            env['VARIANT'] = gamesetup.variant(code)
            cmd = [gamesetup.program(), gamesetup.dol(code), disc]
            env = {**os.environ, **{k: str(v) for k, v in env.items()}}
        else:
            env.update(MEMCARD=shlex.quote(gamesetup.wsl_path(card)), BUILD='game', CODE=code, VARIANT=gamesetup.variant(code))
            cmd = ['wsl.exe', '-d', gamesetup.DISTRO, '--cd', gamesetup.wsl_path(HERE), '-e', 'bash', '-c',
                   ' '.join(f'{k}={v}' for k, v in env.items()) + f' exec bash run.sh {shlex.quote(disc)}']
            env = None
            if now['fps'] != 60:
                self.say('This WSL build shows at most 60 pictures a second.')
        self.proc = subprocess.Popen(cmd, cwd=HERE, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE if speaker else subprocess.STDOUT, creationflags=NOWIN)
        user32.AllowSetForegroundWindow(self.proc.pid)       # the game window may come to the front
        if speaker:
            threading.Thread(target=self.sound, args=(speaker, self.proc.stderr), daemon=True).start()
        about = {'build': f"{self.games.vars['build'].get()} ({code})", **{k: s[k] for k in ('screen', 'res', 'win', 'aa', 'rate', 'own', 'fps', 'renderer', 'textures', 'sound')}}
        self.reader = threading.Thread(target=self.read, args=(self.proc, about), daemon=True)
        self.reader.start()
        self.play['text'] = 'Stop'
        self.games.playing = self.games.vars['build'].get()
        self.games.lock(True)
        self.last = [None] * 4
        self.say('Starting.' if self.games.vars['intro'].get() == 'none' else 'Starting. Press Start to skip the opening movie.')

    def read(self, proc, about):
        started, last, frozen = time.time(), collections.deque(maxlen=400), False
        for raw in proc.stdout:
            line = raw.decode('utf-8', 'replace').replace('\0', '').rstrip()
            if line.startswith('[rumble]'):
                self.adapter.rumble(int(line.split()[1]), line.split()[2] == '1')
                continue
            word, _, rest = line.partition(' ')
            if word == '[shot]':
                threading.Thread(target=self.picture, args=(rest.split(),), daemon=True).start()
            elif word in ('[set]', '[open]', '[restart]'):
                self.asked.put((word, rest))
            last.append(f'{time.time() - started:8.1f}  {line}')
            if line.startswith('[host] not responding'):
                frozen = True
            elif line.startswith('[host] going on'):
                frozen = False
            if line.startswith(('[sound]', '[host] window', '[host] frame', '[host] memory', '[host] not responding', '[host] going on', 'STOPPED')) or 'error' in line.lower():
                self.lines.put(line)
        code = proc.wait()
        if code or frozen:
            try:
                self.lines.put(f'The game stopped unexpectedly. Details: {crash_log(code, about, last, self.saved.get("crash_folder", ""))}')
            except OSError as error:
                self.lines.put(f'The crash log could not be written: {error}')

    def sound(self, speaker, pipe):
        speaker.pump(pipe)
        self.lines.put(f'[sound] {speaker.played / 50:.0f} s played, {speaker.dropped} blocks skipped, ran out {speaker.dry} times')

    def say(self, text):
        self.log['state'] = 'normal'
        self.log.insert('end', text + '\n')
        self.log.see('end')
        self.log['state'] = 'disabled'

    def send(self, text):
        try:
            self.proc.stdin.write(text.encode())
            self.proc.stdin.flush()
        except OSError:
            pass

    def toggle(self):
        self.stop() if self.proc else self.start()

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.send('Q\n')
            try:
                self.proc.wait(3)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    def quit(self):
        if self.busy:
            if not messagebox.askokcancel('Setup is running', 'Close and abandon the setup?'):
                return
            if self.child and self.child.poll() is None:      # the patcher we started, and its worker processes
                subprocess.run(['taskkill', '/T', '/F', '/PID', str(self.child.pid)], capture_output=True, creationflags=NOWIN)
        self.stop()
        if self.reader:
            self.reader.join(2)                               # it may still be writing a crash log
        self.adapter.close()
        self.root.destroy()

    def tick(self):
        while not self.lines.empty():
            line = self.lines.get()
            if isinstance(line, tuple):                      # what the Install button says while it works
                self.games.installbutton['text'] = line[1]
            else:
                self.say(line)
        while not self.asked.empty():
            word, rest = self.asked.get()
            if word == '[set]':
                self.told_by_game([int(n) for n in rest.split()])
            elif word == '[open]':
                os.startfile(os.path.join(HERE, 'screenshots'))
            elif self.proc:
                self.again = True
                self.stop()
        if self.done:
            then = self.done[0]
            self.done, self.busy, self.child = None, False, None
            self.play.configure(text='Play', state='normal')
            self.games.lock(False)
            if then:
                then()
        if self.proc and self.proc.poll() is not None:
            self.say(f'Game closed (exit code {self.proc.returncode}).')
            self.proc = None
            self.play['text'] = 'Play'
            self.games.playing = None
            self.games.lock(False)
            if self.again:                                   # Restart in the game's menu
                self.again = False
                self.root.after(200, self.start)
        state = XState()
        found = bool(self.xinput) and self.xinput.XInputGetState(0, ctypes.byref(state)) == 0
        self.padlabel['text'] = f"Xbox-style pad: {'yes' if found else 'none'}\nGameCube adapter: {self.adapter.state}"
        if self.proc:
            lines = pad_lines(xinput_state(state) if found else None, self.adapter.ports)
            for i, line in enumerate(lines):
                if line != self.last[i]:
                    self.send(line)
                    self.last[i] = line
        else:
            self.adapter.stop_rumble()
        self.root.after(8, self.tick)


def lift():
    """the .exe running lift.py, which lives beside it (gamesetup.py starts this as its own process)"""
    args = sys.argv[sys.argv.index('--lift') + 1:]
    out = args[args.index('--out') + 1]
    sys.argv = [os.path.join(HERE, 'lift.py'), *args]
    with open(os.path.join(os.path.dirname(out), 'lift.log'), 'w') as log:   # a windowed program has no output of its own
        sys.stdout = sys.stderr = log
        try:
            runpy.run_path(sys.argv[0], run_name='__main__')
        except Exception:
            traceback.print_exc()
            return 1
    return 0


if __name__ == '__main__':
    if '--lift' in sys.argv:
        sys.exit(lift())
    ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID('GrandAdventurePlus.Recomp')   # own taskbar icon
    root = tk.Tk()
    app = App(root)
    if '--selftest' in sys.argv:        # press Play, answer the first prompt through the gamepad pipe, save a picture, stop
        app.mute = True                 # the sound path runs, but silently
        from PIL import ImageGrab
        def press(bits):
            if app.proc:
                app.send(f'P {bits:x} 0 0 0 0 0 0\n')
        def picture():
            root.attributes('-topmost', True)
            root.update()
            x, y = root.winfo_rootx(), root.winfo_rooty()
            ImageGrab.grab((x, y, x + root.winfo_width(), y + root.winfo_height())).save(os.path.join(HERE, 'frames', 'launcher.png'))
        app.games.wanted['build'] = 'stock'
        app.games.refresh()
        for ms, fn in [(500, app.start), (9000, lambda: press(1)), (9300, lambda: press(0)), (10000, lambda: press(0x100)),
                       (10300, lambda: press(0)), (30000, app.stop), (33000, picture), (34000, app.quit)]:
            root.after(ms, fn)
    elif '--install' in sys.argv:       # install what the chosen discs allow, without asking
        root.after(500, lambda: app.games.install(ask=False))
    elif '--play' in sys.argv:          # start the build chosen last time straight away
        root.after(500, app.start)
    root.mainloop()

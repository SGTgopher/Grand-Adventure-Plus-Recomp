"""Launcher for the recompiled game: which disc to play, display settings, controller help, and gamepad pass-through.
The game is a Windows program of its own (builds/<id>/boot.exe; without the MinGW compiler it is built and run in WSL,
see run.sh) with its own window; this program starts it, stops it, plays its sound and forwards gamepads to it."""
import collections, ctypes, glob, json, os, queue, runpy, shlex, subprocess, sys, threading, time, traceback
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
VERSION = '0.1.5'
CRASHES = os.path.join(HERE, 'crash_logs')                   # one text file for each crash or freeze, the newest ten
ICON = os.path.join(HERE, 'GA_Recomp.ico')
NOWIN = 0x08000000
RESOLUTIONS = {'Native (matches the screen or window)': 0, **{f'{n}x  ({512 * n} x {448 * n})': n for n in range(1, 7)}}
SCREENS = ['Full screen, widescreen', 'Full screen, 4:3', 'Window, 4:3', 'Window, 16:9', 'Window, 21:9']
# window sizes for each shape, small to large; full screen has no use for them and keeps showing the 4:3 ones
WINDOWS = {'4:3': ['640 x 480', '1280 x 960', '1920 x 1440'], '16:9': ['1280 x 720', '1920 x 1080', '2560 x 1440'],
           '21:9': ['1720 x 720', '2560 x 1080', '3440 x 1440']}
COUNTERS = {'Off': 0, 'Top left': 1, 'Top right': 2, 'Bottom left': 3, 'Bottom right': 4}
SMOOTH = {'4x': 4, 'Off': 0, '2x': 2, '8x': 8}                # samples a pixel (multisampling)
# pictures per second when "Set frame cap" is ticked; the game itself always runs at 60.  Up to 60 its own pictures are
# shown (30: every second one); above that the renderer draws in-between ones (interp.h)
OWN_CAPS = {'30': 30, '60': 60}
CAPS = {**OWN_CAPS, 'Match the monitor': 0, **{str(n): n for n in (75, 90, 100, 120, 144, 165, 240)}}
# recoloured textures, made from the player's own game: file of differences in textures/ (diffs.h)
TEXTURES = {'Stock': '', 'Anime Colors (by Remote_Performer2021)': 'anime_colors.bin'}
SHARP = 'Anime Colors, sharp (by Remote_Performer2021)'     # the same, with the pictures of his mod where it has them (sharp.py)
TEXTURES[SHARP] = 'anime_colors.bin'
# GameCube button, XInput pad, keyboard
CONTROLS = [('A', 'A', 'J'), ('B', 'X', 'K'), ('X', 'B', 'L'), ('Y', 'Y', 'I'), ('Z', 'RB', 'H'), ('L / R', 'LT / RT', 'U / O'),
            ('Start', 'Start', 'Enter'), ('Control stick', 'Left stick', 'W A S D'), ('C-stick', 'Right stick', '-'),
            ('D-pad', 'D-pad', 'Arrow keys'), ('Close the game', '-', 'Esc')]


def window_sizes(screen):
    return WINDOWS[screen.split(', ')[1]] if screen.startswith('Window') else WINDOWS['4:3']


def crash_log(code, about, lines):
    """keep what the game said last; returns the file's name"""
    os.makedirs(CRASHES, exist_ok=True)
    name = time.strftime('crash_%Y-%m-%d_%H-%M-%S.txt')
    with open(os.path.join(CRASHES, name), 'w', encoding='utf-8') as f:
        f.write(f'GA+ Recomp {VERSION}, {time.strftime("%Y-%m-%d %H:%M:%S")}\nexit code {code} ({code & 0xffffffff:#x})\n')
        f.write(''.join(f'{k}: {v}\n' for k, v in about.items()) + '\nThe last things the game said:\n' + '\n'.join(lines) + '\n')
    for old in sorted(glob.glob(os.path.join(glob.escape(CRASHES), 'crash_????-??-??_??-??-??.txt')))[:-10]:
        os.remove(old)
    return name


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
        self.reader = None
        look.dress(root)
        self.window = look.Window(root, (('play', 'Play'), ('games', 'Games/Saves'), ('controller', 'Controller')), self.toggle)
        f, discs = self.window.page('play'), self.window.page('games')
        self.play, self.log = self.window.button, self.window.log       # the button says Play, then Stop
        self.play['text'] = 'Play'
        choosers = ttk.Frame(f)
        choosers.grid(row=0, column=0, columnspan=2, sticky='w')
        choosers.columnconfigure(0, minsize=170)
        f.columnconfigure(0, minsize=170)
        f.columnconfigure(1, weight=1)
        self.vars = {}
        for row, (key, label, choices, default) in enumerate([
                ('screen', 'Display', SCREENS, 1), ('res', 'Internal resolution', RESOLUTIONS, 0), ('win', 'Window size', sum(WINDOWS.values(), []), 1),
                ('fps', 'Frame rate cap', CAPS, 2), ('aa', 'Edge smoothing', SMOOTH, 0), ('counter', 'Frame counter', COUNTERS, 0), ('textures', 'Textures', TEXTURES, 0), ('sound', 'Sound', ('On', 'Off'), 0)]):
            row += key in ('fps', 'aa', 'counter', 'textures', 'sound')            # below the checkbox
            names = [n for n in choices if n != SHARP or sharp.have()]
            v = tk.StringVar(value=saved.get(key) if saved.get(key) in names else names[default])
            text = ttk.Label(f, text=label)
            text.grid(row=row + 1, column=0, sticky='w', pady=2)
            box = ttk.Combobox(f, textvariable=v, values=names, state='readonly', width=44)
            box.grid(row=row + 1, column=1, sticky='w', padx=8)
            box.bind('<<ComboboxSelected>>', lambda e: self.save())
            self.vars[key] = v
            if key == 'screen':
                box.bind('<<ComboboxSelected>>', lambda e: (self.show_sizes(), self.save()))
            if key == 'win':
                self.sizebox = box
                self.show_sizes()
            if key == 'textures':
                self.texturebox = box
                self.addbutton = ttk.Button(f, text='Add full-size mod...', command=self.add_menu)
                self.addbutton.grid(row=row + 1, column=2, sticky='w')
            if key == 'fps':
                self.capwidgets = text, self.cap_menu(f, v, box)
        self.vars['generate'] = tk.BooleanVar(value=saved.get('generate') is True)      # off until ticked
        look.tick(tk.Checkbutton, f, text='Set frame cap (increases latency above 60)', variable=self.vars['generate'],
                  command=lambda: (self.show_cap(), self.save())).grid(row=4, column=0, columnspan=2, sticky='w', pady=2)
        self.show_cap()
        self.xinput = load_xinput()
        self.adapter = Adapter()
        self.controller_page(self.window.page('controller'))
        self.games = Games(self, choosers, discs)
        # stock shows them, the patcher takes them out: until you choose, as the build you had
        self.vars['logos'] = tk.BooleanVar(value=saved.get('logos', saved.get('build', 'stock') == 'stock') is True)
        look.tick(tk.Checkbutton, choosers, text='Show the developer credits before the opening movie', variable=self.vars['logos'],
                  command=self.save).grid(row=3, column=0, columnspan=2, sticky='w', pady=(3, 0))
        if not library.have_game('stock'):
            self.say('Choose your discs on the Games/Saves tab and press Install. Grand Adventure is needed, the others add to it.')
            self.window.show('games')
        self.tick()

    def add_menu(self):
        """the texture mod itself: the file as downloaded, or its folder"""
        menu = tk.Menu(self.root, tearoff=False)
        menu.add_command(label='Choose the downloaded file (.rar, .zip)...', command=lambda: self.add_sharp(filedialog.askopenfilename(
            parent=self.root, title="Remote_Performer2021's One Piece Grand Adventure Texture Mod",
            filetypes=[('Archives', '*.rar *.zip *.7z'), ('All files', '*.*')])))
        menu.add_command(label='Choose the unpacked folder...', command=lambda: self.add_sharp(filedialog.askdirectory(
            parent=self.root, title="Remote_Performer2021's One Piece Grand Adventure Texture Mod", mustexist=True)))
        menu.tk_popup(self.addbutton.winfo_rootx(), self.addbutton.winfo_rooty() + self.addbutton.winfo_height())

    def add_sharp(self, source):
        def then():
            self.texturebox['values'] = list(TEXTURES)
            self.vars['textures'].set(SHARP)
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

    def cap_menu(self, f, var, box):
        """a menu in place of the box: a box cannot hold a heading that is not a choice"""
        holder = ttk.Frame(f, width=box.winfo_reqwidth(), height=box.winfo_reqheight())
        holder.grid(**box.grid_info())
        holder.pack_propagate(False)
        box.destroy()
        button = ttk.Menubutton(holder, textvariable=var, style='Field.TMenubutton')
        button.pack(fill='both', expand=True)
        menu = button['menu'] = tk.Menu(button, tearoff=False, disabledforeground=look.INK2)
        self.capmenu = menu
        for name in CAPS:
            if name not in OWN_CAPS and menu.entrycget('end', 'label') in OWN_CAPS:
                menu.add_command(label='Generated frames', state='disabled', font=look.FONT_B)
            menu.add_radiobutton(label=name, value=name, variable=var, command=self.save)
        return button

    def show_sizes(self):
        """the sizes of the chosen window shape; changing the shape keeps small, medium or large, if the screen has room for it"""
        sizes, now = window_sizes(self.vars['screen'].get()), self.vars['win'].get()
        self.sizebox['values'] = sizes
        if now not in sizes:
            at = next(group.index(now) for group in WINDOWS.values() if now in group)
            metric = ctypes.windll.user32.GetSystemMetrics
            room = metric(16), metric(17)                   # inside a maximized window: without title bar and taskbar
            while at and any(int(n) > most for n, most in zip(sizes[at].split(' x '), room)):
                at -= 1
            self.vars['win'].set(sizes[at])

    def show_cap(self):
        """without a cap of your own the game's 60 are shown"""
        text, box = self.capwidgets
        on = self.vars['generate'].get()
        text['state'], box['state'] = ('normal', 'normal') if on else ('disabled', 'disabled')

    def save(self):
        self.saved.update({k: v.get() for k, v in self.vars.items()})
        self.saved.update(self.games.settings())
        for old in ('patcher', 'setup', 'rate'):              # settings of earlier versions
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
        cap = CAPS[s['fps']] if s['generate'] else 60
        env = {'PLAY': '1', 'SCALE': RESOLUTIONS[s['res']], 'WINDOW': s['win'].replace(' ', ''), 'AA': SMOOTH[s['aa']], 'FPS': 60 if cap == 30 else cap,
               'SHOW_FPS': 30 if cap == 30 else 60, 'LOGOS': int(s['logos']), 'AUTOLOAD': 1,
               'COUNTER': COUNTERS[s['counter']]}
        help_line = library.help_line()
        if help_line:
            env['HELPLINE'] = help_line
        if TEXTURES[s['textures']]:
            file = 'textures/' + TEXTURES[s['textures']]
            if os.path.isfile(os.path.join(HERE, file)):
                env['RECOLOUR'] = file
                env['RECOLOUR_STOCK'] = int(self.games.vars['build'].get() == 'stock')      # Grand Adventure+ keeps its own look for some
            if s['textures'] == SHARP and sharp.have():
                env['TEXTURES'] = sharp.folders(self.games.vars['build'].get() == 'stock')
            if 'RECOLOUR' not in env:
                self.say(f'The file {file} is missing: playing with the stock textures.')
        user32 = ctypes.windll.user32
        if s['screen'].startswith('Full screen'):
            user32.SetProcessDPIAware()                     # real pixels, not scaled ones
            env.update(OUT=f'{user32.GetSystemMetrics(0)}x{user32.GetSystemMetrics(1)}', WIDE=int('widescreen' in s['screen']))
        else:
            env['WIDE'] = int(not s['screen'].endswith('4:3'))
        speaker = None
        if s['sound'] == 'On':
            try:
                speaker = Speaker(mute=self.mute)
                env['AUDIO'] = 1
            except OSError as error:
                self.say(f'No sound: {error}')
        native = bool(gamesetup.compiler())
        if native:
            env['MEMCARD'] = card
            os.makedirs(os.path.join(HERE, 'frames'), exist_ok=True)
            cmd = [gamesetup.program(code), os.path.join(HERE, 'builds', code, 'main.dol'), disc]
            env = {**os.environ, **{k: str(v) for k, v in env.items()}}
        else:
            env.update(MEMCARD=shlex.quote(gamesetup.wsl_path(card)), BUILD=code)
            cmd = ['wsl.exe', '-d', gamesetup.DISTRO, '--cd', gamesetup.wsl_path(HERE), '-e', 'bash', '-c',
                   ' '.join(f'{k}={v}' for k, v in env.items()) + f' exec bash run.sh {shlex.quote(disc)}']
            env = None
            if not cap or cap > 60:
                self.say('This WSL build shows at most 60 pictures a second.')
        self.proc = subprocess.Popen(cmd, cwd=HERE, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE if speaker else subprocess.STDOUT, creationflags=NOWIN)
        user32.AllowSetForegroundWindow(self.proc.pid)       # the game window may come to the front
        if speaker:
            threading.Thread(target=self.sound, args=(speaker, self.proc.stderr), daemon=True).start()
        about = {'build': f"{self.games.vars['build'].get()} ({code})", **{k: s[k] for k in ('screen', 'res', 'win', 'aa', 'fps', 'generate', 'textures', 'sound')}}
        self.reader = threading.Thread(target=self.read, args=(self.proc, about), daemon=True)
        self.reader.start()
        self.play['text'] = 'Stop'
        self.games.lock(True)
        self.last = [None] * 4
        self.say('Starting. Press Start to skip the opening movie.')

    def read(self, proc, about):
        started, last, frozen = time.time(), collections.deque(maxlen=400), False
        for raw in proc.stdout:
            line = raw.decode('utf-8', 'replace').replace('\0', '').rstrip()
            if line.startswith('[rumble]'):
                self.adapter.rumble(int(line.split()[1]), line.split()[2] == '1')
                continue
            last.append(f'{time.time() - started:8.1f}  {line}')
            if line.startswith('[host] not responding'):
                frozen = True
            elif line.startswith('[host] going on'):
                frozen = False
            if line.startswith(('[host] window', '[host] frame', '[host] memory', '[host] not responding', '[host] going on', 'STOPPED')) or 'error' in line.lower():
                self.lines.put(line)
        code = proc.wait()
        if code or frozen:
            try:
                self.lines.put(f'The game stopped unexpectedly. Details: crash_logs\\{crash_log(code, about, last)}')
            except OSError as error:
                self.lines.put(f'The crash log could not be written: {error}')

    def sound(self, speaker, pipe):
        speaker.pump(pipe)
        self.lines.put(f'[sound] {speaker.played / 50:.0f} s played, {speaker.dropped} blocks skipped')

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
            self.games.lock(False)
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

"""The launcher's choosers: which game to play (Play tab), your save files (Saves tab) and your discs (Discs tab).  What is not
installed is greyed out, with the disc it needs."""
import os
import time
import tkinter as tk
from tkinter import filedialog, messagebox, simpledialog, ttk

import gamesetup
import library
import look
import macfolder
import memcard

BUILDS = {'stock': 'Stock Grand Adventure', 'two': 'Grand Adventure+', 'ace': 'Grand Adventure+ Saving Ace'}
VOICES = {'jp': 'Japanese', 'en': 'English'}
INTROS = {'gbr': 'Rush', 'gb': '4Kids', 'ga': 'Original', 'none': 'None'}
INTRO_DISC = {'gbr': 'jp', 'gb': 'gb', 'ga': 'en', 'none': 'en'}
USES = {'en': 'Needed for every build.', 'jp': 'Adds build 0.169.0, the Japanese voices and the Rush opening.',
        'gb3': 'Adds Saving Ace 0.169.1 (together with Rush).', 'gb': 'Adds the 4Kids opening.'}


class Games:
    def __init__(self, app, play, games, saves):
        """the frames of the Play, Discs and Saves tabs"""
        self.app, saved = app, app.saved
        old = saved.get('discs', {})
        self.discs = {k: tk.StringVar(value=old.get(k, '')) for k in library.DISCS}
        # what you asked for; the menus show the nearest thing that is installed
        self.wanted = {'build': saved.get('build', 'stock'), 'voice': {'Japanese': 'jp', 'English': 'en'}.get(saved.get('voice'), 'en'),
                       'intro': saved.get('intro', 'ga')}
        self.vars = {k: tk.StringVar() for k in self.wanted}
        self.card = tk.StringVar(value=saved.get('card', ''))
        self.order = list(saved.get('saves', []))                # save files, the first added on top
        self.separate = list(saved.get('separate', []))          # cards on which each build keeps its own save
        self.locked = False
        self.playing = None                                      # the build that is running

        # ---- Play tab
        self.cards = look.Cards(play, lambda v: self.pick('build', v), app.say)
        self.cards.grid(row=0, column=0, columnspan=2, sticky='we', pady=(2, 6))
        self.rows_play = {}
        for n, (key, text) in enumerate((('voice', 'Voices'), ('intro', 'Opening movie'), ('credits', 'Developer credits'), ('textures', 'Textures'), ('card', 'Save file')), 1):
            pick = self.pick_card if key == 'card' else app.choose if key in ('credits', 'textures') else self.pick
            self.rows_play[key] = look.row(play, n, text, 'Anime Colors by Remote_Performer2021' if key == 'textures' else '', pick=lambda v, k=key, p=pick: p(k, v), explain=app.say)
        self.status = ttk.Label(play, style='Small.TLabel', wraplength=660, justify='left')
        self.status.grid(row=12, column=0, columnspan=2, sticky='w', pady=(12, 0))

        # ---- Discs tab
        self.marks, self.rows = {}, {}
        for n, key in enumerate(library.DISCS):
            label = ttk.Label(games, text=library.DISCS[key])
            label.grid(row=2 * n, column=0, sticky='w')
            entry = ttk.Entry(games, textvariable=self.discs[key], font=look.FONT_S)
            entry.grid(row=2 * n, column=1, sticky='we', padx=8)
            button = ttk.Button(games, text='Browse...', command=lambda k=key: self.browse(k))
            button.grid(row=2 * n, column=2)
            self.marks[key] = tk.Label(games, font=look.FONT_S, bg=look.PANEL, anchor='w')
            self.marks[key].grid(row=2 * n + 1, column=1, columnspan=2, sticky='w', padx=6)
            self.rows[key] = label, entry, button
            self.discs[key].trace_add('write', lambda *a: self.refresh())
        games.columnconfigure(1, weight=1)
        self.installbutton = look.big_button(games, 15, command=self.install)
        self.installbutton.grid(row=8, column=0, columnspan=3, sticky='we', pady=(4, 0))
        self.macbutton = ttk.Button(games, text='Make a Mac folder... (experimental)', command=self.mac_folder)
        self.macbutton.grid(row=9, column=0, columnspan=3, sticky='e', pady=(10, 0))
        # ---- Saves tab
        ttk.Label(saves, text=f'Up to {memcard.LIMIT}. Each works in every build; the dot marks the one in use.', style='Small.TLabel').grid(
            row=0, column=0, columnspan=2, sticky='w', pady=(4, 8))
        saves.columnconfigure(0, weight=1)
        self.cardlist = ttk.Frame(saves)
        self.cardlist.grid(row=1, column=0, sticky='nw')
        buttons = ttk.Frame(saves)
        buttons.grid(row=1, column=1, sticky='ne')
        self.cardbuttons = {}
        for n, (text, command) in enumerate((('New...', self.new_card), ('Import...', self.import_card), ('Rename...', self.rename_card),
                                             ('Delete...', self.delete_card))):
            self.cardbuttons[text] = ttk.Button(buttons, text=text, command=command, width=10)
            self.cardbuttons[text].grid(row=n // 2, column=n % 2, padx=2, pady=2)
        logs = ttk.Frame(saves)
        logs.grid(row=2, column=0, columnspan=2, sticky='we', pady=(22, 0))
        logs.columnconfigure(0, weight=1)
        ttk.Label(logs, text='Crash logs', style='Bold.TLabel').grid(row=0, column=0, sticky='w')
        ttk.Label(logs, text='After a crash or freeze a small text file is kept here, the newest ten.', style='Small.TLabel').grid(row=1, column=0, sticky='w')
        self.logs_at = ttk.Label(logs, wraplength=460, justify='left')
        self.logs_at.grid(row=2, column=0, sticky='w', pady=(4, 0))
        ttk.Button(logs, text='Change...', command=self.pick_logs, width=10).grid(row=2, column=1, padx=2)
        ttk.Button(logs, text='Default', command=lambda: self.set_logs(''), width=10).grid(row=2, column=2, padx=2)
        self.set_logs(saved.get('crash_folder', ''), False)
        self.refresh()

    def set_logs(self, folder, keep=True):
        """where crash logs go; '' = crash_logs beside the program"""
        self.app.saved['crash_folder'] = folder
        self.logs_at['text'] = folder or os.path.join(gamesetup.HERE, 'crash_logs')
        if keep:
            self.app.save()

    def pick_logs(self):
        folder = filedialog.askdirectory(parent=self.app.root, title='Where should crash logs go?', mustexist=False)
        if folder:
            self.set_logs(os.path.normpath(folder))

    # ---- what is there
    def good(self):
        """the discs that are chosen and correct"""
        return [k for k, v in self.discs.items() if not library.used_up(k) and library.check(k, v.get())[0]]

    def lacks(self, needs):
        """why something that needs these discs is not there"""
        good = self.good()
        discs = [library.DISCS[k] for k in needs if k not in good and not library.used_up(k)]
        return 'needs ' + ' and '.join(discs) if discs else 'press Install on the Discs tab'

    def name(self, build):
        return BUILDS[build] if build == 'stock' else f'{BUILDS[build]} {library.number(build)}'.strip()

    def fill(self, key, choices):
        """choices: {value: (text, why it is not available or None)}; what is on is the one wanted, else the nearest there is"""
        there = [k for k, (_, why) in choices.items() if not why]
        near = [k for k in there if k != 'none']             # no opening only if you ask for it
        value = self.wanted[key] if self.wanted[key] in there else near[0 if key == 'voice' else -1] if near else ''
        self.vars[key].set(value)
        if key != 'build':
            self.rows_play[key].show([(k, text, why) for k, (text, why) in choices.items()], value, self.fixed())
        return value

    def fixed(self):
        """nothing on the Play tab can be chosen: during an install, not during a game"""
        return self.locked and not self.playing

    def later(self, what):
        if self.playing:
            self.app.say(f'{what}: changes when you stop the game and press Play again.')

    def pick(self, key, value):
        self.wanted[key] = value
        self.refresh()
        self.app.save()
        self.later({'build': 'Version', 'voice': 'Voices', 'intro': 'Opening movie'}[key])

    def pick_card(self, key, value):
        self.card.set(value)
        self.show_cards()
        self.app.save()
        self.later('Save file')

    def refresh(self):
        builds = {k: (self.name(k), None if library.have_game(k) else self.lacks(library.NEEDS[k])) for k in BUILDS}
        build = self.fill('build', builds)
        texts = {'stock': 'The original Grand Adventure', 'two': library.number('two'), 'ace': f'Grand Adventure+ {library.number("ace")}\nwith Ace and Ohm'}
        self.cards.show([(k, {'stock': 'Stock', 'two': 'Grand Adventure+', 'ace': 'Saving Ace'}[k], texts[k], why or '') for k, (_, why) in builds.items()], build, self.fixed())
        plain = build in ('stock', '')                       # the stock game is what it is: English, its own opening
        self.fill('voice', {k: (VOICES[k], 'the stock game is English only' if plain and k == 'jp' else None if plain or library.have_game(build, k)
                                else self.lacks(['en', 'jp'])) for k in VOICES})
        self.fill('intro', {k: (text, 'not in the stock game' if plain and k in INTRO_DISC and k not in ('ga', 'none') else
                                None if library.have_intro(k) else self.lacks([INTRO_DISC[k]])) for k, text in INTROS.items()})
        self.status['text'] = ('Textures, and everything on the Graphics page, change at once, also during a game.\n'
                               'Version, voices, opening movie, developer credits and save file need a restart: Stop, then Play.' if build else 'Choose your discs on the Discs tab and press Install.')
        good = self.good()
        steps, done = library.plan(good), [k for k in self.marks if library.used_up(k)]
        for key, mark in self.marks.items():
            right, text = library.check(key, self.discs[key].get())
            for widget in self.rows[key]:
                widget['state'] = 'disabled' if self.locked or key in done else 'normal'
            if key in done:
                mark.configure(text='\u2714 Installed', fg=look.GOOD, font=look.FONT_B)
            else:
                mark.configure(text=text or USES[key], fg=look.GOOD if right else look.BAD if text else look.INK2, font=look.FONT_S)
        if self.locked:
            return
        self.installbutton.configure(state='normal' if good and (steps or 'en' not in done) else 'disabled', text=(
            'Install' if steps or good and 'en' not in done else 'Install (Grand Battle! Rush is needed too)' if good else 'Everything is installed' if len(done) == len(self.marks) else 'Install (choose a disc first)'))
        self.installbutton['bg'] = look.RED if self.installbutton['state'] == 'normal' else look.OFF
        self.show_cards()

    # ---- memory cards
    def card_names(self):
        there = memcard.cards()
        self.order = [n for n in self.order if n in there]
        self.order += sorted((n for n in there if n not in self.order), key=lambda n: os.stat(memcard.path(n)).st_birthtime)
        return list(self.order)

    def show_cards(self):
        names = self.card_names()
        if not names:                                        # a new player: there is always one to save to
            try:
                names = self.order = [memcard.create('Save 1')]
            except OSError as error:
                self.app.say(f'Cannot make a save file: {error}')
        if self.card.get() not in names:
            self.card.set(names[0] if names else '')
        for widget in self.cardlist.winfo_children():
            widget.destroy()
        for name in names:
            look.tick(tk.Radiobutton, self.cardlist, text=name, value=name, variable=self.card, command=lambda: (self.show_cards(), self.app.save()),
                      state='disabled' if self.locked else 'normal').pack(anchor='w')
        self.rows_play['card'].show([(n, n, '') for n in names], self.card.get(), self.fixed())
        full = len(names) >= memcard.LIMIT
        for text, button in self.cardbuttons.items():
            off = self.locked or (full if text in ('New...', 'Import...') else False if names else True)
            button['state'] = 'disabled' if off else 'normal'

    def active_card(self):
        """the memory card image the game is given"""
        if self.card.get() not in memcard.cards():
            self.show_cards()                                # picks another, or makes one
        name, stock = self.card.get(), self.vars['build'].get() == 'stock'
        times = memcard.two_saves(name)
        if times and name not in self.separate:
            self.choose_save(name, times)
        memcard.fit(name, stock)
        return memcard.path(name)

    def choose_save(self, name, times):
        """a card that came with a stock save and a Grand Adventure+ save: one of them for every build, or each its own"""
        newer = times[0] > times[1]                              # is the stock one the newer?
        texts = [f'{what}, saved {time.strftime("%Y-%m-%d %H:%M", time.gmtime(946684800 + t))}' for what, t in
                 zip(('the stock save', 'the Grand Adventure+ save'), times)]
        if messagebox.askyesno('Two saves in this file', f'"{name}" holds {texts[0]}, and {texts[1]}.\n\nUse the newer one, '
                               f'{"the stock save" if newer else "the Grand Adventure+ save"}, in every build? A copy of the card as it is now is '
                               'kept in saves\\deleted.\n\nNo: each build goes on using its own save.', parent=self.app.root):
            self.app.say(f'One save for every build now; the card as it was is in {memcard.keep_one(name, newer)}')
        else:
            self.separate.append(name)

    def ask_name(self, title, start):
        return simpledialog.askstring(title, 'Name of the save file:', initialvalue=start, parent=self.app.root)

    def card_action(self, action):
        try:
            action()
        except (OSError, ValueError) as error:
            messagebox.showerror('Save file', str(error), parent=self.app.root)
        self.show_cards()
        self.app.save()

    def free_name(self, base):
        names = [c.lower() for c in memcard.cards()]
        return next(n for n in [base, *(f'{base} {i}' for i in range(2, 20))] if n.lower() not in names)

    def new_card(self):
        name = self.ask_name('New save file', self.free_name('Save'))
        if name is not None:
            self.card_action(lambda: self.card.set(memcard.create(name)))

    def import_card(self):
        source = filedialog.askopenfilename(parent=self.app.root, title='Import a save (.gci) or a memory card (.raw)',
                                            filetypes=[('Memory cards and saves', '*.raw *.mcd *.mci *.bin *.gci'), ('All files', '*.*')])
        if not source:
            return
        save = source.lower().endswith('.gci')                   # a .gci becomes a new card that holds it

        def take():
            memcard.read_save(source) if save else memcard.check_image(source)
            name = self.ask_name('Import save file', self.free_name(os.path.splitext(os.path.basename(source))[0][:28]))
            if name is not None:
                self.card.set((memcard.import_save if save else memcard.import_image)(source, name))
        self.card_action(take)

    def rename_card(self):
        old = self.card.get()
        name = self.ask_name('Rename save file', old)
        if name is not None:
            def take():
                new = memcard.rename(old, name)
                self.order = [new if n == old else n for n in self.order]        # keeps its place
                self.separate = [new if n == old else n for n in self.separate]
                self.card.set(new)
            self.card_action(take)

    def delete_card(self):
        name = self.card.get()
        if messagebox.askyesno('Delete save file', f'Delete "{name}"?\n\nA copy is kept in saves\\deleted.',
                               icon='warning', default='no', parent=self.app.root):
            self.card_action(lambda: self.app.say(f'Deleted; a copy is in {memcard.delete(name)}'))

    def lock(self, locked):
        self.locked = locked
        self.installbutton['state'] = 'disabled'
        self.refresh()
        self.show_cards()
        self.app.show_choices()

    def settings(self):
        return {'discs': {k: v.get().strip() for k, v in self.discs.items()}, 'build': self.wanted['build'],
                'voice': VOICES[self.wanted['voice']], 'intro': self.wanted['intro'], 'card': self.card.get(), 'saves': self.card_names(),
                'separate': [c for c in self.separate if c in memcard.cards()]}

    # ---- actions
    def browse(self, key):
        path = filedialog.askopenfilename(parent=self.app.root, title=f'Your {library.DISCS[key]} disc image',
                                          filetypes=[('GameCube disc images', '*.iso *.gcm'), ('All files', '*.*')],
                                          initialdir=os.path.dirname(self.discs[key].get()) or None)
        if path:
            self.discs[key].set(os.path.normpath(path))
            self.app.save()

    def install(self, ask=True):
        good = self.good()
        steps = library.plan(good)
        if not library.have_game('stock') and 'en' not in good:
            messagebox.showinfo('Install', 'Every build needs Grand Adventure (US). Choose that disc too.', parent=self.app.root)
            return
        if not steps:
            return
        if gamesetup.folder_trouble():
            messagebox.showerror('Install', gamesetup.folder_trouble(), parent=self.app.root)
            return
        minutes = 2 + sum({'two': 6, 'ace': 3}.get(kind, 0) for kind, _ in steps)
        if ask and minutes > 2 and not messagebox.askokcancel(
                'Install', f'This makes every build your discs allow, in about {minutes} minutes (longer on a slower PC). It needs about 11 GB of free '
                           'space while it works and keeps up to 5 GB. Your discs are not changed. Start now?', parent=self.app.root):
            return
        say, discs = self.app.lines.put, {k: self.discs[k].get().strip().strip('"') for k in good}
        self.app.busy_with(lambda: library.install(steps, discs, say, lambda text: say(('step', text)), self.app.helper), 'Installing...')

    def mac_folder(self):
        """everything an Intel Mac needs to compile and play what is installed here"""
        if self.app.busy or self.playing:
            self.app.say('Stop the game, or wait for the setup to finish, first.')
            return
        if not library.have_game('stock'):
            self.app.say('Install your games first; the Mac folder is made from them.')
            return
        if not messagebox.askokcancel('Mac folder', f'This makes a folder "{macfolder.NAME}" (about 2 GB) with the games installed here, for you to copy to an Intel Mac. The Mac then makes '
                                      'its own program from it.\n\nExperimental. The folder holds your game data: keep it to yourself.\n\nChoose where to put it.', parent=self.app.root):
            return
        place = filedialog.askdirectory(parent=self.app.root, title='Where should the Mac folder go?', mustexist=True)
        if place:
            out = os.path.normpath(place if os.path.basename(os.path.normpath(place)) == macfolder.NAME else os.path.join(place, macfolder.NAME))
            self.app.busy_with(lambda: macfolder.make(out, self.app.lines.put), 'Making the Mac folder...')

    def play(self):
        """(game code, disc) to start now, or None"""
        build, voice, intro = (self.vars[k].get() for k in ('build', 'voice', 'intro'))
        if not build:
            self.app.say('Nothing is installed yet. Choose your discs on the Discs tab and press Install.')
            self.app.window.show('discs')
            return None
        code, disc = library.compose(build, voice, intro)
        if gamesetup.is_current(code):
            return code, disc
        # the recomp itself was updated, or an install was interrupted
        self.app.say('The game program has to be made again (a few minutes, once for everything that is installed).')
        work = lambda: library.build(self.app.lines.put)
        self.app.busy_with(work, 'Preparing...', then=self.app.start)
        return None

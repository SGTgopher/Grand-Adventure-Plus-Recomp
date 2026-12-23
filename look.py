"""The launcher's looks, the same as the Grand Adventure+ patcher's: the cover's parchment and logo (gui_art.py, a copy of
the patcher's), its colours, and tan tabs over a cream panel."""
import tkinter as tk
from tkinter import font as tkfont, ttk

INK, INK2 = '#4a2c12', '#7a5230'           # dark / mid brown text
CREAM, CREAM2 = '#fbf6e8', '#efe4c8'       # entry and log background, button face
PANEL, FADED = '#f7f0dc', '#b8a888'        # panel, greyed-out text
GOOD, BAD = '#2f7d1e', '#c8201a'              # a disc that is right, one that is wrong
OFF = '#a8988a'                               # a big button with nothing to do
RED, RED_HOT = '#9c2a1a', '#b8402a'          # the big buttons, and pointed at
TAB_OFF, TAB_HOT = '#e6d6b0', '#eee2c4'      # the tabs behind, and pointed at (the chosen one is the panel's colour)
FONT, FONT_B, FONT_S = ('Segoe UI', 10), ('Segoe UI', 10, 'bold'), ('Segoe UI', 9)


def dress(root):
    """colours for every widget made after this"""
    style = ttk.Style(root)
    style.theme_use('clam')
    style.configure('.', background=PANEL, foreground=INK, font=FONT, bordercolor=INK2, lightcolor=CREAM2, darkcolor=CREAM2,
                    troughcolor=CREAM2, focuscolor=INK2, insertcolor=INK, selectbackground=RED, selectforeground='white')
    style.map('.', foreground=[('disabled', FADED)], background=[('disabled', PANEL)])
    style.configure('Bold.TLabel', font=FONT_B)
    style.configure('Small.TLabel', font=FONT_S, foreground=INK2)
    style.configure('TLabelframe.Label', font=FONT_B)
    for kind in ('TCombobox', 'TEntry'):
        style.configure(kind, fieldbackground=CREAM, background=CREAM2, arrowcolor=INK, padding=2)
        style.map(kind, fieldbackground=[('disabled', CREAM2), ('readonly', CREAM)], foreground=[('disabled', FADED)],
                  selectbackground=[('readonly', CREAM)], selectforeground=[('disabled', FADED), ('readonly', INK)],
                  background=[('active', CREAM)], arrowcolor=[('disabled', FADED)])
    for kind in ('TButton', 'TMenubutton'):
        style.configure(kind, background=CREAM2, padding=(8, 2), arrowcolor=INK, relief='raised')
        style.map(kind, background=[('disabled', PANEL), ('active', CREAM)], arrowcolor=[('disabled', FADED)])
    style.configure('Field.TMenubutton', background=CREAM, padding=(3, 0), relief='raised', borderwidth=1, font='TkTextFont')     # looks like the boxes around it
    style.map('Field.TMenubutton', background=[('disabled', CREAM2)])
    for option, value in (('background', CREAM), ('foreground', INK), ('selectBackground', RED), ('selectForeground', 'white')):
        root.option_add('*TCombobox*Listbox.' + option, value)
        root.option_add('*Listbox.' + option, value)
    for option, value in (('background', CREAM), ('foreground', INK), ('activeBackground', RED), ('activeForeground', 'white'),
                          ('disabledForeground', FADED), ('selectColor', INK)):
        root.option_add('*Menu.' + option, value)


def tick(kind, parent, **options):
    """a tk.Checkbutton or tk.Radiobutton on the panel"""
    return kind(parent, bg=PANEL, fg=INK, activebackground=PANEL, activeforeground=INK, selectcolor=CREAM, disabledforeground=FADED,
                highlightthickness=0, bd=0, font=FONT, **options)


def big_button(parent, size, **options):
    return tk.Button(parent, font=('Segoe UI', size, 'bold'), bg=RED, fg='white', activebackground=RED_HOT, activeforeground='white',
                     disabledforeground='#efe4c8', relief='raised', bd=2, **options)


class Window:
    """parchment, logo, tabs, one big button and a log"""
    def __init__(self, root, tabs, command):
        try:
            import gui_art
            w, h = gui_art.BACK_SIZE
            self.back, self.logo = tk.PhotoImage(data=''.join(gui_art.BACK)), tk.PhotoImage(data=''.join(gui_art.LOGO))
        except (ImportError, tk.TclError):                  # no art: plain parchment colour
            w, h, self.back, self.logo = 780, 842, None, None
        root.resizable(False, False)
        c = self.canvas = tk.Canvas(root, width=w, height=h, highlightthickness=0, bg='#efe3c6')
        c.pack()
        if self.back:
            c.create_image(0, 0, image=self.back, anchor='nw')
            c.create_image(w // 2, 8, image=self.logo, anchor='n')
        under = 8 + (self.logo.height() if self.logo else 170) + 2
        c.create_text(w // 2, under, text='Recomp Launcher', fill=INK2, font=('Segoe UI', 11, 'italic'), anchor='n')
        x0, x1, top, tab = 32, w - 32, under + 30, 32
        y0, y1 = top + tab, 668
        self.panel, self.box = c.create_rectangle(x0, y0, x1, y1, fill=PANEL, outline=INK2), (x0, y0, x1, y1)
        bold = tkfont.Font(family='Segoe UI', size=11, weight='bold')
        wide = (x1 - x0 - 6 * (len(tabs) - 1)) / len(tabs)
        self.tabs, self.pages, self.chosen = {}, {}, None
        for n, (key, text) in enumerate(tabs):
            x, tag = x0 + n * (wide + 6), 'tab_' + key
            shape = c.create_polygon(x, y0, x, top + 6, x + 6, top, x + wide - 6, top, x + wide, top + 6, x + wide, y0,
                                     outline=INK2, tags=tag)
            label = c.create_text(x + wide / 2, top + tab / 2 + 1, text=text, font=bold, tags=tag)
            c.tag_bind(tag, '<Button-1>', lambda e, k=key: self.show(k))
            c.tag_bind(tag, '<Enter>', lambda e, k=key: self.point(k, True))
            c.tag_bind(tag, '<Leave>', lambda e, k=key: self.point(k, False))
            page = ttk.Frame(root)
            self.tabs[key] = shape, label
            self.pages[key] = page, c.create_window(x0 + 14, y0 + 10, window=page, anchor='nw', width=x1 - x0 - 28, height=y1 - y0 - 18)
        self.gap = c.create_line(0, y0, 0, y0, fill=PANEL)      # hides the panel's edge under the chosen tab
        self.spans = {key: (x0 + n * (wide + 6), x0 + n * (wide + 6) + wide) for n, (key, _) in enumerate(tabs)}
        self.button = big_button(root, 16, command=command)
        self.first = tabs[0][0]                             # the big button belongs to this tab
        self.place = c.create_window(x0, y1 + 8, window=self.button, anchor='nw', width=x1 - x0, height=50)
        frame = tk.Frame(root, bg=INK2)
        self.log = tk.Text(frame, state='disabled', wrap='word', font=FONT_S, bg=CREAM, fg=INK, relief='flat', bd=4, highlightthickness=0)
        bar = tk.Scrollbar(frame, command=self.log.yview)
        self.log.configure(yscrollcommand=bar.set)
        bar.pack(side='right', fill='y')
        self.log.pack(side='left', fill='both', expand=True, padx=1, pady=1)
        c.create_window(x0, y1 + 66, window=frame, anchor='nw', width=x1 - x0, height=h - y1 - 66 - 14)
        self.show(tabs[0][0])

    def page(self, key):
        return self.pages[key][0]

    def point(self, key, inside):
        self.canvas.configure(cursor='hand2' if inside else '')
        if key != self.chosen:
            self.canvas.itemconfigure(self.tabs[key][0], fill=TAB_HOT if inside else TAB_OFF)

    def show(self, key):
        self.chosen = key
        x0, y0, x1, y1 = self.box
        y1 += 0 if key == self.first else 58                # the other tabs use the button's room
        self.canvas.coords(self.panel, x0, y0, x1, y1)
        self.canvas.itemconfigure(self.place, state='normal' if key == self.first else 'hidden')
        self.canvas.itemconfigure(self.pages[key][1], height=y1 - y0 - 18)
        self.canvas.coords(self.gap, self.spans[key][0] + 1, y0, self.spans[key][1], y0)
        for k, (shape, label) in self.tabs.items():
            self.canvas.itemconfigure(shape, fill=PANEL if k == key else TAB_OFF)
            self.canvas.itemconfigure(label, fill=INK if k == key else INK2)
            self.canvas.itemconfigure(self.pages[k][1], state='normal' if k == key else 'hidden')

"""The save files for the Mac launcher and play.sh.  memcard.py is the Windows launcher's, unchanged; this adds which one is in use and
in what order they were added (saves/launcher.json), and a command line:  python3 -I cards.py <command> ...   Answers are JSON."""
import json, os, sys, time, types

LAUNCHER = os.path.dirname(os.path.abspath(__file__))
HOME = os.environ.get('GA_HOME') or os.getcwd()                  # the folder that holds Play.command; its callers go there first
sys.modules['gamesetup'] = types.SimpleNamespace(HERE=HOME)      # all that memcard.py wants of it
sys.dont_write_bytecode = True
sys.path.insert(0, LAUNCHER)
import memcard

KEPT = 'before_first_mac_game'                                   # play.sh's copy of the first save: stays there, is not one to play with
STATE = os.path.join(memcard.FOLDER, 'launcher.json')
all_cards = memcard.cards
memcard.cards = lambda: [n for n in all_cards() if n != KEPT]


def load():
    try:
        with open(STATE, encoding='utf-8') as f:
            state = json.load(f)
    except (OSError, ValueError):
        state = {}
    if not isinstance(state, dict):
        state = {}
    there = memcard.cards()
    order = [n for n in state.get('order', []) if n in there]
    order += sorted((n for n in there if n not in order), key=lambda n: getattr(os.stat(memcard.path(n)), 'st_birthtime', 0))
    if not order:                                                # a new player: there is always one to save to
        order = [memcard.create('Save 1')]
    active = state.get('active')
    return {'active': active if active in order else order[0], 'order': order, 'separate': [n for n in state.get('separate', []) if n in order]}


def store(state):
    with open(STATE + '.new', 'w', encoding='utf-8') as f:
        json.dump(state, f, ensure_ascii=False, indent=1)
    os.replace(STATE + '.new', STATE)


def free_name(base):
    names = [n.lower() for n in all_cards()]
    return next(n for n in [base, *(f'{base} {i}' for i in range(2, 99))] if n.lower() not in names)


def fresh(name):
    """memcard's check knows the cards in the list; nothing else in the folder may be written over either"""
    name = memcard.check_name(name)
    if name.startswith('.') or os.path.lexists(memcard.path(name)):
        raise ValueError(f'the name "{name}" cannot be used')
    return name


def about(name):
    """what is on it, in a few words"""
    try:
        with open(memcard.path(name), 'rb') as f:
            card = f.read()
        (d, *_), (t, *_) = memcard._tables(card)
        found = [memcard._find(card, d, t, code) for code in memcard.CODES.values()]
    except ValueError as error:
        return str(error)
    when = [f[2] for f in found if f]                            # the console's clock: seconds since 2000, without a time zone
    if not when:
        return 'no save yet'
    if max(when) < 86400:                                        # no clock was set
        return 'a save without a date' if len(when) == 1 else 'two saves without dates'
    return ('two saves, the newer ' if len(when) == 2 else 'saved ') + time.strftime('%d %b %Y, %H:%M', time.gmtime(946684800 + max(when))).lstrip('0')


def two(state):
    """for a card with a stock and a Grand Adventure+ save of which none was chosen: which is newer, and when both were written"""
    name = state['active']
    try:
        times = None if name in state['separate'] else memcard.two_saves(name)
    except ValueError:
        times = None
    if not times:
        return None
    stock, plus = (time.strftime('%Y-%m-%d %H:%M', time.gmtime(946684800 + t)) for t in times)
    return {'newer': 'stock' if times[0] > times[1] else 'plus', 'stock': stock, 'plus': plus}


def run(command, *args):
    state = load()
    said = ''
    if command == 'use':
        if args[0] not in state['order']:
            raise ValueError(f'there is no save file called "{args[0]}"')
        state['active'] = args[0]
    elif command == 'next':
        state['active'] = state['order'][(state['order'].index(state['active']) + 1) % len(state['order'])]
    elif command == 'new':
        state['active'] = memcard.create(fresh(args[0]))
    elif command == 'check':                                     # may this file be imported, and what to call it
        source = args[0]
        memcard._room()
        memcard.read_save(source) if source.lower().endswith('.gci') else memcard.check_image(source)
        said = free_name(os.path.splitext(os.path.basename(source))[0][:28].strip() or 'Save')
    elif command == 'import':
        source, name = args[0], fresh(args[1])
        state['active'] = (memcard.import_save if source.lower().endswith('.gci') else memcard.import_image)(source, name)
        os.chmod(memcard.path(name), 0o644)
    elif command == 'rename':
        old, new = args[0], args[1]
        if memcard.check_name(new, renaming=old).lower() != old.lower():
            fresh(new)
        new = memcard.rename(old, new)
        for key in 'order', 'separate':                          # keeps its place
            state[key] = [new if n == old else n for n in state[key]]
        state['active'] = new if state['active'] == old else state['active']
    elif command == 'delete':
        said = os.path.relpath(memcard.delete(args[0]), HOME)
    elif command == 'keep':                                      # one of a card's two saves for every build
        said = os.path.relpath(memcard.keep_one(state['active'], args[0] == 'stock'), HOME)
    elif command == 'separate':
        state['separate'].append(state['active'])
    elif command == 'prepare':                                   # for play.sh: the card, with the save this build looks for
        memcard.fit(state['active'], args[0] == 'stock')
        store(state)
        sys.stdout.buffer.write(os.fsencode(os.path.relpath(memcard.path(state['active']), HOME)))
        return None
    elif command != 'list':
        raise ValueError(f'unknown command {command}')
    if command != 'list':
        there = memcard.cards()
        state['order'] += [n for n in [state['active']] if n in there and n not in state['order']]
        store(state)
        state = load()
        store(state)
    return {'names': state['order'], 'active': state['active'], 'about': {n: about(n) for n in state['order']}, 'said': said,
            'full': len(state['order']) >= memcard.LIMIT, 'limit': memcard.LIMIT, 'free': free_name('Save'), 'two': two(state)}


if __name__ == '__main__':
    try:
        answer = run(*sys.argv[1:])
        if answer:
            print(json.dumps(answer))
    except (OSError, ValueError, IndexError) as error:
        if sys.argv[1:2] == ['prepare']:
            sys.exit(f'STOPPED: Save file: {error}')
        print(json.dumps({'error': str(error)}))
        sys.exit(1)

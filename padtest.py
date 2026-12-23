"""Controller path without hardware: decode made-up adapter reports, then feed four controllers into the game."""
import subprocess, sys, threading, time
import gcadapter, launcher

def report(ports):
    r = bytearray([0x21])
    for p in ports:
        r += bytes(p) if p else bytes(9)
    return bytes(r)

origin = [None] * 4
rest = (0x10, 0, 0, 128, 130, 127, 126, 30, 28)
gcadapter.parse(report([rest, None, rest, None]), origin)          # first sight: resting position
got = gcadapter.parse(report([(0x10, 0x01 | 0x80, 0x02, 228, 30, 127, 126, 230, 28), None, rest, None]), origin)
assert got[0] == (0x100 | 0x8 | 0x10, 100, -100, 0, 0, 200, 0), got[0]   # A, up, Z, stick right-down, L pressed
assert got[1] is None and got[2] == (0,) * 7 and got[3] is None
print('decoding: ok')
lines = launcher.pad_lines(None, got)
assert lines[0] == 'P 118 100 -100 0 0 200 0\n' and lines[1] == 'C 1 -\n' and lines[2] == 'C 2 0 0 0 0 0 0 0\n'
print('launcher lines: ok')

cmd = ['wsl.exe', '-d', 'Ubuntu-24.04', '--cd', launcher.wsl_path(launcher.HERE), '-e', 'bash', '-c',
       'PLAY=1 SCALE=1 PADLOG=1 timeout 60 bash run.sh']
game = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
def feed():
    time.sleep(8)
    for text in ['P 100 50 -50 0 0 10 20\nC 1 200 -100 100 0 0 0 0\nC 3 1000 0 0 0 0 255 0\n', 'C 3 -\n', 'Q\n']:
        game.stdin.write(text.encode()); game.stdin.flush()
        time.sleep(3)
threading.Thread(target=feed, daemon=True).start()
for raw in game.stdout:
    line = raw.decode('utf-8', 'replace').rstrip()
    if line.startswith(('[pad]', 'STOPPED', '[rumble]')):
        print(line)
print('game exit code', game.wait())

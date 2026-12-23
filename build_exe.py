"""Make "GA+ Recomp.exe" (the launcher, with the patcher's icon) in this folder.  Needs PyInstaller.

  python build_exe.py"""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(HERE, 'builds', 'pyinstaller')

subprocess.run([sys.executable, '-m', 'PyInstaller', '--noconfirm', '--onefile', '--windowed', '--name', 'GA+ Recomp',
                '--icon', os.path.join(HERE, 'GA_Recomp.ico'), '--hidden-import', 'bisect', '--hidden-import', 'collections',
                '--exclude-module', 'PIL', '--exclude-module', 'numpy',
                '--distpath', HERE, '--workpath', WORK, '--specpath', WORK, os.path.join(HERE, 'launcher.py')], check=True, cwd=HERE)

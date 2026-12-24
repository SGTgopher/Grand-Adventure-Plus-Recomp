"""The full-size pictures of Remote_Performer2021's texture mod, from the player's own download of it.

GA+ Recomp does not come with them: the launcher's "Add full-size mod..." takes the downloaded archive or the folder it was
unpacked to and copies the pictures to sharp_textures (texpack.h draws them).  Grand Adventure+ has some of these textures under
other names, and its own Smoker: the two tables below."""
import os
import re
import shutil
import subprocess
import tempfile

from gamesetup import HERE

FOLDER = os.path.join(HERE, 'sharp_textures')
STOCK_ONLY = 'stock_only'                                    # folder in it: for the stock game only
NAME = re.compile(r'tex1_\d+x\d+_[0-9a-f]{16}(_[0-9a-f]{16})?_\d+\.png', re.I)
# a texture of the disc: Grand Adventure+'s names for it (new costumes, Japanese models)
ALSO = {
    '128x128_9661085b5c708d9c_14': ['128x128_3400cf5502791771_14'],
    '128x128_b9294c1083f0b446_14': ['128x128_541f12c2d0f8fc67_14'],
    '128x128_52bff8da8fe236da_14': ['128x128_9546bc15e9e1bdc0_14'],
    '128x64_070248a4de7ecafe_14': ['128x64_0300b0625869c680_14'],
    '128x64_6e4d4915e81193f5_14': ['128x64_d02e0926de8476c0_14'],
    '256x128_c9c1b30296809c4b_14': ['256x128_9b4d551d4ef859c1_14'],
    '256x128_6f2da7c5d0ac6ab7_14': ['256x128_aa0b4b906ff20eac_14'],
    '256x128_edee712022e3c653_14': ['256x128_aaa8b0807655659d_14'],
    '256x128_0755f38bf0607fcc_14': ['256x128_c0a5f2ed066a89f8_14'],
    '256x128_237a74c4e1f6ddc7_14': ['256x128_f255f667e099b1f7_14'],
    '256x256_ca9ba4d094eb06e9_14': ['256x256_526d0d8ef6b5e2ec_14'],
    '256x256_a3ae4f776ce64eca_14': ['256x256_606eb92d03afbea7_14'],
    '256x256_4655f10f7293ca3d_14': ['256x256_6c0fab95784cfde7_14'],
    '256x256_342758591210c751_14': ['256x256_b89761568707dad9_14'],
    '256x256_3c406956a00107f1_14': ['256x256_ddda0fd25a8023d5_14'],
    '64x64_ef271dbace3456ac_14': ['64x64_22e0e7a5cd91d1f3_14'],
    '64x64_2e78a844569967b6_14': ['64x64_41817859787c00ea_14'],
    '64x64_a80c15b1a1070716_14': ['64x64_4d3a6cc1c3eb3b02_14'],
    '64x64_72da90a82185c1fa_14': ['64x64_630052114d7cb46a_14'],
    '64x64_e02398724bfd3f40_14': ['64x64_a768a889623dec4d_14', '64x64_bb1e7765444e22aa_14', '64x64_c7589ccea99e1f2a_14'],
    '64x64_95358e5e112c09c2_14': ['64x64_b0cac9a94bafa511_14'],
    # Luffy's costume 7, which has the mod's outfit as its own textures (0.164)
    '256x256_48d0ef285e8079fa_14': ['256x256_2b8dab3a02a2f1c1_14'],
    '64x32_402fac22c8c092ee_14': ['64x32_6cd95321f0b784de_14'],
    '16x16_8e496c800e029001_14': ['16x16_b71fbc59660b33dd_14'],
    '64x128_07ecd41fa9bc9265_14': ['64x128_d8ec11395cd23009_14'],
    '64x128_b37e932336a5750b_14': ['64x128_d69810d9238e0b74_14'],
    '64x64_a720c4c81b42a4af_14': ['64x64_4099133474b2ba46_14'],
    '128x64_75883c27066f9849_5': ['128x64_ad8cbf68e06ae18d_5'],
    '64x69_1da9e33c7fcd2c5c_ded4ffe28253f46e_9': ['64x69_0983710ce94564c8_1fc8daad42e57b14_9'],
    '64x69_7c95090d9b39a0a6_57f3abc63ad7e5fd_9': ['64x69_f3d603785c8390ff_55d75144dcb7f0b6_9'],
    '128x64_823e7fa29304debf_14': ['128x64_58b5a376ec9354b4_14'],
    '296x344_d359760238feb59b_290788abada5bf2a_9': ['296x344_137b64176f2ff41a_2a3c0a4f9eef0fde_9'],
    '208x372_2f4cc2ffe61b7f01_93996e0c379a23c2_9': ['208x372_5d8ac6c6f981c9a4_22552d86524c6ecc_9'],
}
# where Grand Adventure+'s own texture stays visible, x-y-width-height on the texture: the tattoo on Ace's second costume
KEEP = {'256x256_b89761568707dad9_14': '212-5-21-51'}
SMOKER = {
    '128x128_2ad90081d35e3e8b_14',
    '128x128_98ed4f5a94887fa1_14',
    '128x32_6a309b1eb487f8a1_14',
    '16x64_4b893da3eda4a08f_14',
    '256x256_7ff7a9c18ddea7c7_14',
    '256x417_7c403b01790e6812_68a7f9bbf265b666_9',
    '320x296_4a2cb958e37d37ad_a889993bb7f3e3ce_9',
    '40x47_414e37e4f509a9a0_790b569a01ab9f14_9',
    '64x128_95c9144ef85d6a1a_14',
    '64x32_b0792ec3d977e342_14',
}


def have():
    """is the mod added?"""
    try:
        return any(NAME.match(f) for f in os.listdir(FOLDER))
    except OSError:
        return False


def refresh():
    """a mod added before ALSO got new names: give those textures their pictures too"""
    for name, others in ALSO.items():
        path = os.path.join(FOLDER, f'tex1_{name}.png')
        for other in others:
            new = os.path.join(FOLDER, f'tex1_{other}{".keep" + KEEP[other] if other in KEEP else ""}.png')
            if os.path.exists(path) and not os.path.exists(new):
                shutil.copyfile(path, new)


def folders(stock):
    """what the game is given (TEXTURES)"""
    refresh()
    name = os.path.basename(FOLDER)
    return f'{name},{name}/{STOCK_ONLY}' if stock else name


def usable(path):
    """a PNG the game can read: 8 bits a channel, not interlaced"""
    with open(path, 'rb') as f:
        h = f.read(33)
    return len(h) == 33 and h[:8] == b'\x89PNG\r\n\x1a\n' and h[24] == 8 and h[28] == 0


def unpack(archive, folder):
    """.rar, .zip or .7z, with the tar that comes with Windows"""
    tar = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'System32', 'tar.exe')
    try:
        r = subprocess.run([tar, '-xf', os.path.abspath(archive), '-C', folder], capture_output=True, creationflags=0x08000000)
    except OSError:
        r = None
    if r is None or r.returncode:
        raise ValueError('Windows cannot unpack this file here. Unpack it with 7-Zip or WinRAR, then choose the unpacked folder.')


def add(source, say=print):
    """copy the pictures of the mod (archive or folder) to FOLDER; returns how many"""
    new = FOLDER + '.new'
    with tempfile.TemporaryDirectory(dir=HERE, prefix='unpack_') as temp:
        if not os.path.isdir(source):
            say('Unpacking the texture mod...')
            unpack(source, temp)
            source = temp
        found = {}
        for folder, _, files in os.walk(source):
            for f in files:
                path = os.path.join(folder, f)
                if NAME.fullmatch(f) and not os.path.islink(path) and usable(path):
                    found.setdefault(f.lower()[5:-4], path)
        known = [*ALSO, *SMOKER]
        if sum(k in found for k in known) < len(known) / 2:
            raise ValueError("this is not Remote_Performer2021's One Piece Grand Adventure Texture Mod: its pictures were not found.")
        shutil.rmtree(new, ignore_errors=True)
        os.makedirs(os.path.join(new, STOCK_ONLY))
        for name, path in found.items():
            shutil.copyfile(path, os.path.join(new, STOCK_ONLY if name in SMOKER else '', f'tex1_{name}.png'))
            for other in ALSO.get(name, ()):
                keep = '.keep' + KEEP[other] if other in KEEP else ''
                shutil.copyfile(path, os.path.join(new, f'tex1_{other}{keep}.png'))
    shutil.rmtree(FOLDER, ignore_errors=True)
    os.rename(new, FOLDER)
    say(f'Added {len(found)} pictures of the texture mod.')
    return len(found)


if __name__ == '__main__':
    import sys
    add(sys.argv[1])

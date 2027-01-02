#!/usr/bin/env python3
"""Stage four macOS boot files from an existing, extracted TB710FU A-slot ESP.

The output is an overlay, not a filesystem image. Never open a device or modify
the source ESP. The original Android payload, firmware and CPU topology stay local.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import tomllib

from tb710fu_memory import prepare_pair, publish_stage, require

MENU = Path('EFI/TB710FU/MENU.EFI')
APP = MENU.with_name('TBMEM.EFI')
ANDROID = MENU.with_name('ANDROID.IMG')
CFG = Path('EFI/UniXNU/unixnu.toml')
ADT = CFG.parent/'Payloads/kernel.macho.adt'


def digest(blob):
    return hashlib.sha256(blob).hexdigest()


def menu_ok(blob, ram):
    return (blob[:2] == b'MZ' and f'TB710FU ESP macos {ram} GiB'.encode('ascii') in blob and
            r'\EFI\TB710FU\ANDROID.IMG'.encode('utf-16le') in blob)


def stage(source, firmware, output):
    """Use only the board-specific ADT already paired with this ESP."""
    require(not output.exists() and not output.is_symlink(), 'use a new output directory')
    source = source.resolve(strict=True)
    require(source not in output.resolve().parents, 'select an output outside the source ESP')
    record = json.loads((firmware/'profile.json').read_bytes())
    ram = record['memory']['ram_gib']
    require(ram in (8,12) and record['os'] == 'macos' and record['layout'] == 'esp', 'wrong profile')
    menu, app = [(firmware/p.name).read_bytes() for p in (MENU, APP)]
    require(menu_ok(menu, ram) and digest(menu) == record['menu_sha256'] and
            digest(app) == record['tbmem_sha256'] and app[:2] == b'MZ' and
            r'\EFI\TB710FU\TBMEM.EFI'.encode('utf-16le') in menu, 'mismatched EFI pair')
    original = {p:(source/p).read_bytes() for p in (MENU, CFG, ADT)}
    require(menu_ok(original[MENU],ram), 'the installed menu belongs to a different profile')
    with (source/ANDROID).open('rb') as f:
        head = f.read(64)
        require(len(head) == 64 and head[56:60] == b'ARM\x64' and
                64 <= (source/ANDROID).stat().st_size <= 0x2400000 and
                (struct.unpack_from('<I',head,4)[0] & 0xFC000000) == 0x14000000,
                'expected an existing valid ARM64 Android Image')
        f.seek(0)
        android = hashlib.file_digest(f,'sha256').hexdigest()
    tree, cfg, meta = prepare_pair(original[ADT], original[CFG], ram)
    parsed = tomllib.loads(cfg.decode('utf8'))
    selected = next(e for e in parsed['entry'] if e['id']==parsed['boot']['default'])
    require(selected.get('path')=='Payloads/kernel.macho' and
            selected.get('initrd')=='Payloads/scratch-data.img' and 'confirm' not in selected,
            'the XNU entry must use the same payload and ADT paths')
    for name in ('kernel.macho','scratch-data.img'):
        require((source/ADT.parent/name).stat().st_size > 0, 'missing XNU payload '+name)
    changes = {MENU:menu, APP:app, ADT:tree, CFG:cfg}
    meta.pop('files')
    meta.update(android_sha256=android, overlay_only=True, hardware_tested=False,
                before={p.as_posix():digest(b) for p,b in original.items()},
                files={p.as_posix():digest(b) for p,b in changes.items()})
    output.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        folder=Path(tmp)/'result'
        for p,blob in changes.items():
            dest=folder/'overlay'/p
            dest.parent.mkdir(parents=True,exist_ok=True)
            dest.write_bytes(blob)
            require(dest.read_bytes()==blob,'output verification failed')
        (folder/'receipt.json').write_text(json.dumps(meta,indent=2)+'\n',encoding='utf8')
        publish_stage(folder, output)
    return meta


if __name__=='__main__':
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--source',type=Path,required=True,help='ESP directory containing EFI/')
    cli.add_argument('--firmware',type=Path,default=Path(__file__).resolve().parent,
                     help='directory containing profile.json and both compiled EFI applications')
    cli.add_argument('--output',type=Path,required=True)
    opts=cli.parse_args()
    print(json.dumps(stage(opts.source,opts.firmware,opts.output),indent=2))

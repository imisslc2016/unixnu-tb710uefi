#!/usr/bin/env python3
"""Compile actual memory and menu code with the pinned EDK2 headers and host libfdt."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

import memory_cases

ROOT = Path(__file__).resolve().parents[2]
PKG = ROOT/'Platform/Lenovo/tb710fuPkg'
TESTS = ROOT/'Scripts/tests'
MENU = PKG/'Applications/Tb710fuMenu'


def flags(edk, compiler):
    inc = edk/'MdePkg/Include'
    return [str(compiler),'-std=c11','-fshort-wchar','-Wall','-Wextra','-Werror',
            '-Wno-unused-parameter','-Wno-unused-function','-Wno-unused-variable',
            '-Wno-unused-but-set-variable','-Wno-macro-redefined','-Wno-sign-compare',
            '-D_CRT_SECURE_NO_WARNINGS','-D_POSIX_C_SOURCE=200809L','-DMDEPKG_NDEBUG','-fsanitize=address,undefined',
            '-fno-sanitize-recover=all','-fno-omit-frame-pointer',
            '-I',inc,'-I',inc/'X64','-I',PKG/'Include']


def memory_exe(edk,driver,work,env,compiler):
    lib = edk/'MdePkg/Library/BaseFdtLib/libfdt/libfdt'
    exe = work/'memory.exe'
    src = ['fdt.c','fdt_ro.c','fdt_check.c','fdt_addresses.c','fdt_rw.c','fdt_wip.c']
    subprocess.run([*flags(edk,compiler),'-I',lib,'-I',driver,'-I',PKG/'Library/Tb710fuMemoryLib',
                    TESTS/'test_memory.c',*[lib/x for x in src],'-o',exe],
                   cwd=work,env=env,check=True)
    return exe


def android_test(edk,unixnu,work,env,compiler,ram,image):
    source=(MENU/'Tb710fuMenu.c').read_text(encoding='utf8')
    a=source.index('STATIC\nBOOLEAN\nStockAndroidImage')
    a_end=source.index('\n}',source.index('LoadEspAndroidImage (',a))+2
    b_start=source.index('STATIC\nEFI_STATUS\nBootAndroidHandoff (',a_end)
    b=source.index('\n}',b_start)+2
    (work/'android.inc').write_text(source[a:a_end]+'\n\n'+source[b_start:b]+'\n',encoding='utf8')
    exe=work/'dispatch.exe'
    subprocess.run([*flags(edk,compiler),'-I',MENU,'-I',work,'-I',unixnu/'Include',
                    '-DTB710FU_MACOS=1',f'-DTB710FU_RAM_GIB={ram}',TESTS/'test_dispatch.c','-o',exe],
                   cwd=work,env=env,check=True)
    return subprocess.check_output([exe,image],cwd=work,env=env,text=True).strip()


def simulated_image(work):
    # Only StockAndroidImage's two header fields and byte count. Never executed.
    image = work / 'mock-android.bin'
    with image.open('xb') as f:
        f.seek(4)
        f.write(struct.pack('<I', 0x146FA8CA))
        f.seek(56)
        f.write(b'ARM\x64')
        f.truncate(0x21FBA00)
    return image


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--edk',type=Path,required=True,help='EDK root containing MdePkg')
    parser.add_argument('--driver',type=Path,required=True,help='patched DarwinBootPkg/Driver')
    parser.add_argument('--unixnu',type=Path,required=True,help='patched UniXNUPkg')
    parser.add_argument('--android',type=Path,help='existing raw ANDROID.IMG instead of a synthetic header')
    parser.add_argument('--clang',default='clang')
    opts=parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work=Path(tmp)
        cc=opts.clang
        env=os.environ.copy()
        exe=memory_exe(opts.edk.resolve(),opts.driver.resolve(),work,env,cc)
        image=opts.android.resolve() if opts.android else simulated_image(work)
        print('Android dispatch input:', 'local Image' if opts.android else 'synthetic header')
        for ram in [8,12]:
            report=memory_cases.run(work,exe,env,ram)
            print(json.dumps(report,indent=2))
            print(android_test(opts.edk.resolve(),opts.unixnu.resolve(),work,env,cc,ram,image))

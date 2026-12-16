#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Compila el firmware del FM-1 en Linux (o en GitHub Actions).

Es una traducción a Python de sdk/Build.ps1 del kit oficial FM1 Open, que
solo funciona en Windows. Usa la toolchain de JieLi para Linux.

Uso:
    python3 tools/build_fw.py --root fm1open --out build
Variables:
    JIELI_TOOLCHAIN   carpeta de la toolchain de JieLi (la pone el flujo de GitHub)
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fm1_package  # noqa: E402

FLAGS = ['-target', 'pi32v2', '-integrated-as', '-mcpu=r3', '-mfprev1', '-Wuninitialized',
         '-Wno-invalid-noreturn', '-fno-common', '-flto', '-fallow-pointer-null', '-fprefer-gnu-section',
         '-femulated-tls', '-Wno-shift-negative-value', '-Wframe-larger-than=2560', '-fms-extensions',
         '-fno-unwind-tables', '-ffunction-sections', '-fdata-sections', '-fmessage-length=0',
         '-cl-single-precision-constant', '-mllvm', '-pi32v2-large-program=true', '-D__GCC_PI32V2__', '-O2']
INCLUDES = ['sdk/include', 'sdk/include/libc', 'app/synth', 'sdk/config', 'app', 'app/board', 'app/rt8']
NO_LTO = {'app/screen.c', 'app/transfer.c', 'app/midi_router.c', 'app/rt8/rt8_ui.c'}
SIZE_OPT = {'app/project.c', 'app/transfer.c', 'app/samples.c', 'app/screen.c', 'app/presets.c',
            'app/midi_router.c', 'app/fm_factory.c', 'app/fm_library.c', 'app/rt8/rt8_ui.c',
            'app/rt8/rt8_kit.c'}
# Funciones de RITMO-8 que corren dentro de la interrupción de audio.
AUDIO_FUNCS = re.compile(r'^(rt8_fw_render|rt8_render_q23|rt8_trigger|render_one|voice_tick|voice_start|'
                         r'soft_clip|umod|recip|norm|eval_cond|run_step|step_duration|rng_next|filter_coeffs|track_step_len)\b')
USER_BYTES, UPDATE_FAMILY = 536576, 7


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 16), b''):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, cwd=None):
    print('+', ' '.join(os.path.basename(c) if i == 0 else c for i, c in enumerate(cmd)), flush=True)
    r = subprocess.run(cmd, cwd=cwd)
    if r.returncode:
        sys.exit(f'Falló: {cmd[0]} (código {r.returncode})')


def find_toolchain(base):
    """Busca clang, el enlazador, objcopy y el plugin LTO dentro de la toolchain."""
    # La toolchain de Linux trae una carpeta por CPU: pi32v2/bin/{clang,ld,objcopy,LLVMgold.so}
    names = {'clang': ('clang',), 'ld': ('ld', 'pi32v2-ld'),
             'objcopy': ('objcopy', 'llvm-objcopy'), 'gold': ('LLVMgold.so',)}
    want = {k: None for k in names}
    candidates = [os.path.join(base, 'pi32v2', 'bin'), os.path.join(base, 'bin')]
    for dirpath, _, files in os.walk(base):
        if 'pi32v2' in dirpath.split(os.sep) and os.path.basename(dirpath) == 'bin':
            candidates.insert(0, dirpath)
    for d in candidates:
        for k, options in names.items():
            for n in options:
                p = os.path.join(d, n)
                if not want[k] and os.path.isfile(p):
                    want[k] = p
    missing = [k for k, v in want.items() if not v]
    if missing:
        print('No encuentro en la toolchain:', ', '.join(missing))
        for dirpath, _, files in os.walk(base):
            if os.path.basename(dirpath) in ('bin', 'lib'):
                print(' ', dirpath, sorted(files)[:40])
        sys.exit(1)
    print('Toolchain:', json.dumps(want, indent=1))
    return want


def check_audio_ram(tc, elf):
    """Comprueba que el código de audio de RITMO-8 está en RAM y solo llama a RAM."""
    objdump = os.path.join(os.path.dirname(tc['objcopy']), 'objdump')
    if not os.path.isfile(objdump):
        print('AVISO: no hay objdump; no se puede comprobar el código de audio.')
        return
    h = subprocess.run([objdump, '-h', elf], capture_output=True, text=True).stdout
    m = re.search(r'\.ram0_data\s+([0-9a-f]+)\s+([0-9a-f]+)', h)
    if not m:
        print('AVISO: no encuentro la sección .ram0_data')
        return
    dis = subprocess.run([objdump, '-d', '-j', '.ram0_data', elf], capture_output=True, text=True).stdout
    funcs, current, bad = {}, None, []
    for line in dis.splitlines():
        # Formato de JieLi:  "voice_tick:"  y  "call 2802 <icache_flush : 1c00afa >"
        fm = re.match(r'^([A-Za-z_.$][\w.$]*):\s*$', line) or re.match(r'^[0-9a-f]+ <([^>]+)>:', line)
        if fm:
            current = fm.group(1)
            funcs[current] = []
            continue
        if current is not None:
            funcs[current].append(line)
    ours = [f for f in funcs if AUDIO_FUNCS.match(f)]
    print(f'Código de audio de RITMO-8 en RAM: {len(ours)} funciones ({", ".join(sorted(ours))})')
    for f in ours:
        for line in funcs[f]:
            for name, target in re.findall(r'<([^ +>:]+)(?:\+0x[0-9a-f]+)? : ([0-9a-f]+) >', line):
                addr = int(target, 16)
                # La flash está mapeada en 0x02000000-0x020fffff (ver linker.ld.in).
                if 0x02000000 <= addr < 0x02200000:
                    bad.append(f'{f} -> {name} (0x{addr:x})')
    if not ours:
        print('AVISO: no he encontrado el código de audio de RITMO-8 en RAM. Muestra:')
        print('\n'.join(dis.splitlines()[:40]))
        sys.exit('El motor de audio no está en RAM.')
    if bad:
        print('El código de audio llama a funciones fuera de la RAM:')
        print('\n'.join(sorted(set(bad))))
        sys.exit('Código de audio inseguro.')
    print('OK: el código de audio solo usa RAM.')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default='fm1open', help='carpeta del kit FM1 Open')
    ap.add_argument('--out', default='build', help='carpeta de salida')
    ap.add_argument('--toolchain', default=os.environ.get('JIELI_TOOLCHAIN', ''))
    ap.add_argument('--name', default='RITMO8', help='nombre del .fwsc')
    ap.add_argument('--overlay', help='carpeta cuyo app/ se copia encima del kit (archivos propios)')
    ap.add_argument('--engine', help='carpeta con rt8_engine.c/.h (se copia a app/rt8/)')
    ap.add_argument('--drop', action='append', default=[], help='archivo del kit que se quita (p. ej. app/screen.c)')
    a = ap.parse_args()

    out = os.path.abspath(a.out)
    shutil.rmtree(out, ignore_errors=True)
    root = os.path.abspath(a.root)
    if a.overlay or a.engine or a.drop:
        # Se trabaja sobre una copia del kit: el original no se toca.
        src = os.path.join(out, 'src')
        shutil.copytree(root, src)
        for rel in a.drop:
            os.remove(os.path.join(src, rel))
            print('Quitado:', rel)
        if a.overlay:
            for dirpath, _, files in os.walk(os.path.join(a.overlay, 'app')):
                for f in files:
                    s_ = os.path.join(dirpath, f)
                    rel = os.path.relpath(s_, a.overlay)
                    os.makedirs(os.path.join(src, os.path.dirname(rel)), exist_ok=True)
                    shutil.copy(s_, os.path.join(src, rel))
                    print('Propio:', rel)
        if a.engine:
            os.makedirs(os.path.join(src, 'app/rt8'), exist_ok=True)
            for f in ('rt8_engine.c', 'rt8_engine.h'):
                shutil.copy(os.path.join(a.engine, f), os.path.join(src, 'app/rt8', f))
                print('Motor:', 'app/rt8/' + f)
        root = src
    sdk = os.path.join(root, 'sdk')
    if not a.toolchain or not os.path.isdir(a.toolchain):
        sys.exit('Define JIELI_TOOLCHAIN con la carpeta de la toolchain de JieLi.')
    tc = find_toolchain(a.toolchain)

    # Comprobaciones del kit (las mismas que hace Build.ps1, menos las de Windows).
    with open(os.path.join(sdk, 'manifest.json'), encoding='utf-8') as f:
        manifest = json.load(f)
    if manifest.get('abi') != 131072:
        sys.exit('Este código necesita el SDK de bloques de 128 frames.')
    for rel, digest in manifest['files'].items():
        if sha256_file(os.path.join(root, rel)) != digest:
            sys.exit(f'Archivo del SDK modificado: {rel}')
    with open(os.path.join(root, 'app/version.h'), encoding='utf-8') as f:
        version = f.read()
    m = re.search(r'(?m)^#define FM1_UPDATE_PRODUCT "(FM-1_8[0-9]{6})"\s*$', version)
    if not m:
        sys.exit('Falta FM1_UPDATE_PRODUCT en app/version.h')
    product = m.group(1)

    obj_dir = os.path.join(out, 'obj')
    gen_dir = os.path.join(out, 'generated')
    os.makedirs(obj_dir)
    os.makedirs(gen_dir)

    flags = FLAGS + ['-I' + os.path.join(root, d) for d in INCLUDES]
    sources = []
    for dirpath, _, files in os.walk(os.path.join(root, 'app')):
        for f in files:
            if f.endswith(('.c', '.S')):
                rel = os.path.relpath(os.path.join(dirpath, f), root).replace(os.sep, '/')
                if not rel.startswith('app/synth/'):
                    sources.append(rel)
    sources.sort()

    objects = []
    for i, rel in enumerate(sources):
        opts = list(flags)
        if rel in NO_LTO:
            opts.append('-fno-lto')
        if rel == 'app/board/panel.c':
            opts += ['-fno-lto', '-fno-pic']
        opts += ['-fwrapv', '-fno-fast-math', '-ffp-contract=off']
        if rel in SIZE_OPT:
            opts.append('-Oz')
        if rel == 'app/screen.c':
            opts.append('-fno-inline-functions')
        obj = os.path.join(obj_dir, f'{i}_' + re.sub(r'[^a-zA-Z0-9._-]', '_', rel) + '.obj')
        run([tc['clang']] + opts + ['-c', os.path.join(root, rel), '-o', obj])
        objects.append(obj)

    # Identidad de compilación (igual que Build.ps1).
    ident = ['dx7', sha256_file(os.path.join(sdk, 'manifest.json'))]
    app_files = []
    for dirpath, _, files in os.walk(os.path.join(root, 'app')):
        for f in files:
            app_files.append(os.path.join(dirpath, f))
    for p in sorted(app_files, key=lambda p: p.upper()):
        ident.append(os.path.relpath(p, root).replace(os.sep, '/') + ':' + sha256_file(p))
    build_id = hashlib.sha256('\n'.join(ident).encode('utf-8')).hexdigest()
    id_bytes = ','.join('0x' + build_id[i:i + 2] for i in range(0, 64, 2))
    ident_c = os.path.join(gen_dir, 'build_identity.c')
    with open(ident_c, 'w') as f:
        f.write('#include "layout.h"\n'
                f'const struct fm1_firmware_layout fm1_layout = {{{USER_BYTES}U,{UPDATE_FAMILY}U}};\n'
                f'const unsigned char fm1_build_id[32] = {{{id_bytes}}};\n'
                f'const unsigned char fm1_update_identity[27] = "{product}";\n')
    obj = os.path.join(obj_dir, 'build_identity.obj')
    run([tc['clang']] + flags + ['-c', ident_c, '-o', obj])
    objects.append(obj)

    with open(os.path.join(sdk, 'config/linker.ld.in')) as f:
        linker = f.read()
    linker = (linker.replace('@SBC_DECODER@', 'sbc_decoder\n')
              .replace('@ACL_TX_EXTRA@', ' + 1024').replace('@ACL_RX_EXTRA@', ' + 4096'))
    linker_path = os.path.join(gen_dir, 'linker')
    with open(linker_path, 'w') as f:
        f.write(linker)

    elf = os.path.join(out, 'sdk.elf')
    link = ['--plugin', tc['gold'], '-o', elf] + objects + [
        '-flto', '--plugin-opt=-pi32v2-always-use-itblock=false', '--plugin-opt=-enable-ipra=true',
        '--plugin-opt=-pi32v2-merge-max-offset=4096', '--plugin-opt=-pi32v2-enable-simd=true', '--plugin-opt=mcpu=r3',
        '--plugin-opt=-global-merge-on-const', '--plugin-opt=-inline-threshold=5', '--plugin-opt=-inline-max-allocated-size=32',
        '--plugin-opt=-inline-normal-into-special-section=true',
        '--plugin-opt=-dont-used-symbol-list=malloc,free,sprintf,printf,puts,putchar',
        '--plugin-opt=-pi32v2-enable-rep-memop', '--plugin-opt=-emulated-tls', '--sort-common',
        '--plugin-opt=-pi32v2-large-program=true', '--plugin-opt=-pi32v2-csync-before-rti=true', '--start-group',
        '--whole-archive', os.path.join(sdk, 'lib/libfm1_engine.a'), '--no-whole-archive',
        os.path.join(sdk, 'lib/libc.a'), os.path.join(sdk, 'lib/libcompiler_rt.a'),
        '--end-group', '--gc-sections', '-T' + linker_path, '-M=' + os.path.join(out, 'sdk.map'),
        '--undefined=connectivity_wl82_bluetooth_start', '--undefined=audio_app_bluetooth_open',
        '--undefined=bt_get_local_name', '--undefined=bt_get_mac_addr']
    run([tc['ld']] + link, cwd=out)

    if a.engine:
        check_audio_ram(tc, elf)

    with open(elf, 'rb') as f:
        head = f.read(28)
    if int.from_bytes(head[24:28], 'little') != 0x02000120:
        sys.exit('El punto de entrada del ELF no es el del FM-1.')

    image = bytearray()
    for section in ('text', 'data', 'ram0_data', 'cache_ram_data'):
        b = os.path.join(gen_dir, section + '.bin')
        run([tc['objcopy'], '-O', 'binary', '-j', '.' + section, elf, b])
        with open(b, 'rb') as f:
            image += f.read()
        os.remove(b)

    fwsc = os.path.join(out, a.name + '.fwsc')
    layout = fm1_package.create(bytes(image), os.path.join(sdk, 'tools/pack'), fwsc, USER_BYTES, product)
    with open(os.path.join(out, 'app.bin'), 'wb') as f:
        f.write(image)
    limit = 0xFF000 - 536576 - 4096 - 32768 - 0x4000 - 0x120 - 383 - 64
    print(f'Listo: {fwsc}  ({os.path.getsize(fwsc)} bytes)')
    print(f'Flash: aplicación {len(image)} de {limit} bytes ({100 * len(image) // limit} %), libres {limit - len(image)}')
    print('Memoria:', layout)


if __name__ == '__main__':
    main()

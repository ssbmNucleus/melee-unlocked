"""Compare the same move on an isolated NTSC disc copy and a local Unlocked pick."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time
import uuid
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'port/tests'))


def word(data, off):
    return struct.unpack_from(">I", data, off)[0]


def patch_disc(iso, scratch, target, asset):
    """Put one file in unused padding in a new private disc copy."""
    with iso.open('rb') as f:
        if f.read(8) != b'GALE01\x00\x02':
            raise ValueError('Expected US 1.02')
        f.seek(0x424)
        start, size = struct.unpack('>II', f.read(8))
        f.seek(start)
        fst = bytearray(f.read(size))
    names = word(fst, 8) * 12
    files = [i for i in range(12, names, 12) if not fst[i]]
    entry, = [i for i in files if fst.startswith(target.encode() + b'\0', names + word(fst, i))]
    spans = sorted((word(fst, i + 4), word(fst, i + 8)) for i in files)
    ends = [start + size] + [a + b for a, b in spans]
    gap, pos = max((a - b, b) for (a, _), b in zip(spans + [(iso.stat().st_size, 0)], ends))
    at = (pos + 2047) & ~2047
    if at + len(asset) + 32 > pos + gap or at < start + size:
        raise ValueError('No free disc padding')
    with iso.open('rb') as src, scratch.open('xb') as dst:
        shutil.copyfileobj(src, dst, length=4 << 20)
    struct.pack_into('>II', fst, entry + 4, at, len(asset))
    with scratch.open('r+b') as f:
        f.seek(at)
        f.write(asset + bytes(32))
        f.seek(start)
        f.write(fst)
        f.seek(at)
        if f.read(len(asset)) != asset:
            raise IOError('Disc readback failed')


def private_desktop(args):
    """Run the screenshot worker on a noninteractive Windows desktop."""
    u, k = c.windll.user32, c.windll.kernel32
    u.CreateDesktopW.restype = w.HANDLE
    name = 'Effects' + uuid.uuid4().hex
    desk = u.CreateDesktopW(name, None, None, 0, 0x1ff, None)
    if not desk:
        raise c.WinError()

    class Startup(c.Structure):
        _fields_ = [('cb', w.DWORD), ('reserved', w.LPWSTR), ('desktop', w.LPWSTR),
                    ('title', w.LPWSTR), ('pad', w.DWORD * 8), ('sw', w.WORD),
                    ('res', w.WORD), ('rest', w.HANDLE * 4)]

    class Process(c.Structure):
        _fields_ = [('proc', w.HANDLE), ('thread', w.HANDLE), ('pid', w.DWORD), ('tid', w.DWORD)]

    startup = Startup(c.sizeof(Startup), None, name)
    proc = Process()
    cmd = c.create_unicode_buffer(subprocess.list2cmdline(
        [sys.executable, '-B', str(Path(__file__).resolve()), *args, '--desktop', name]))
    try:
        if not k.CreateProcessW(None, cmd, None, None, False, 0x08004000, None, None,
                                c.byref(startup), c.byref(proc)):
            raise c.WinError()
        k.WaitForSingleObject(w.HANDLE(proc.proc), -1)
        status = w.DWORD()
        if not k.GetExitCodeProcess(w.HANDLE(proc.proc), c.byref(status)) or status.value:
            raise RuntimeError('Dolphin capture failed')
    finally:
        for handle in (proc.proc, proc.thread):
            if handle:
                k.CloseHandle(w.HANDLE(handle))
        u.CloseDesktop(w.HANDLE(desk))


def dolphin(args):
    u = c.windll.user32
    u.GetThreadDesktop.restype = w.HANDLE
    buf = c.create_unicode_buffer(256)
    desk = u.GetThreadDesktop(c.windll.kernel32.GetCurrentThreadId())
    if (not args.desktop.startswith('Effects') or
            not u.GetUserObjectInformationW(w.HANDLE(desk), 2, buf, 512, None) or buf.value != args.desktop):
        raise RuntimeError('No isolated desktop')
    d = args.out
    sys.stdout = sys.stderr = (d / 'reference.log').open('w', buffering=1)
    exe = args.dolphin / 'Slippi Dolphin.exe'
    if not exe.is_file() or (exe.parent / 'User').exists():
        raise ValueError('Supply a portable Dolphin folder without user data')
    for key in ('LOCALAPPDATA', 'APPDATA', 'TEMP', 'TMP', 'NUCLEUS_DATA_ROOT', 'USERPROFILE'):
        folder = d / key
        folder.mkdir(exist_ok=True)
        os.environ[key] = str(folder)
    os.environ.update(NUCLEUS_ALLOW_DEV_DATA_ROOT='1', NUCLEUS_SLIPPI_PATH=str(exe), MELEE_AGENT_COPY='1')
    from game_lock import game_lock
    sys.path.insert(0, str(args.app / 'app/backend'))
    from devtools import frameshot as fs
    from shared.ingame import boot, screenshot_win
    fs.RUNS_ROOT = d / 'boots'
    active = None

    class PrivateBoot(boot.DolphinBoot):
        def prepare(self):
            nonlocal active
            self.deadline = 120
            self.render_size = (1280, 960)
            super().prepare()
            active = self.user_dir
            if Path(self.exe) != exe or not active.is_relative_to(d):
                raise ValueError('Unexpected Dolphin paths')

            def config(put, _):
                for key, value in dict(EnableCheats=True, GFXBackend='D3D', EXIDevice0=255,
                                       EXIDevice1=255, SlippiEnableQuickChat=False, SlippiSaveReplays=False,
                                       SlippiEnableSpectator=False, SlippiEnableJukebox=False).items():
                    put('Core', key, str(value))
                put('Interface', 'UsePanicHandlers', 'False')
                put('Interface', 'AnalyticsEnabled', 'False')
                put('DSP', 'Volume', '0')
            boot._write_ini(active / 'Config/Dolphin.ini', config)
            boot._write_ini(active / 'Config/GFX.ini', lambda put, _: put('Settings', 'EFBScale', '4'))
            return self

    def screenshot(pid, **kwargs):
        windows = []

        def visit(h, _):
            owner = w.DWORD()
            u.GetWindowThreadProcessId(h, c.byref(owner))
            if owner.value == pid and u.GetMenu(h):
                u.GetWindowTextW(h, buf, 256)
                if buf.value.startswith('Faster Melee'):
                    windows.append(h)
            return True

        u.EnumWindows(screenshot_win._EnumWindowsProc(visit), 0)
        folder = active / 'ScreenShots/GALE01'
        before = set(folder.glob('*.png'))
        if windows and u.PostMessageW(windows[0], 273, 265, 0):
            for _ in range(250):
                time.sleep(.01)
                for path in set(folder.glob('*.png')) - before:
                    try:
                        data = path.read_bytes()
                        if data.endswith(b'IEND\xaeB\140\x82'):
                            return data
                    except OSError:
                        pass
        raise RuntimeError('No Dolphin screenshot')

    fs.DolphinBoot = PrivateBoot
    fs.shot.capture_via_printwindow = screenshot
    schedule = d / 'batch.json'
    schedule.write_text(json.dumps([dict(id='p1', char=args.char, color=0,
                                         shots=['idle', args.move + ':' + args.frames])]))
    with game_lock('Dolphin reference ' + d.name), tempfile.TemporaryDirectory(dir=d) as temp:
        scratch = args.iso
        if not args.vanilla:
            scratch = Path(temp) / 'effect-reference.iso'
            patch_disc(args.iso, scratch, args.target, args.file.read_bytes())
        sys.argv = ['frameshot', '--batch', str(schedule), '--iso', str(scratch), '--out', str(d / 'ref'),
                    '--stage', 'finaldestination', '--turbo', '--closeup', '--no-autofit', '--cam-dist',
                    '147', '--cam-height', '15', '--no-control-cache', '--on-hang', 'abort']
        if fs.main():
            raise RuntimeError('Missing frames')


def unlocked(iso, exe, folder, pick, fighter, move, frames, width=1280):
    """Capture P1 from a fresh, offline profile, never changing the supplied pick."""
    import re
    from PIL import Image
    from agent_launch import launch_agent
    from game_launch import OFFLINE_STUBS, fresh_env

    folder.mkdir(parents=True, exist_ok=True)
    if pick:
        shutil.copytree(pick, folder / 'CosmeticMods')
    (folder / 'settings.ini').write_text('modsparticles 1\nstartup 0\ndiscordon 0\nvolume 0\nfullscreen 0\n')
    button = dict(upb='sy=127 B', downb='sy=-127 B', neutralb='B', sideb='sx=127 B',
                  fsmash='cx=127')[move]
    # Make room for the full charge during a vertical launch.
    lift = move == 'upb' and fighter in (2, 20)
    script = '@match\n' + ('160 p=2 X\n165 p=2\n' if lift else '')
    script += f'176 p=1 {button}\n179 p=1\n'
    if lift:
        script += '184 p=2 sy=127 B\n187 p=2\n'
    (folder / 'move.txt').write_text(script)
    start, stop = min(frames) + 52, max(frames) + 52
    env = fresh_env('MELEE_TEST_', 'SLIPPI_', **OFFLINE_STUBS, MELEE_NO_GC_ADAPTER='1',
                    MELEE_AGENT_COPY='1', MELEE_GAME_DLL=str(exe.with_name('melee_game.dll')),
                    MELEE_TEST_TRACE_EFFECT_PICKS='1', MELEE_TEST_CAPTURE_MATCH_FRAME=str(start),
                    TMP=str(folder), TEMP=str(folder))
    args = ['--load-settings', '--boot-match', '--match', f'32:{fighter}:{fighter}/x1',
            '--script', str(folder / 'move.txt'), '--frames', str(stop + 145), '--fast',
            '--time-base', '0', '--input-delay', '0', '--rng-seed', '0x12345678', '--backend',
            'd3d12', '--window', f'{width}x{width*9//16}', '--aspect', '16:9',
            '--capture', str(folder / 'match.ppm'), '--capture-burst', str(stop - start + 1)]
    with launch_agent(exe, iso, folder, timeout=90, extra=args, env=env) as game:
        if game.wait() or game.timed_out:
            raise RuntimeError('Unlocked capture failed')
    log = (folder / 'port.log').read_text(errors='replace')
    if 'gx: unknown' in log or 'outside RAM' in log or 'assertion failed' in log.lower():
        raise RuntimeError('Invalid rendering commands in port.log')
    actual = [int(x) for x in re.findall(r'capture: .*?\.ppm match frame (\d+)', log)]
    paths = sorted(folder.glob('match*.ppm'))
    if actual != list(range(start, stop + 1)) or len(paths) != len(actual):
        raise RuntimeError(f'Incomplete match capture {actual}')
    for path, n in zip(paths, actual):
        if n - 52 in frames:
            with Image.open(path) as im:
                im.save(folder / f'f{n-52:02}.png', compress_level=1)
        path.unlink()


# A common camera-independent grid. Position is relative to the fighter's
# ground point in standing heights, with positive Y above the fighter.
UNIT, ORIGIN, SIZE = 80, (240, 416), (560, 560)


def silhouette(image, stock, camera, roi):
    """Measure a translucent blue silhouette at native pixel resolution."""
    import cv2
    import numpy as np

    x, y, h = camera
    x0, y0, x1, y1 = roi
    shot = cv2.imread(str(image)).astype(np.int16)
    delta = shot - cv2.imread(str(stock))
    b, g, r = shot.transpose(2, 0, 1)
    db, dg, dr = delta.transpose(2, 0, 1)
    rows, cols = np.ogrid[:b.shape[0], :b.shape[1]]
    mask = ((cols >= x+x0*h) & (cols < x+x1*h) & (rows >= y-y1*h) & (rows < y-y0*h)
            & (b > r+15) & (b > g-18) & (db > 4) & (db-dr > 10))

    def extent(pixels, minimum):
        size = max(2, round(h/30))
        merged = cv2.dilate(pixels.astype(np.uint8), np.ones((size, size), np.uint8))
        _, labels, stats, _ = cv2.connectedComponentsWithStats(merged)
        keep = stats[:, cv2.CC_STAT_AREA] >= minimum*h*h
        keep[0] = False
        return cv2.boundingRect((pixels & keep[labels]).astype(np.uint8))

    # Ignore isolated stars. Keep faint blue streaks over purple scenery
    # in the same horizontal span as the saturated body of the model.
    l, top, width, height = extent(mask & (g > r+6), .025)
    if not width:
        return None
    body = mask & (cols >= l) & (cols < l+width) & (rows < top+height+.24*h)
    _, top, _, height = extent(body & ((g > r+6) | (dg-dr > 4)), .015)
    return [width/h, height/h, (l+width/2-x)/h, (y-top-height/2)/h]


def measure(image, stock, camera, roi, blue=False):
    """Segment the change against the same game's vanilla move, not the stage."""
    import cv2
    import numpy as np

    x, y, height = camera
    if height <= 0:
        raise ValueError('Expected a positive standing height')
    scale = UNIT / height
    transform = np.float32([[scale, 0, ORIGIN[0]-x*scale], [0, scale, ORIGIN[1]-y*scale]])

    def norm(path):
        a = cv2.imread(str(path))
        if a is None:
            raise ValueError(f'Missing {path}')
        return cv2.warpAffine(a, transform, SIZE, flags=cv2.INTER_LINEAR)

    color, base = norm(image), norm(stock)
    change = color.astype(np.int16) - base
    x0, y0, x1, y1 = roi
    yy, xx = np.ogrid[:SIZE[1], :SIZE[0]]
    mask = ((xx >= ORIGIN[0]+UNIT*x0) & (xx < ORIGIN[0]+UNIT*x1) &
            (yy >= ORIGIN[1]-UNIT*y1) & (yy < ORIGIN[1]-UNIT*y0))

    def components(pixels, minimum):
        _, labels, stats, _ = cv2.connectedComponentsWithStats(
            cv2.dilate(pixels.astype(np.uint8), np.ones((3, 3), np.uint8)))
        keep = stats[:, cv2.CC_STAT_AREA] >= minimum
        keep[0] = False
        return pixels & keep[labels]

    if blue:
        # Count new blue light, excluding displaced orange particles.
        # Include faint edges over a bright purple background where
        # they adjoin the main silhouette.
        b, g, r = color.astype(np.int16).transpose(2, 0, 1)
        db, dg, dr = change.transpose(2, 0, 1)
        mask &= (b > r+15) & (b > g-18) & (db > 4) & (db-dr > 10)
        core = components(mask & (g > r+6), 90)
        near = cv2.dilate(core.astype(np.uint8), np.ones((33, 5), np.uint8))
        mask = core | (components(mask & (dg-dr > 4), 80) & (near != 0))
    else:
        # A different idle tick can move a star, a spark or a stage edge.
        # Reject scattered changes and isolated flecks near a large object.
        delta = np.abs(cv2.GaussianBlur(change, (5, 5), 1)).max(axis=2)
        # A blaster can be just a few pixels across at match distance.
        small = (x1 - x0) * (y1 - y0) < .75
        moved = mask & (delta > (15 if small else 35))
        _, labels = cv2.connectedComponents(cv2.dilate(moved.astype(np.uint8), np.ones((3, 3), np.uint8)))
        area = np.bincount(labels[moved], minlength=1)
        mask = moved & (area[labels] >= max(5 if small else 16, .075 * area.max()))
    y, x = np.nonzero(mask)
    box = None
    if len(x):
        box = [float(x.max()-x.min()+1)/UNIT, float(y.max()-y.min()+1)/UNIT,
               float((x.max()+x.min()+1)/2-ORIGIN[0])/UNIT,
               float(ORIGIN[1]-(y.max()+y.min()+1)/2)/UNIT]
    if blue:
        box = silhouette(image, stock, camera, roi)
    change[~mask] = 0
    return color, mask, box, cv2.GaussianBlur(change.astype(np.float32), (0, 0), 1.5)


def score(left, right):
    """Return geometry, picture difference, ranking score and a proof strip."""
    import numpy as np
    import cv2

    a, ma, ba, da = left
    b, mb, bb, db = right
    diff = np.abs(da - db).clip(0, 255)
    pixels = ma | mb
    mae = float(diff[pixels].mean()) / 255 if pixels.any() else 0.
    if ba and bb:
        extent = min(1., (abs(ba[0]-bb[0]) + abs(ba[1]-bb[1])) / max(.5, ba[0]+ba[1]))
        center = min(1., ((ba[2]-bb[2])**2 + (ba[3]-bb[3])**2)**.5)
    else:
        extent = center = float(bool(ba) != bool(bb))
    mismatch = 100 * (.6*mae + .25*extent + .15*center)
    row = dict(dolphin=ba, unlocked=bb, pixels=int(pixels.sum()), rgb_mae=round(mae, 5),
               mismatch=round(mismatch, 2) if pixels.any() else None)
    return row, cv2.hconcat([a, b, diff.astype(np.uint8)])


def compare(folder, client, stock, move, frames, calibration):
    import cv2
    cv2.setNumThreads(1)
    rows = []
    for n in frames:
        view = calibration[str(n)]

        def ref(d):
            path, = (d / 'ref/p1').glob(f'*-{move}-f{n:02}.png')
            return path

        def measure_at(camera, image, control):
            return measure(image, control, view[camera], view['roi'], view.get('blue', False))

        row, strip = score(measure_at('dolphin', ref(folder), ref(stock)),
                           measure_at('unlocked', client / f'f{n:02}.png', stock / f'f{n:02}.png'))
        rows.append(dict(frame=n, **row))
        if not cv2.imwrite(str(client / f'diff-{n:02}.png'), strip):
            raise OSError('Cannot save picture diff')
    (client / 'scores.json').write_text(json.dumps(rows, indent=2))
    return rows


def install(args):
    """Use the local archive fixture and the normal install/selection validator."""
    import effect_catalog as catalog
    from menu_archive_site import site
    catalog.args = args
    folder = args.out / 'install'
    with site(args.file.read_bytes(), b'', b'', gallery=True, effects=True,
              first_name=args.target, effect_title='Local comparison') as (api, _, _):
        result = catalog.run(folder / 'list', api, {'index': -1})
        rows = result['rows']
        matches = [i for i, row in enumerate(rows)
                   if row['mark'] == '-' and (not args.part or args.part == row['name'])]
        if len(matches) != 1:
            raise ValueError(f'Select one --part from {rows}')
        picked = catalog.run(folder / 'picked', api, {'index': matches[0]})
        if picked['target'] != args.target:
            raise ValueError('The client selected a different target')
    return folder / 'picked/CosmeticMods'


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    for name in ('out', 'iso', 'app', 'dolphin', 'file', 'bin', 'anchors'):
        ap.add_argument('--' + name, type=lambda s: Path(s).resolve(), required=True)
    for name in ('target', 'char', 'frames'):
        ap.add_argument('--' + name, required=True)
    ap.add_argument('--move', choices=['neutralb', 'sideb', 'upb', 'downb', 'fsmash'], required=True)
    for name in ('pick', 'stock'):
        ap.add_argument('--' + name, type=lambda s: Path(s).resolve())
    ap.add_argument('--part', help='Exact checklist name for a file with several choices')
    ap.add_argument('--desktop', help=argparse.SUPPRESS)
    ap.add_argument('--vanilla', action='store_true', help=argparse.SUPPRESS)
    args = ap.parse_args()
    if args.desktop:
        dolphin(args)
        return
    if args.out.exists() or args.vanilla:
        ap.error('Supply a new --out directory')
    if Path(args.target).name != args.target or not args.target.endswith('.dat'):
        ap.error('Use the disc filename as --target')
    with args.iso.open('rb') as disc:
        if hashlib.file_digest(disc, 'md5').hexdigest() != '0e63d4223b01d9aba596259dc155a174':
            ap.error('Expected a clean NTSC 1.02 disc')
    frames = list(map(int, args.frames.split(',')))
    if not frames or min(frames) < 1 or max(frames) > 240 or frames != sorted(set(frames)):
        ap.error('Use increasing, comma-separated frame numbers in 1..240')
    calibration = json.loads(args.anchors.read_text())
    for n in frames:
        if str(n) not in calibration:
            ap.error(f'Missing frame {n} in --anchors')
        for name in ('dolphin', 'unlocked', 'roi'):
            if len(calibration[str(n)][name]) != (4 if name == 'roi' else 3):
                ap.error('Each frame requires both camera anchors and a search rectangle')
    fighter = int(args.char)
    if not 0 <= fighter <= 25:
        ap.error('Use a decimal CSS fighter number in 0..25')
    exe = args.bin / 'melee_source.exe'
    args.out.mkdir(parents=True)
    pick = args.pick or install(args)
    control = args.stock or args.out / 'stock'
    scene = dict(fighter=fighter, move=args.move, frames=frames, width=1920)
    # The D3D12 backend can skip a blended draw on the first pipeline
    # miss. Prime each scene in a separate profile before measuring.
    os.environ.setdefault('MELEE_TEST_SHADER_CACHE', str(args.out / 'shaders'))
    os.environ.setdefault('MELEE_TEST_SYSGEN_CACHE', str(args.out / 'sysgen'))

    def capture(folder, selection):
        for path in (folder / 'warmup', folder):
            unlocked(args.iso, exe, path, selection, fighter, args.move, frames, scene['width'])

    if args.stock:
        if json.loads((control / 'scene.json').read_text()) != scene:
            ap.error('Stock frames must use the same fighter, move, and schedule')
    else:
        control.mkdir()
        private_desktop([*sys.argv[1:], '--out', str(control), '--vanilla'])
        capture(control, None)
        (control / 'scene.json').write_text(json.dumps(scene))
    private_desktop(sys.argv[1:])
    client = args.out / 'client'
    capture(client, pick)
    print(json.dumps(compare(args.out, client, control, args.move, frames, calibration), indent=2))


if __name__ == '__main__':
    main()

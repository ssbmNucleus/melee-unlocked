"""Prepare the game sources in sourceport/extern/melee before building.

A public tree pins the public decompilation at BASE and carries Netlee's changes to it as
sourceport/patches/melee-native.patch: this applies that patch, as it always has.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[1]
BASE = '8e65295479b697e86021012707178df1fc51e7bd'
PATCH = 'sourceport/patches/melee-native.patch'


def prepare(decomp, archive=None, check_only=False):
    patch = ROOT / PATCH
    def git(*args):
        return subprocess.run(['git', '-C', str(decomp), *args], capture_output=True, text=True)
    if not archive and (decomp / '.git').exists():
        head = git('rev-parse', 'HEAD').stdout.strip()
        if head and head != BASE:
            raise SystemExit('Expected the public decompilation at ' + BASE)
    if check_only:
        if not (decomp / '.git').exists():
            print('Melee sources at %s are not a git checkout: not checked.' % decomp)
            return
        if not patch.is_file():
            raise SystemExit('%s is the public pin and there is no %s to apply' % (decomp, PATCH))
        if git('apply', '--reverse', '--check', str(patch)).returncode == 0:
            print('Native Melee sources are already prepared.')
            return
        raise SystemExit('%s holds the public decompilation without the native patch: run python '
                         'tools/prepare_native_sources.py first' % decomp)
    if archive and git('rev-parse', '--show-toplevel').stdout.strip() != str(decomp.resolve()):
        subprocess.run(['git', '-C', str(decomp), 'init', '-q'], check=True)
    if git('apply', '--reverse', '--check', str(patch)).returncode == 0:
        print('Native Melee sources are already prepared.')
        return
    if archive:
        # git archives lack .git. Verify both their embedded pinned commit and
        # every extracted file before applying; never accept an arbitrary tree.
        with archive.open('rb') as stream:
            commit = subprocess.run(['git', 'get-tar-commit-id'], stdin=stream,
                                    capture_output=True, text=True)
        if commit.returncode or commit.stdout.strip() != BASE:
            raise SystemExit('Archive is not the pinned Melee commit')
        with tarfile.open(archive) as tree:
            for member in tree.getmembers():
                if member.isdir():
                    continue
                if not member.isfile() or Path(member.name).is_absolute() or '..' in Path(member.name).parts:
                    raise SystemExit('Unsupported archive member')
                path = decomp / member.name
                if not path.is_file() or path.is_symlink() or path.read_bytes() != tree.extractfile(member).read():
                    raise SystemExit('Extracted Melee sources differ from the pinned archive')
    else:
        head = git('rev-parse', 'HEAD')
        if head.returncode or head.stdout.strip() != BASE:
            raise SystemExit('Initialize the pinned sources first: git submodule update --init sourceport/extern/melee')
        status = git('status', '--porcelain', '--untracked-files=no')
        if status.returncode or status.stdout.strip():
            raise SystemExit('Melee sources have local changes. Use a clean checkout before applying the native patch.')
    if not patch.is_file():
        raise SystemExit('No %s to apply to the public pin' % PATCH)
    check = git('apply', '--check', str(patch))
    if check.returncode:
        raise SystemExit(check.stderr)
    result = git('apply', str(patch))
    if result.returncode:
        raise SystemExit(result.stderr)
    print('Prepared the released native Melee sources.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--decomp', type=Path, default=ROOT / 'sourceport/extern/melee')
    parser.add_argument('--archive', type=Path, help='pinned git archive used to populate --decomp')
    parser.add_argument('--check', action='store_true', help='check that the sources are prepared; change nothing')
    args = parser.parse_args()
    prepare(args.decomp.resolve(), args.archive, args.check)

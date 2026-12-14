#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Stage disposable protected generations for the Viewer selector regression."""
import hashlib
import os
from pathlib import Path
import shutil
import sys
import tempfile


def stage(bundle, parent, manifest):
    name = hashlib.sha256(b'holonight-images-policy-1\n' + manifest).hexdigest()
    generation = parent / name
    shutil.copytree(bundle, generation)
    (generation / 'manifest.json').write_bytes(manifest)
    return generation


def main(bundle):
    os.umask(0o022)
    manifest = (bundle / 'manifest.json').read_bytes()
    with tempfile.TemporaryDirectory(prefix='holonight-viewer-svg-', dir='/run') as temporary:
        root = Path(temporary)
        root.chmod(0o755)
        managed = root / 'runtime'
        generations = managed / 'generations'
        generations.mkdir(parents=True, mode=0o755)
        first = stage(bundle, generations, manifest)
        second = stage(bundle, generations, manifest + b'\n')

        def select(name):
            replacement = managed / 'next'
            replacement.write_text(name + '\n')
            replacement.replace(managed / 'current')

        select(first.name)
        print(managed, first, second, sep='\n', flush=True)
        for command in sys.stdin:
            match command.strip():
                case 'first':
                    select(first.name)
                case 'second':
                    select(second.name)
                case 'hide-second':
                    second.rename(root / second.name)
                case 'restore-second':
                    (root / second.name).rename(second)
                case _:
                    raise ValueError('Unknown fixture command')
            print('ok', flush=True)


if __name__ == '__main__':
    main(Path(sys.argv[1]))

#!/usr/bin/env python3
"""Compare every ELF version need in a Fedora RPM with the RPM's generated Requires."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile


def version_needs(elf, suffix):
    output = subprocess.check_output(
        ['readelf', '--wide', '--version-info', elf],
        text=True, env={**os.environ, 'LC_ALL': 'C'},
    )
    result = set()
    in_needs = False
    library = None
    for line in output.splitlines():
        if line.startswith('Version '):
            in_needs = line.startswith('Version needs section ')
            library = None
        elif in_needs:
            file = re.search(r'\bFile:\s+(\S+)', line)
            name = re.search(r'\bName:\s+(\S+)', line)
            if file:
                library = file[1]
            elif name:
                if library is None:
                    raise ValueError(f'version need {name[1]} has no library in {elf}')
                result.add(f'{library}({name[1]}){suffix}')
    return result


def check_package(package):
    # The build output is unsigned at this point. Its signed copy has a separate transaction gate.
    declared = set(subprocess.check_output(
        ['rpm', '--nosignature', '-qp', '--requires', package], text=True,
    ).splitlines())
    elf_count = 0
    all_needs = set()
    missing = []
    with tempfile.TemporaryDirectory() as work:
        elf = Path(work) / 'member'
        with tempfile.TemporaryFile(dir=work) as payload:
            subprocess.run(['rpm2archive', '--nocompression', '--format=pax', package],
                           stdout=payload, check=True)
            payload.seek(0)
            with tarfile.open(fileobj=payload, mode='r:') as members:
                for member in members:
                    # A hard link shares the regular member's contents.
                    if not member.isfile():
                        continue
                    with members.extractfile(member) as data:
                        ident = data.read(5)
                        if not ident.startswith(b'\x7fELF'):
                            continue
                        suffix = {1: '', 2: '(64bit)'}[ident[4]]
                        with elf.open('wb') as output:
                            output.write(ident)
                            shutil.copyfileobj(data, output)
                    needed = version_needs(elf, suffix)
                    elf_count += 1
                    all_needs.update(needed)
                    for capability in sorted(needed - declared):
                        missing.append(f'{member.name} needs {capability}')
    if missing:
        raise ValueError('RPM Requires omit versioned ELF dependencies:\n' + '\n'.join(missing))
    if not all_needs:
        raise ValueError('the companion RPM contained no versioned ELF dependencies')
    print(f'{package.name}: {elf_count} ELF objects, {len(all_needs)} versioned requirements verified')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rpm', type=Path)
    args = parser.parse_args()
    try:
        check_package(args.rpm)
    except ValueError as error:
        raise SystemExit(str(error))

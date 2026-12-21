#!/usr/bin/env python3
"""Bundle non-system dynamic libraries into a macOS .app bundle."""
from collections import deque
import os
from pathlib import Path
import shutil
import subprocess
import sys


def run(*args):
    return subprocess.check_output(args, text=True)


def linked_libraries(binary):
    lines = run('otool', '-L', str(binary)).splitlines()[1:]
    results = []
    for line in lines:
        entry = line.strip().split(' (', 1)[0]
        if entry:
            results.append(entry)
    return results


def is_system_library(path):
    return path.startswith(('/System/', '/usr/lib/'))


def candidate_search_dirs(parent_dir):
    dirs = [parent_dir]
    for root in (Path('/opt/homebrew'), Path('/usr/local')):
        lib_dir = root / 'lib'
        if lib_dir.is_dir():
            dirs.append(lib_dir)
        opt_dir = root / 'opt'
        if opt_dir.is_dir():
            dirs.extend(p / 'lib' for p in sorted(opt_dir.iterdir()) if (p / 'lib').is_dir())
    return dirs


def resolve_library(dep, parent_dir, frameworks_dir):
    if dep.startswith('@loader_path/'):
        return (parent_dir / dep.removeprefix('@loader_path/')).resolve()
    if dep.startswith('@executable_path/'):
        return (frameworks_dir.parent / 'MacOS' / dep.removeprefix('@executable_path/')).resolve()
    if dep.startswith('@rpath/'):
        name = dep.removeprefix('@rpath/')
        for directory in [frameworks_dir, *candidate_search_dirs(parent_dir)]:
            candidate = directory / name
            if candidate.exists():
                return candidate.resolve()
        raise FileNotFoundError(f'Unable to resolve {dep}')
    resolved = Path(dep).resolve()
    if not resolved.exists():
        raise FileNotFoundError(f'Missing dependency: {dep}')
    return resolved


def bundle_app(bundle_path):
    bundle = Path(bundle_path).resolve()
    executable = bundle / 'Contents/MacOS/TodoBench'
    frameworks = bundle / 'Contents/Frameworks'
    frameworks.mkdir(parents=True, exist_ok=True)
    queue = deque([(executable, executable.parent, True)])
    seen = {executable.resolve()}

    while queue:
        binary, orig_dir, is_main = queue.popleft()
        for dep in linked_libraries(binary):
            if is_system_library(dep):
                continue
            name = Path(dep).name
            if not is_main and name == binary.name:
                continue
            target_ref = (f'@executable_path/../Frameworks/{name}'
                          if is_main else f'@loader_path/{name}')
            if dep == target_ref and (frameworks / name).exists():
                continue
            source = resolve_library(dep, orig_dir, frameworks)
            staged = frameworks / name
            if not staged.exists():
                shutil.copy2(source, staged)
                os.chmod(staged, 0o755)
                run('install_name_tool', '-id', f'@loader_path/{name}', str(staged))
                if staged.resolve() not in seen:
                    seen.add(staged.resolve())
                    queue.append((staged, source.parent, False))
            if dep != target_ref:
                run('install_name_tool', '-change', dep, target_ref, str(binary))


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: bundle-macos-dylibs.py <TodoBench.app>')
    bundle_app(sys.argv[1])


if __name__ == '__main__':
    main()

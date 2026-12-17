# SPDX-License-Identifier: GPL-2.0-only
"""Writes the Linux sources and configuration of every DVB USB driver of the pinned tree.

The selection is what Linux's own Kconfig declares: each USB driver, what it selects and what it depends on,
and the objects the Makefiles build for those symbols.

    python3 cmake/generate-drivers.py <drivers/media folder> <output folder>
"""
import pathlib
import re
import sys

# cx231xx is left out: its core does not build without the analog video stack.
USB_FOLDERS = ('usb/dvb-usb', 'usb/dvb-usb-v2', 'usb/em28xx', 'usb/au0828', 'usb/as102', 'usb/b2c2', 'usb/siano',
               'usb/ttusb-budget', 'usb/ttusb-dec', 'common/b2c2', 'common/siano')
SOURCE_FOLDERS = USB_FOLDERS + ('common', 'dvb-frontends', 'dvb-frontends/cxd2880', 'dvb-frontends/drx39xyj', 'tuners')
# Parts of a kernel that serve a desktop and not the reception of a broadcast.
LEFT_OUT = re.compile(r'(_ALSA|_ANALOG|_V4L2?|_RC|_IR|_DEBUG|_DEBUGFS|_SDR)$|^(SND|INPUT|RC_CORE|MEDIA_CONTROLLER|VIDEO_DEV$|VIDEO_V4L2|VIDEO_CX231XX)')


def kconfig_graph(media):
    """Returns the symbols each Kconfig entry selects or depends on."""
    graph = {}
    for folder in SOURCE_FOLDERS:
        path = media / folder / 'Kconfig'
        if not path.exists():
            continue
        symbol = None
        for line in path.read_text().splitlines():
            entry = re.match(r'\s*(?:menu)?config\s+([A-Za-z0-9_]+)', line)
            if entry:
                symbol = entry.group(1)
                graph.setdefault(symbol, set())
                continue
            if symbol is None:
                continue
            selected = re.match(r'\s*select\s+([A-Za-z0-9_]+)', line)
            if selected:
                graph[symbol].add(selected.group(1))
            # A hidden entry is switched on by the symbol its default names.
            default = re.match(r'\s*default\s+([A-Z][A-Za-z0-9_]+)\s*$', line)
            if default and len(default.group(1)) > 1:
                graph.setdefault(default.group(1), set()).add(symbol)
            depends = re.match(r'\s*depends on\s+(.+)', line)
            if depends:
                needed = depends.group(1)
                # Only a plain conjunction names what has to be built; a choice names what may be.
                if '||' not in needed:
                    graph[symbol].update(re.findall(r'(?<![!A-Za-z0-9_])([A-Z][A-Za-z0-9_]+)', needed))
    return graph


def closure(graph, roots):
    """Returns the roots with everything they reach."""
    reached, pending = set(), list(roots)
    while pending:
        symbol = pending.pop()
        if symbol in reached or LEFT_OUT.search(symbol):
            continue
        reached.add(symbol)
        pending.extend(graph.get(symbol, ()))
    return reached


def makefile_text(path, symbols):
    """Returns the lines of a Makefile that apply to the symbols, continuation lines joined."""
    kept, blocks = [], []
    for line in path.read_text().replace('\\\n', ' ').splitlines():
        opened = re.match(r'(?:ifeq\s*\(\$\(CONFIG_([A-Za-z0-9_]+)\),\s*y\)|ifdef\s+CONFIG_([A-Za-z0-9_]+))', line)
        if opened:
            blocks.append((opened.group(1) or opened.group(2)) in symbols)
        elif line.startswith('endif'):
            blocks.pop()
        elif re.match(r'else\s*(#.*)?$', line):
            blocks[-1] = not blocks[-1]
        elif re.match(r'\s*(ifeq|ifneq|ifdef|ifndef|else)\b', line):
            sys.exit(f'{path}: this condition cannot be read: {line.strip()}')
        elif all(blocks):
            kept.append(line)
    return '\n'.join(kept)


def makefile_objects(path, symbols):
    """Returns the object lists of a Makefile."""
    text = makefile_text(path, symbols)
    lists = {}
    for name, condition, values in re.findall(
            r'^([A-Za-z0-9_-]+?)-(objs|y|\$\(CONFIG_[A-Za-z0-9_]+\))\s*[:+]?=\s*(.*)$', text, re.M):
        lists.setdefault(name, []).append((condition, values.split()))
    return lists


def sources(media, symbols):
    """Returns the source files the Makefiles build for the symbols, each with the name of its module."""
    def active(condition):
        """Tells whether the symbol that guards an object is built."""
        guarded = re.match(r'\$\(CONFIG_([A-Za-z0-9_]+)\)', condition)
        return guarded is None or guarded.group(1) in symbols

    found = {}
    for folder in SOURCE_FOLDERS:
        path = media / folder / 'Makefile'
        if not path.exists():
            continue
        lists = makefile_objects(path, symbols)
        pending = [(value, value) for condition, values in lists.get('obj', []) if condition != 'objs' and active(condition)
                   for value in values]
        while pending:
            word, module = pending.pop()
            if not word.endswith('.o'):
                continue
            stem = word[:-2]
            parts = [value for condition, values in lists.get(stem, []) if condition == 'objs' or active(condition)
                     for value in values]
            if parts:
                pending.extend((part, module) for part in parts)
            elif (media / folder / f'{stem}.c').exists():
                # Linux names a module after its object, with underscores.
                found[f'{folder}/{stem}.c'] = module[:-2].replace('-', '_')
    return dict(sorted(found.items()))


def main(media, output):
    """Writes Drivers.cmake and build/config.h of the output folder from the Linux tree."""
    graph = kconfig_graph(media)
    roots = [symbol for folder in USB_FOLDERS if (media / folder / 'Kconfig').exists()
             for symbol in re.findall(r'^(?:menu)?config\s+([A-Za-z0-9_]+)',
                                      (media / folder / 'Kconfig').read_text(), re.M)]
    # DIB9000 is attached by a USB driver whose Kconfig entry does not select it.
    symbols = closure(graph, roots) | {'I2C', 'I2C_MUX', 'DVB_CORE', 'DVB_DIB9000', 'REGMAP', 'REGMAP_I2C'}
    built = sources(media, symbols)

    output.mkdir(parents=True, exist_ok=True)
    lines = ['# SPDX-License-Identifier: GPL-2.0-only', '# Written by cmake/generate-drivers.py.',
             'set(driver_media_sources']
    lines += [f'    {source}' for source in built]
    lines[-1] += ')'
    lines += [f'set_property(SOURCE "${{media}}/{source}" PROPERTY COMPILE_DEFINITIONS "KBUILD_MODNAME=\\"{module}\\"")'
              for source, module in built.items()]
    (output / 'Drivers.cmake').write_text('\n'.join(lines) + '\n')

    config = ['/* SPDX-License-Identifier: GPL-2.0-only */', '/* Written by cmake/generate-drivers.py. */', '',
              '#define CONFIG_DVB_MAX_ADAPTERS 8', '']
    for symbol in sorted(symbols):
        # webcamd's IS_ENABLED() reads the second spelling.
        config += [f'#define CONFIG_{symbol} 1', f'#define CONFIG_{symbol}_IS_ENABLED 1']
    (output / 'build').mkdir(exist_ok=True)
    (output / 'build/config.h').write_text('\n'.join(config) + '\n')
    print(f'{len(built)} sources, {len(symbols)} symbols')


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]))

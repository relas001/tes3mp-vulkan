#!/usr/bin/env python3
"""Prints what a crash dump of the Windows client says: the reason and the calls that led to it.

    vsg-port/windows/read_crash.py tes3mp-client-2026-12-25-12_00_00-crash.dmp [folder package of the build]

The folder package has to be of the same build as the client that crashed."""

import bisect
import pathlib
import struct
import subprocess
import sys

SOURCE = pathlib.Path(__file__).resolve().parents[2]

REASONS = {
    0xc0000005: 'access violation', 0xc000001d: 'illegal instruction', 0xc0000094: 'integer division by zero',
    0xc00000fd: 'stack overflow', 0xc0000374: 'heap corruption', 0xc0000409: 'the program has ended itself',
    0xe06d7363: 'C++ exception', 0x20474343: 'C++ exception', 0xe0544d50: 'the program has ended itself',
}
REGISTERS = ('rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi', 'r8', 'r9', 'r10', 'r11', 'r12', 'r13', 'r14', 'r15')
RSP = 4


class Dump:
    def __init__(self, path):
        self.data = path.read_bytes()
        signature, _, count, directory = struct.unpack_from('<4sIII', self.data)
        if signature != b'MDMP':
            sys.exit(f'{path} is not a crash dump')
        self.streams = {}
        for index in range(count):
            kind, size, offset = struct.unpack_from('<III', self.data, directory + 12 * index)
            self.streams[kind] = offset

        self.modules = []
        offset = self.streams[4]
        for index in range(struct.unpack_from('<I', self.data, offset)[0]):
            base, size, _, time, name = struct.unpack_from('<QIIII', self.data, offset + 4 + 108 * index)
            self.modules.append((base, size, time, self.text(name).replace('\\', '/').rsplit('/', 1)[-1]))
        self.modules.sort()

        self.memory = []  # start, size, offset in the file
        self.threads = {}  # id: offset of the registers
        offset = self.streams[3]
        for index in range(struct.unpack_from('<I', self.data, offset)[0]):
            entry = offset + 4 + 48 * index
            start, size, position, _, context = struct.unpack_from('<QIIII', self.data, entry + 24)
            self.threads[struct.unpack_from('<I', self.data, entry)[0]] = context
            self.memory.append((start, size, position))
        if 5 in self.streams:
            offset = self.streams[5]
            for index in range(struct.unpack_from('<I', self.data, offset)[0]):
                self.memory.append(struct.unpack_from('<QII', self.data, offset + 4 + 16 * index))

    def text(self, offset):
        size = struct.unpack_from('<I', self.data, offset)[0]
        return self.data[offset + 4:offset + 4 + size].decode('utf-16-le')

    def read(self, address):
        for start, size, offset in self.memory:
            if start <= address and address + 8 <= start + size:
                return struct.unpack_from('<Q', self.data, offset + address - start)[0]
        return None

    def registers(self, context):
        return list(struct.unpack_from('<16Q', self.data, context + 0x78)), struct.unpack_from('<Q', self.data, context + 0xf8)[0]

    def module(self, address):
        for base, size, time, name in self.modules:
            if base <= address < base + size:
                return base, time, name
        return None


class Image:
    """A program or a library: its code and what Windows needs to find the caller of a function"""

    def __init__(self, path):
        self.path = path
        self.data = path.read_bytes()
        header = struct.unpack_from('<I', self.data, 0x3c)[0]
        sections, self.time = struct.unpack_from('<HI', self.data, header + 6)
        optional = struct.unpack_from('<H', self.data, header + 20)[0]
        self.sections = []
        for index in range(sections):
            size, address, raw_size, raw = struct.unpack_from('<IIII', self.data, header + 24 + optional + 40 * index + 8)
            self.sections.append((address, min(size, raw_size), raw))
        table, size = struct.unpack_from('<II', self.data, header + 24 + 112 + 8 * 3)
        self.functions = [entry for entry in struct.iter_unpack('<III', self.bytes(table, size // 12 * 12))]
        self.starts = [entry[0] for entry in self.functions]

    def bytes(self, address, size):
        for start, length, raw in self.sections:
            if start <= address < start + length:
                return self.data[raw + address - start:raw + address - start + size]
        return b''

    def function(self, address):
        index = bisect.bisect_right(self.starts, address) - 1
        return self.functions[index] if index >= 0 and address < self.functions[index][1] else None

    def after_call(self, address):
        code = self.bytes(address - 7, 7)
        return len(code) == 7 and (code[2] == 0xe8 or any(code[-n] == 0xff and code[1 - n] >> 3 & 7 == 2 for n in (2, 3, 4, 6, 7)))


def unwind(dump, image, function, offset, registers):
    """Undoes what the function did to the stack, returns False if the dump doesn't have the memory"""
    chained = False
    while True:
        info = image.bytes(function[2], 4)
        if len(info) < 4:
            return False
        flags, prolog, count, frame = info[0] >> 3, info[1], info[2], info[3]
        codes = image.bytes(function[2] + 4, (count + 1) // 2 * 4 + 12)
        slots = struct.unpack_from(f'<{count}H', codes)
        active = [chained or slot & 0xff <= offset for slot in slots]
        base = registers[RSP]
        if frame & 15 and any(on and slot >> 8 & 15 == 3 for on, slot in zip(active, slots)):
            base = registers[frame & 15] - (frame >> 4) * 16
        index = 0
        while index < count:
            operation, value = slots[index] >> 8 & 15, slots[index] >> 12
            length = {0: 1, 1: 3 if value else 2, 2: 1, 3: 1, 4: 2, 5: 3, 6: 1, 8: 2, 9: 3, 10: 1}.get(operation, 1)
            rest = slots[index + 1:index + length]
            if active[index]:
                if operation == 0:
                    registers[value] = dump.read(registers[RSP])
                    if registers[value] is None:
                        return False
                    registers[RSP] += 8
                elif operation == 1:
                    registers[RSP] += rest[0] * 8 if not value else rest[0] | rest[1] << 16
                elif operation == 2:
                    registers[RSP] += value * 8 + 8
                elif operation == 3:
                    registers[RSP] = base
                elif operation in (4, 5):
                    place = base + (rest[0] * 8 if operation == 4 else rest[0] | rest[1] << 16)
                    registers[value] = dump.read(place)
                    if registers[value] is None:
                        return False
            index += length
        if not flags & 4:
            return True
        function = struct.unpack_from('<III', codes, (count + 1) // 2 * 4)
        chained = True


def symbols(image, address):
    text = subprocess.run(['llvm-symbolizer', f'--obj={image.path}', '--relative-address', '--basenames', hex(address)],
                          capture_output=True, text=True).stdout.strip().splitlines()
    names = [f'{name}  {place}' for name, place in zip(text[::2], text[1::2]) if name != '??']
    return names or ['?']


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    dump = Dump(pathlib.Path(sys.argv[1]))
    package = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else SOURCE / 'build-windows/package'
    files = {path.name.lower(): path for path in package.rglob('*') if path.suffix in ('.exe', '.dll') and path.parent.name != 'symbols'}
    files.update({path.name.lower(): path for path in (package / 'symbols').glob('*.exe')})
    images = {}

    def image(name, time):
        if name not in images:
            path = files.get(name.lower())
            images[name] = Image(path) if path else None
            if path and images[name].time != time:
                print(f'Warning: {path} is from another build')
        return images[name]

    offset = dump.streams[6]
    thread = struct.unpack_from('<I', dump.data, offset)[0]
    code, _, _, address, count = struct.unpack_from('<IIQQI', dump.data, offset + 8)
    values = struct.unpack_from(f'<{count}Q', dump.data, offset + 8 + 32)
    context = struct.unpack_from('<II', dump.data, offset + 8 + 152)[1]
    print(f'{REASONS.get(code, "error")} ({code:#x}), thread {thread}')
    if code == 0xc0000005 and count > 1:
        print({0: 'reading from', 1: 'writing to', 8: 'executing'}.get(values[0], 'using'), hex(values[1]))

    registers, address = dump.registers(context)
    print('  '.join(f'{name} {value:x}' for name, value in zip(REGISTERS, registers)))
    called = False
    for number in range(100):
        module = dump.module(address)
        known = image(module[2], module[1]) if module else None
        place = address - module[0] if module else address
        lines = symbols(known, place - called) if known else ['']
        print(f'{number:3}  {module[2] if module else "?"}+{place:#x}  {lines[0]}')
        for line in lines[1:]:
            print(f'       inside of {line}')

        function = known and known.function(place - called)
        found = bool(known)
        if function:
            found = unwind(dump, known, function, place - function[0], registers)
        if found:
            address = dump.read(registers[RSP])
            registers[RSP] += 8
            found = address is not None and dump.module(address) is not None
        # Libraries of Windows and of the driver aren't here: look for the next address that a known one has left
        limit = registers[RSP] + 0x4000
        while not found and registers[RSP] < limit:
            address = dump.read(registers[RSP])
            if address is None:
                return
            registers[RSP] += 8
            module = dump.module(address)
            known = image(module[2], module[1]) if module else None
            found = bool(known) and known.after_call(address - module[0])
        if not found or not address:
            return
        called = True


main()

#!/usr/bin/env python3
"""Writes a TS file with some teletext pages, for "pilot-test -t 0x100".

Usage: teletext.py [seconds] > file.ts
"""

import sys

PID = 0x100
GERMAN = {'§': 0x40, 'Ä': 0x5B, 'Ö': 0x5C, 'Ü': 0x5D, '°': 0x60, 'ä': 0x7B, 'ö': 0x7C, 'ü': 0x7D, 'ß': 0x7E}


def ham84(v):
    d = [v >> i & 1 for i in range(4)]
    p1 = 1 ^ d[0] ^ d[2] ^ d[3]
    p2 = 1 ^ d[0] ^ d[1] ^ d[3]
    p3 = 1 ^ d[0] ^ d[1] ^ d[2]
    p4 = 1 ^ p1 ^ d[0] ^ p2 ^ d[1] ^ p3 ^ d[2] ^ d[3]
    return p1 | d[0] << 1 | p2 << 2 | d[1] << 3 | p3 << 4 | d[2] << 5 | p4 << 6 | d[3] << 7


def ham2418(v):
    bits = [0] * 25  # positions 1 to 24
    data = iter(v >> i & 1 for i in range(18))
    for i in range(1, 24):
        if i not in (1, 2, 4, 8, 16):
            bits[i] = next(data)
    for p in (1, 2, 4, 8, 16):
        bits[p] = 1 ^ sum(bits[i] for i in range(1, 24) if i & p and i != p) & 1
    bits[24] = 1 ^ sum(bits[1:24]) & 1
    value = sum(b << i - 1 for i, b in enumerate(bits) if i)
    return [value & 255, value >> 8 & 255, value >> 16]


def parity(c):
    return c | (0 if bin(c).count('1') & 1 else 0x80)


def encode(text, width=40):
    codes = [GERMAN.get(c, ord(c)) for c in text]
    assert len(codes) <= width, (len(codes), text)
    return [parity(c) for c in codes + [32] * (width - len(codes))]


def packet(magazine, row, data):
    address = (magazine & 7) | row << 3
    line = [ham84(address & 15), ham84(address >> 4)] + data
    assert len(line) == 42, len(line)
    return bytes(int(f'{b:08b}'[::-1], 2) for b in line)


def page(number, rows, sub=0, links=None, accents=(), suppress=False, serial=True):
    """rows: text by row number, with spacing attributes as characters below 0x20."""
    magazine, tens, units = number // 100, number // 10 % 10, number % 10
    control = [units, tens, sub % 10, sub // 10 | 8, 0, 0, 1 if suppress else 0, (1 if serial else 0) | 8]
    header = [ham84(v) for v in control] + encode(f' VDR-Text {number} Sa 27.12. 20:15:00'.ljust(32)[:32], 32)
    lines = [packet(magazine, 0, header)]
    if accents:  # (row, column, mode, data)
        triplets = []
        for row, column, mode, data in accents:
            triplets += [(40 + row % 24) | 4 << 6, column | mode << 6 | data << 11]
        triplets += [63 | 31 << 6] * (13 - len(triplets))
        lines.append(packet(magazine, 26, [ham84(0)] + [b for t in triplets for b in ham2418(t)]))
    lines += [packet(magazine, row, encode(text)) for row, text in sorted(rows.items())]
    if links:
        data = [ham84(0)]
        for link in list(links) + [0, 0]:
            m = (link // 100 ^ magazine) & 7
            t, u = (link // 10 % 10, link % 10) if link else (15, 15)
            data += [ham84(v) for v in (u, t, 15, 7 | (m & 1) << 3, 15, 3 | (m >> 1) << 2)]
        lines.append(packet(magazine, 27, data + [ham84(15), 0, 0]))
    return lines


def pages():
    big = '\x01\x1d\x07\x0d  VDR-Text'
    logo = '\x12\x1e\x7f\x7f\x11\x14\x1a\x35\x35\x19\x35\x35\x1f\x07Bild'
    yield page(100, {
        2: big, 5: '\x03Übersicht', 7: '\x07Nachrichten\x06...............\x07112-115',
        8: '\x07Sport\x06.....................\x07200', 9: '\x07Wetter für Köln\x06...........\x07170',
        10: '\x07Fernsehen\x06.................\x07300', 12: logo, 14: '\x02Cafe kostet 3,100 oder 12.345',
        16: '\x05\x08Blinkt\x09 steht\x18geheim', 18: '\x04\x1d\x07Weiß auf Blau \x1c Schwarz',
        24: '\x01Rot\x02Grün\x03Gelb\x06Blau'},
        links=(112, 200, 300, 899), accents=((14, 4, 0x12, ord('e')), (14, 31, 0x0F, 0x56)))
    for sub in 1, 2, 3:
        yield page(112, {2: big, 5: f'\x03Meldung {sub} von 3', 7: '\x07Straße gesperrt, §7: 20°'}, sub=sub, links=(100, 113, 200, 170))
    for number in (113, 114, 115, 170, 200, 300, 301, 899):
        yield page(number, {2: big, 5: f'\x03Dies ist Seite {number}', 7: '\x07Zurück zu\x06100'})
    yield page(150, {20: '\x0d\x0b\x0bUntertitel\x0a\x0a'}, suppress=True)
    yield [packet(8, 0, [ham84(15)] * 2 + [ham84(0)] * 6 + encode('', 32))]  # time filling


def transport_stream(seconds):
    lines = [line for p in pages() for line in p]
    out, counter, position = bytearray(), 0, 0
    for field in range(seconds * 25):
        clock = field * 3600
        pcr = clock & (1 << 33) - 1
        out += bytes([0x47, 1, 0xFF, 0x20, 183, 0x10, pcr >> 25 & 255, pcr >> 17 & 255, pcr >> 9 & 255, pcr >> 1 & 255, (pcr & 1) << 7 | 0x7E, 0]).ljust(188, b'\xff')
        data = b'\x10'
        for n in range(7):  # 368 bytes including the header fit into two packets
            data += bytes([0x02, 44, 0xE0 | 7 + n, 0xE4]) + lines[position % len(lines)]
            position += 1
        head = bytes([0x80, 0x80, 36, 0x21 | clock >> 29 & 14, clock >> 22 & 255, 1 | clock >> 14 & 254, clock >> 7 & 255, 1 | clock << 1 & 254]) + b'\xff' * 31
        pes = b'\0\0\1\xbd' + (len(head) + len(data)).to_bytes(2, 'big') + head + data
        pes += b'\xff' * (-len(pes) % 184)
        for i in range(0, len(pes), 184):
            out += bytes([0x47, (0x40 if i == 0 else 0) | PID >> 8, PID & 255, 0x10 | counter]) + pes[i:i + 184]
            counter = counter + 1 & 15
    return out


if __name__ == '__main__':
    sys.stdout.buffer.write(transport_stream(int(sys.argv[1]) if len(sys.argv) > 1 else 8))

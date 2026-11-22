"""Minimal PE32 loader: maps sections at their virtual addresses and lists imports.

Only what the recompiler needs. No relocations are applied (the target has a fixed
base and no .reloc section; BROWSER_PORT_PLAN.md §1.1).
"""
import struct
from dataclasses import dataclass, field


@dataclass
class Section:
    name: str
    va: int          # absolute virtual address
    vsize: int
    raw_off: int
    raw_size: int
    chars: int

    @property
    def end(self):
        return self.va + max(self.vsize, self.raw_size)

    @property
    def executable(self):
        return bool(self.chars & 0x20000000)


@dataclass
class Import:
    dll: str          # upper-case DLL name, e.g. "KERNEL32.DLL"
    name: str         # function name, or "#<ordinal>"
    ordinal: int      # -1 when imported by name
    slot: int         # absolute address of the IAT slot


@dataclass
class PEImage:
    path: str
    sha256: str
    image_base: int
    entry: int                   # absolute
    size_of_image: int
    stack_reserve: int
    stack_commit: int
    sections: list = field(default_factory=list)
    imports: list = field(default_factory=list)
    image: bytearray = None      # size_of_image bytes, index = va - image_base

    # ---- byte access by absolute address ----
    def contains(self, va, n=1):
        return self.image_base <= va and va + n <= self.image_base + self.size_of_image

    def u8(self, va):
        return self.image[va - self.image_base]

    def u32(self, va):
        o = va - self.image_base
        return struct.unpack_from('<I', self.image, o)[0]

    def bytes_at(self, va, n):
        o = va - self.image_base
        return bytes(self.image[o:o + n])

    def section_of(self, va):
        for s in self.sections:
            if s.va <= va < s.va + max(s.vsize, s.raw_size):
                return s
        return None

    @property
    def text(self):
        return next(s for s in self.sections if s.name == '.text')

    def in_text(self, va):
        t = self.text
        return t.va <= va < t.va + t.vsize


def load_pe(path):
    import hashlib
    data = open(path, 'rb').read()
    sha = hashlib.sha256(data).hexdigest()
    if data[:2] != b'MZ':
        raise ValueError('not an MZ file')
    pe_off = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b'PE\0\0':
        raise ValueError('no PE signature')
    machine, nsec, _ts, _sym, _nsym, opt_size, _chars = struct.unpack_from('<HHIIIHH', data, pe_off + 4)
    if machine != 0x14C:
        raise ValueError('not i386')
    opt = pe_off + 24
    magic = struct.unpack_from('<H', data, opt)[0]
    if magic != 0x10B:
        raise ValueError('not PE32')
    entry_rva = struct.unpack_from('<I', data, opt + 16)[0]
    image_base = struct.unpack_from('<I', data, opt + 28)[0]
    size_of_image = struct.unpack_from('<I', data, opt + 56)[0]
    size_of_headers = struct.unpack_from('<I', data, opt + 60)[0]
    stack_reserve, stack_commit = struct.unpack_from('<II', data, opt + 72)
    ndirs = struct.unpack_from('<I', data, opt + 92)[0]
    dirs = [struct.unpack_from('<II', data, opt + 96 + 8 * i) for i in range(ndirs)]

    img = PEImage(path=path, sha256=sha, image_base=image_base, entry=image_base + entry_rva,
                  size_of_image=size_of_image, stack_reserve=stack_reserve, stack_commit=stack_commit)
    img.image = bytearray(size_of_image)
    img.image[:size_of_headers] = data[:size_of_headers]
    sec_off = opt + opt_size
    for i in range(nsec):
        name, vsize, va, raw_size, raw_off, _a, _b, _c, _d, chars = struct.unpack_from('<8sIIIIIIHHI', data, sec_off + 40 * i)
        s = Section(name.rstrip(b'\0').decode('latin-1'), image_base + va, vsize, raw_off, raw_size, chars)
        img.sections.append(s)
        n = min(raw_size, vsize if vsize else raw_size)
        img.image[va:va + n] = data[raw_off:raw_off + n]

    # imports (directory 1)
    imp_rva, _imp_size = dirs[1] if ndirs > 1 else (0, 0)
    if imp_rva:
        o = imp_rva
        while True:
            oft, _t, _f, name_rva, ft = struct.unpack_from('<IIIII', img.image, o)
            if not (oft or name_rva or ft):
                break
            dll = img.image[name_rva:img.image.index(0, name_rva)].decode('latin-1').upper()
            lookup = oft if oft else ft
            j = 0
            while True:
                ent = struct.unpack_from('<I', img.image, lookup + 4 * j)[0]
                if ent == 0:
                    break
                slot = image_base + ft + 4 * j
                if ent & 0x80000000:
                    ordn = ent & 0xFFFF
                    img.imports.append(Import(dll, '#%d' % ordn, ordn, slot))
                else:
                    nm = img.image[ent + 2:img.image.index(0, ent + 2)].decode('latin-1')
                    img.imports.append(Import(dll, nm, -1, slot))
                j += 1
            o += 20
    return img

"""Mafia II keeps its options in %LOCALAPPDATA%\\2K Games\\Mafia II\\Saves\\<id>\\profile.dat, read against the game's edit\\tables\\gameparams.bin.
A line-for-line port of tools/UnhobbleX/Mafia2Profile.cs, which documents the format; anything unexpected raises before a byte is written."""


class BadData(Exception):
    pass


class _Bits:
    def __init__(self, data, pos):
        self.data, self.pos = data, pos

    def read(self, n):
        if self.pos + n > len(self.data) * 8:
            raise BadData("Read past the end of the file.")
        v = 0
        for i in range(n):
            if (self.data[self.pos >> 3] >> (self.pos & 7)) & 1:
                v |= 1 << i
            self.pos += 1
        return v

    def string(self):
        s = []
        while True:
            c = self.read(8)
            if c == 0:
                return "".join(s)
            if len(s) > 4096:
                raise BadData("Unterminated string.")
            s.append(chr(c))

    def write(self, pos, n, v):
        for i in range(n):
            mask = 1 << (pos & 7)
            if (v >> i) & 1:
                self.data[pos >> 3] |= mask
            else:
                self.data[pos >> 3] &= ~mask & 0xFF
            pos += 1


def _i32(u):
    return u - (1 << 32) if u & 0x80000000 else u


class _Node:
    def __init__(self, t):
        self.type, self.path, self.min, self.max, self.bits, self.kids = t, "", 0, 0, 0, []


class _Value:
    def __init__(self, pos, lo, hi):
        self.pos, self.bits, self.min, self.max, self.number, self.text = pos, 0, lo, hi, 0, None


def _bits_for(rng):
    i = 1
    while i < 32 and ((1 << i) - 1) < rng:
        i += 1
    return i


def _schema(b, parent):
    t = b.read(4)
    if t == 8:
        return None
    n = _Node(t)
    b.read(32)
    name = b.string()
    n.path = parent + "." + name if parent else name
    if t in (5, 6):
        while True:
            k = _schema(b, n.path)
            if k is None:
                break
            n.kids.append(k)
    elif t == 0:
        b.read(1)
    elif t in (1, 4):
        n.min = _i32(b.read(32))
        n.max = _i32(b.read(32))
        n.bits = _bits_for((n.max - n.min) & 0xFFFFFFFF)
        b.read(n.bits)
    elif t == 2:
        b.read(32); b.read(32); b.read(32)
        step = b.read(32)
        if step not in (0, 0x80000000):
            raise BadData("Stepped float %s is not supported." % n.path)
    elif t == 3:
        b.read(32)
        b.string()
    elif t == 7:
        b.read(64); b.read(64); b.read(64)
    else:
        raise BadData("Unknown game-params node type %d." % t)
    return n


def _values(b, n, into):
    if n.type in (5, 6):
        for k in n.kids:
            _values(b, k, into)
        return
    v = _Value(b.pos, n.min, n.max)
    if n.type == 0:
        v.bits, v.max, v.number = 1, 1, b.read(1)
    elif n.type in (1, 4):
        v.bits = n.bits
        v.number = n.min + b.read(n.bits)
    elif n.type == 2:
        b.read(32)
    elif n.type == 3:
        v.text = b.string()
    elif n.type == 7:
        b.read(64)
    into[n.path] = v


def _load(profile, game_params):
    with open(game_params, "rb") as f:
        schema_bytes = f.read()
    sb = _Bits(schema_bytes, 0)
    root = _schema(sb, "")
    if root is None or root.path != "gameparams" or sb.pos + 8 < len(schema_bytes) * 8:
        raise BadData("gameparams.bin was not recognised.")
    with open(profile, "rb") as f:
        data = bytearray(f.read())
    if (len(data) < 0x60 or data[0:4] != b"PRFL" or int.from_bytes(data[4:8], "little", signed=True) != 0x16
            or data[0x48:0x4C] != b"EOHD" or int.from_bytes(data[0x4C:0x50], "little", signed=True) != -1):
        raise BadData("profile.dat header was not recognised.")
    bits = _Bits(data, 640)
    values = {}
    _values(bits, root, values)
    header_name = data[0x10:0x30].decode("ascii", "replace").rstrip("\0")
    pn = values.get("gameparams.ProfileName")
    if pn is None or pn.text != header_name:
        raise BadData("profile.dat does not match gameparams.bin.")
    return values, data, bits


def _option(values, name):
    v = values.get("gameparams.Options.VideoSettings." + name)
    if v is None or v.bits == 0:
        raise BadData("Option %s is missing." % name)
    if v.number < v.min or v.number > v.max:
        raise BadData("Option %s has an unexpected value %d." % (name, v.number))
    return v


def read(profile, game_params, name):
    """A video option's value, for example "ApexPhysx": 0 off, 1 medium, 2 high."""
    values, _, _ = _load(profile, game_params)
    return _option(values, name).number


def _hash(data):
    """The file ends with a 4-byte hash of everything before it, then the hash's length (4): h = h * 33 + byte from 5381, bytes signed."""
    h = 5381
    for x in data[:len(data) - 8]:
        h = (h * 33 + (x - 256 if x >= 128 else x)) & 0xFFFFFFFF
    return h


def _signed(data):
    return int.from_bytes(data[-4:], "little", signed=True) == 4 and int.from_bytes(data[-8:-4], "little") == _hash(data)


def set_value(profile, game_params, name, value):
    """Sets a video option; writes the file only when the value changes, and returns whether it did (the game's hash is renewed)."""
    values, data, bits = _load(profile, game_params)
    v = _option(values, name)
    if value < v.min or value > v.max:
        raise ValueError("Option %s takes %d to %d." % (name, v.min, v.max))
    if v.number == value:
        return False
    signed = _signed(data)
    bits.write(v.pos, v.bits, (value - v.min) & 0xFFFFFFFF)
    if signed:
        data[-8:-4] = _hash(data).to_bytes(4, "little")
    with open(profile, "wb") as f:
        f.write(data)
    return True

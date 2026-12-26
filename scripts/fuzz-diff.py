#!/usr/bin/env python3
"""Holds the readers of blood-aws against other implementations of the same formats.

    AWS_FUZZ_DUMP=1 scripts/fuzz.sh cbor.decode 200000 | scripts/fuzz-diff.py check
    scripts/fuzz-diff.py vectors > aws/fuzz_vectors_tests.blood

`check` reads the `fuzz-dump TARGET INPUT RESULT` lines a fuzz target prints with
AWS_FUZZ_DUMP: the input in hexadecimal, and what the reader of blood-aws made of it, in one
way of writing a value that this script has too (`!` for an input that was refused). It reads
the same input with the implementation here and says where the two part. The targets it
knows: cbor.decode, json.decode, eventstream.decode.

- CBOR: a decoder of RFC 8949 written here, from the RFC and not from aws/cbor.blood, with
  the limits the SDK documents: a map key is a text, an integer fits an i64, nesting stops
  at 128, simple values other than false, true, null and undefined are refused.
- JSON: the `json` module of Python, told to keep the text of a number and every key of an
  object, and to refuse NaN and Infinity.
- Event stream: a decoder written here from the description of the format
  (application/vnd.amazon.eventstream), with CRC-32 from zlib.

`vectors` writes a Blood test file of inputs made here, with a generator of its own and a
fixed seed, and what this script reads them as: a small set that `blood test` holds the
readers against every time. It writes the same file every time it is run.

Python 3.8 or later, and nothing outside its standard library.
"""
import json
import random
import struct
import sys
import zlib

MAX_DEPTH = 128
I64_MAX = (1 << 63) - 1


class Refused(Exception):
    pass


# --- CBOR -----------------------------------------------------------------------------------

def cbor_canon(data: bytes) -> str:
    out = []
    at = _cbor_item(data, 0, 0, out)
    if at != len(data):
        raise Refused("bytes after the item")
    return "".join(out)


def _cbor_arg(data, at, info):
    if info < 24:
        return info, at
    if info > 27:
        raise Refused("no such length")
    width = 1 << (info - 24)
    if at + width > len(data):
        raise Refused("cut")
    return int.from_bytes(data[at:at + width], "big"), at + width


def _cbor_string(data, at, major, info):
    if info != 31:
        n, at = _cbor_arg(data, at, info)
        if at + n > len(data):
            raise Refused("cut")
        return data[at:at + n], at + n
    pieces = []
    while True:
        if at >= len(data):
            raise Refused("cut")
        first = data[at]
        at += 1
        if first == 0xFF:
            return b"".join(pieces), at
        if first >> 5 != major or first & 0x1F == 31:
            raise Refused("a piece that is no string")
        n, at = _cbor_arg(data, at, first & 0x1F)
        if at + n > len(data):
            raise Refused("cut")
        pieces.append(data[at:at + n])
        at += n


def _cbor_float(bits64: bytes) -> str:
    value = struct.unpack(">d", bits64)[0]
    if value != value:
        return "fnan"
    return "f" + bits64.hex()


def _cbor_item(data, at, depth, out):
    if depth > MAX_DEPTH:
        raise Refused("too deep")
    if at >= len(data):
        raise Refused("cut")
    first = data[at]
    at += 1
    major, info = first >> 5, first & 0x1F
    if major in (0, 1):
        n, at = _cbor_arg(data, at, info)
        if n > I64_MAX:
            raise Refused("no i64")
        out.append("i%d" % (n if major == 0 else -1 - n))
        return at
    if major == 2:
        content, at = _cbor_string(data, at, major, info)
        out.append("b" + content.hex())
        return at
    if major == 3:
        content, at = _cbor_string(data, at, major, info)
        try:
            content.decode("utf-8")
        except UnicodeDecodeError:
            raise Refused("no UTF-8")
        out.append("s" + content.hex())
        return at
    if major == 4:
        out.append("[")
        if info == 31:
            while True:
                if at >= len(data):
                    raise Refused("cut")
                if data[at] == 0xFF:
                    at += 1
                    break
                at = _cbor_item(data, at, depth + 1, out)
                out.append(",")
        else:
            n, at = _cbor_arg(data, at, info)
            if n > len(data) - at:
                raise Refused("cut")
            for _ in range(n):
                at = _cbor_item(data, at, depth + 1, out)
                out.append(",")
        out.append("]")
        return at
    if major == 5:
        out.append("{")
        n = None
        if info != 31:
            n, at = _cbor_arg(data, at, info)
            if n > (len(data) - at) // 2:
                raise Refused("cut")
        count = 0
        while True:
            if n is None:
                if at >= len(data):
                    raise Refused("cut")
                if data[at] == 0xFF:
                    at += 1
                    break
            elif count == n:
                break
            key = []
            at = _cbor_item(data, at, depth + 1, key)
            if not key[0].startswith("s") or len(key) != 1:
                raise Refused("a key that is no text")
            out.append(key[0][1:] + ":")
            at = _cbor_item(data, at, depth + 1, out)
            out.append(",")
            count += 1
        out.append("}")
        return at
    if major == 6:
        n, at = _cbor_arg(data, at, info)
        out.append("t%d(" % n)
        at = _cbor_item(data, at, depth + 1, out)
        out.append(")")
        return at
    if info == 20:
        out.append("F")
    elif info == 21:
        out.append("T")
    elif info in (22, 23):
        out.append("n")
    elif info == 25:
        n, at = _cbor_arg(data, at, info)
        out.append(_cbor_float(struct.pack(">d", struct.unpack(">e", n.to_bytes(2, "big"))[0])))
    elif info == 26:
        n, at = _cbor_arg(data, at, info)
        out.append(_cbor_float(struct.pack(">d", struct.unpack(">f", n.to_bytes(4, "big"))[0])))
    elif info == 27:
        n, at = _cbor_arg(data, at, info)
        out.append(_cbor_float(n.to_bytes(8, "big")))
    else:
        raise Refused("a simple value")
    return at


# --- JSON -----------------------------------------------------------------------------------

class _Number(str):
    pass


class _Pairs(list):
    pass


def _refuse_constant(name):
    raise Refused(name)


def _json_depth(value) -> int:
    # Not by recursion: what is measured is how deep the value is.
    deepest, stack = 0, [(value, 1)]
    while stack:
        v, d = stack.pop()
        deepest = max(deepest, d)
        if isinstance(v, _Pairs):
            stack.extend((inner, d + 1) for _, inner in v)
        elif isinstance(v, list):
            stack.extend((inner, d + 1) for inner in v)
    return deepest


def _json_text(text: str) -> str:
    # An escape of half a surrogate pair stands for no character: U+FFFD, as std.json reads it.
    return "".join("\ufffd" if 0xD800 <= ord(c) <= 0xDFFF else c for c in text).encode("utf-8").hex()


def _json_show(value, out):
    if value is None:
        out.append("n")
    elif value is True:
        out.append("T")
    elif value is False:
        out.append("F")
    elif isinstance(value, _Number):
        out.append("#" + value)
    elif isinstance(value, str):
        out.append("s" + _json_text(value))
    elif isinstance(value, _Pairs):
        out.append("{")
        for key, inner in value:
            out.append(_json_text(key) + ":")
            _json_show(inner, out)
            out.append(",")
        out.append("}")
    else:
        out.append("[")
        for inner in value:
            _json_show(inner, out)
            out.append(",")
        out.append("]")


def json_read(data: bytes):
    """The value, or Refused. RecursionError where Python gives up on the nesting."""
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        raise Refused("no UTF-8")
    try:
        return json.loads(text, parse_int=_Number, parse_float=_Number, parse_constant=_refuse_constant, object_pairs_hook=_Pairs)
    except ValueError as e:
        raise Refused(str(e))


def json_canon(data: bytes) -> str:
    out = []
    _json_show(json_read(data), out)
    return "".join(out)


# --- Event stream ---------------------------------------------------------------------------

MAX_MESSAGE = 1 << 30


def eventstream_canon(data: bytes) -> str:
    if len(data) < 16:
        raise Refused("less than a frame")
    total, headers_len, prelude_crc = struct.unpack(">III", data[:12])
    if zlib.crc32(data[:8]) != prelude_crc:
        raise Refused("the checksum of the lengths")
    if total < 16 or total > MAX_MESSAGE or headers_len > total - 16:
        raise Refused("lengths")
    if total != len(data):
        raise Refused("not one message")
    if zlib.crc32(data[:-4]) != struct.unpack(">I", data[-4:])[0]:
        raise Refused("the checksum of the message")
    block = data[12:12 + headers_len]
    out = []
    at = 0

    def take(n):
        nonlocal at
        if at + n > len(block):
            raise Refused("cut")
        piece = block[at:at + n]
        at += n
        return piece

    while at < len(block):
        name_len = take(1)[0]
        if name_len == 0:
            raise Refused("no name")
        name = take(name_len)
        try:
            name.decode("utf-8")
        except UnicodeDecodeError:
            raise Refused("a name that is no UTF-8")
        kind = take(1)[0]
        out.append(name.hex() + "=")
        if kind == 0:
            out.append("T")
        elif kind == 1:
            out.append("F")
        elif kind == 2:
            out.append("b%d" % struct.unpack(">b", take(1))[0])
        elif kind == 3:
            out.append("h%d" % struct.unpack(">h", take(2))[0])
        elif kind == 4:
            out.append("i%d" % struct.unpack(">i", take(4))[0])
        elif kind == 5:
            out.append("l%d" % struct.unpack(">q", take(8))[0])
        elif kind == 6:
            out.append("x" + take(struct.unpack(">H", take(2))[0]).hex())
        elif kind == 7:
            text = take(struct.unpack(">H", take(2))[0])
            try:
                text.decode("utf-8")
            except UnicodeDecodeError:
                raise Refused("a text that is no UTF-8")
            out.append("s" + text.hex())
        elif kind == 8:
            out.append("t%d" % struct.unpack(">q", take(8))[0])
        elif kind == 9:
            out.append("u" + take(16).hex())
        else:
            raise Refused("no such type")
        out.append(",")
    out.append("|" + data[12 + headers_len:-4].hex())
    return "".join(out)


def eventstream_bytes(headers: bytes, payload: bytes) -> bytes:
    lengths = struct.pack(">II", 16 + len(headers) + len(payload), len(headers))
    front = lengths + struct.pack(">I", zlib.crc32(lengths)) + headers + payload
    return front + struct.pack(">I", zlib.crc32(front))


# --- check ----------------------------------------------------------------------------------

READERS = {"cbor.decode": cbor_canon, "json.decode": json_canon, "eventstream.decode": eventstream_canon}

# How deep std.json reads: a document Python reads and std.json refuses is no disagreement
# when it nests deeper than this.
JSON_DEPTH_OF_STD = 64


def expected(target: str, data: bytes):
    """What `target` should make of `data`, or None when this script cannot say."""
    try:
        return READERS[target](data)
    except Refused:
        return "!"
    except RecursionError:
        return None


def check(lines) -> int:
    seen, parted, unknown = 0, 0, 0
    for line in lines:
        at = line.find("fuzz-dump ")
        if at < 0:
            continue
        parts = line[at:].split()
        if len(parts) == 3:
            # An empty input leaves its place empty.
            parts = [parts[0], parts[1], "", parts[2]]
        if len(parts) != 4 or parts[1] not in READERS:
            continue
        _, target, hexed, got = parts
        data = bytes.fromhex(hexed)
        want = expected(target, data)
        seen += 1
        if want is None:
            unknown += 1
            continue
        if want == got:
            continue
        if target == "json.decode" and got == "!" and _json_depth(json_read(data)) > JSON_DEPTH_OF_STD:
            continue
        parted += 1
        if parted <= 20:
            print("%s parts on %s\n  blood-aws: %s\n  here:      %s" % (target, hexed, got[:300], want[:300]))
    print("fuzz-diff: %d inputs, %d the two read differently, %d this script could not read" % (seen, parted, unknown))
    return 1 if parted else 0


# --- vectors --------------------------------------------------------------------------------

def _cbor_head(rng, major, n):
    """The head of an item, not always in its shortest form."""
    widths = [w for w, most in ((0, 23), (1, 0xFF), (2, 0xFFFF), (4, 0xFFFFFFFF), (8, (1 << 64) - 1)) if n <= most]
    width = widths[0] if rng.random() < 0.7 else rng.choice(widths)
    if width == 0:
        return bytes([major << 5 | n])
    return bytes([major << 5 | {1: 24, 2: 25, 4: 26, 8: 27}[width]]) + n.to_bytes(width, "big")


def _cbor_make(rng, depth):
    kind = rng.randrange(12 if depth < 4 else 8)
    if kind == 0:
        return _cbor_head(rng, 0, rng.choice([0, 1, 23, 24, 255, 256, 65535, 65536, 1 << 32, I64_MAX, I64_MAX + 1, (1 << 64) - 1]))
    if kind == 1:
        return _cbor_head(rng, 1, rng.choice([0, 23, 24, 1000, I64_MAX, I64_MAX + 1]))
    if kind == 2:
        content = bytes(rng.randrange(256) for _ in range(rng.randrange(5)))
        if rng.random() < 0.3:
            return b"\x5f" + _cbor_head(rng, 2, len(content)) + content + _cbor_head(rng, 2, 0) + b"\xff"
        return _cbor_head(rng, 2, len(content)) + content
    if kind == 3:
        content = rng.choice(["", "a", "é", "日本", "\u0000", "😀", "name"]).encode("utf-8")
        if rng.random() < 0.15:
            content = rng.choice([b"\xff", b"\xc3", b"\xed\xa0\x80", b"\xc0\xaf"])
        if rng.random() < 0.3 and len(content) > 1:
            # In two pieces, and not always between two characters.
            cut = rng.randrange(1, len(content))
            return b"\x7f" + _cbor_head(rng, 3, cut) + content[:cut] + _cbor_head(rng, 3, len(content) - cut) + content[cut:] + b"\xff"
        return _cbor_head(rng, 3, len(content)) + content
    if kind == 4:
        return rng.choice([b"\xf4", b"\xf5", b"\xf6", b"\xf7", b"\xf0", b"\xf8\x20", b"\xff", b"\xfc"])
    if kind == 5:
        return b"\xf9" + rng.choice([b"\x00\x00", b"\x80\x00", b"\x3c\x00", b"\x7c\x00", b"\xfc\x00", b"\x7e\x00", b"\x00\x01", b"\x03\xff", b"\x7b\xff", b"\xc0\x00"])
    if kind == 6:
        return b"\xfa" + struct.pack(">f", rng.choice([0.0, 1.5, -2.25, 3.4028234663852886e38, 1e-45, float("inf"), float("nan")]))
    if kind == 7:
        return b"\xfb" + struct.pack(">d", rng.choice([0.0, -0.0, 1.1, 1e308, 5e-324, float("-inf"), float("nan"), 1700000000.123]))
    if kind == 8:
        items = [_cbor_make(rng, depth + 1) for _ in range(rng.randrange(4))]
        if rng.random() < 0.3:
            return b"\x9f" + b"".join(items) + b"\xff"
        return _cbor_head(rng, 4, len(items)) + b"".join(items)
    if kind == 9:
        entries = []
        for _ in range(rng.randrange(4)):
            key = rng.choice(["a", "b", "a", "name", ""]).encode()
            head = _cbor_head(rng, 3, len(key)) + key if rng.random() < 0.9 else _cbor_head(rng, 0, 1)
            entries.append(head + _cbor_make(rng, depth + 1))
        if rng.random() < 0.3:
            return b"\xbf" + b"".join(entries) + b"\xff"
        return _cbor_head(rng, 5, len(entries)) + b"".join(entries)
    if kind == 10:
        return _cbor_head(rng, 6, rng.choice([1, 0, 2, 55799, (1 << 64) - 1])) + _cbor_make(rng, depth + 1)
    made = _cbor_make(rng, depth + 1)
    # Cut short, or with a byte too many.
    return made[:-1] if rng.random() < 0.5 else made + b"\x00"


def _json_make(rng, depth):
    kind = rng.randrange(10 if depth < 4 else 7)
    space = rng.choice(["", "", " ", "\n", "\t\r "])
    if kind == 0:
        return rng.choice(["null", "true", "false", "nul", "True", "NaN", "Infinity", "-Infinity"])
    if kind == 1:
        return rng.choice(["0", "-0", "1", "-1", "9223372036854775807", "9223372036854775808", "-9223372036854775809", "18446744073709551616", "123456789012345678901234567890"])
    if kind == 2:
        return rng.choice(["1.5", "-0.0", "1e5", "1E+5", "1e-5", "1.0e400", "0.1e-400", "01", "1.", ".5", "+1", "0x10", "1e", "--1", "1.5.5"])
    if kind in (3, 4):
        return '"' + rng.choice(["", "a", "é", "日本", "\\n", "\\u0041", "\\ud83d\\ude00", "\\ud800", "\\udc00x", "\\/", "\\\"", "\\x", "\\u12", "\t", "\\u0000", "a\\\\"]) + '"'
    if kind == 5:
        return rng.choice(["", " ", "\ufeff1", "1 2", "[1,]", "{,}", "[1 2]", "{\"a\" 1}", "{\"a\":}", "{a:1}", "'a'", "[", "]", "{\"a\":1,}", "/**/1"])
    if kind in (6, 7):
        return "[" + space + ("," + space).join(_json_make(rng, depth + 1) for _ in range(rng.randrange(4))) + space + "]"
    members = []
    for _ in range(rng.randrange(4)):
        members.append('"' + rng.choice(["a", "b", "a", "", "é", "\\u0061"]) + '"' + space + ":" + space + _json_make(rng, depth + 1))
    return "{" + ("," + space).join(members) + "}"


def _eventstream_make(rng):
    headers = b""
    for _ in range(rng.randrange(4)):
        name = rng.choice([b":message-type", b":event-type", b"a", "é".encode(), b"x" * 255])
        kind = rng.randrange(10)
        if kind < 2:
            value = b""
        elif kind == 2:
            value = bytes([rng.choice([0, 1, 0x7F, 0x80, 0xFF])])
        elif kind == 3:
            value = rng.choice([b"\x00\x00", b"\x7f\xff", b"\x80\x00", b"\xff\xff"])
        elif kind == 4:
            value = rng.choice([b"\x00\x00\x00\x01", b"\x7f\xff\xff\xff", b"\x80\x00\x00\x00"])
        elif kind in (5, 8):
            value = rng.choice([b"\x00" * 8, b"\x7f" + b"\xff" * 7, b"\x80" + b"\x00" * 7, b"\x00\x00\x01\x8b\xcf\xe5\x68\x00"])
        elif kind == 6:
            content = bytes(rng.randrange(256) for _ in range(rng.randrange(6)))
            value = struct.pack(">H", len(content)) + content
        elif kind == 7:
            content = rng.choice([b"event", b"", "日本".encode(), b"application/json"])
            value = struct.pack(">H", len(content)) + content
        else:
            value = bytes(range(16))
        headers += bytes([len(name)]) + name + bytes([kind]) + value
    payload = rng.choice([b"", b"{}", b"{\"n\":1}", bytes(rng.randrange(256) for _ in range(9))])
    whole = eventstream_bytes(headers, payload)
    damage = rng.randrange(10)
    if damage == 0 and headers:
        # A header that is not what the format has, under checksums that are right.
        spoiled = rng.choice([headers[:-1], b"\x00" + headers, headers + b"\x01a\x0a", headers + b"\x01\xff\x00", headers + b"\x01a\x07\x00\x01\xff", headers + b"\x01a\x06\xff\xff"])
        return eventstream_bytes(spoiled, payload)
    if damage == 1:
        at = rng.randrange(len(whole))
        return whole[:at] + bytes([whole[at] ^ 0x40]) + whole[at + 1:]
    if damage == 2:
        return whole[:rng.randrange(len(whole))]
    if damage == 3:
        return whole + whole
    return whole


def vectors() -> str:
    rng = random.Random(20261226)
    made = {"cbor.decode": [], "json.decode": [], "eventstream.decode": []}
    wanted = {"cbor.decode": 90, "json.decode": 90, "eventstream.decode": 60}
    makers = {
        "cbor.decode": lambda: _cbor_make(rng, 0),
        "json.decode": lambda: _json_make(rng, 0).encode("utf-8"),
        "eventstream.decode": lambda: _eventstream_make(rng),
    }
    for target, cases in made.items():
        seen = set()
        tries = 0
        while len(cases) < wanted[target] and tries < 100000:
            tries += 1
            data = makers[target]()
            if data in seen or len(data) > 120 and target != "eventstream.decode" or len(data) > 400:
                continue
            seen.add(data)
            cases.append((data.hex(), expected(target, data)))
    lines = [
        "/// Inputs made by `scripts/fuzz-diff.py vectors`, and what the implementations in that script",
        "/// read them as: Python's `json`, and a CBOR and an event stream decoder written there from",
        "/// the descriptions of the formats. The readers of this package are held against them here.",
        "/// This file is written by that script: change the script, and write the file again.",
        "namespace aws",
        "",
    ]
    for target, name in (("cbor.decode", "CBOR_VECTORS"), ("json.decode", "JSON_VECTORS")):
        lines.append("priv const %s: [[str; 2]; %d] = [" % (name, len(made[target])))
        lines.extend('    ["%s", "%s"],' % case for case in made[target])
        lines.append("]")
        lines.append("")
    lines += [
        'test "fuzz vectors: CBOR is read as a decoder written from RFC 8949 reads it" {',
        "    let parted: u64 = 0",
        "    for v in CBOR_VECTORS {",
        "        let read = try aws.cbor.decode(aws.fuzz.unhex(v[0]))",
        '        let shown = ""',
        "        match read {",
        "            .Ok(value) => cbor_canon(value, mut shown),",
        '            .Err(_) => shown.push("!"),',
        "        }",
        "        if shown != v[1] {",
        '            dbg("${v[0]} is read as ${shown}, and elsewhere as ${v[1]}")',
        "            parted += 1",
        "        }",
        "    }",
        "    assert parted == 0",
        "}",
        "",
        'test "fuzz vectors: JSON is read as Python reads it" {',
        "    let parted: u64 = 0",
        "    for v in JSON_VECTORS {",
        "        let read = try std.json.decode_bytes<std.json.Value>(aws.fuzz.unhex(v[0]))",
        '        let shown = ""',
        "        match read {",
        "            .Ok(value) => json_canon(value, mut shown),",
        '            .Err(_) => shown.push("!"),',
        "        }",
        "        if shown != v[1] {",
        '            dbg("${v[0]} is read as ${shown}, and elsewhere as ${v[1]}")',
        "            parted += 1",
        "        }",
        "    }",
        "    assert parted == 0",
        "}",
        "",
        "namespace aws.eventstream",
        "",
        "priv const FUZZ_VECTORS: [[str; 2]; %d] = [" % len(made["eventstream.decode"]),
    ]
    lines.extend('    ["%s", "%s"],' % case for case in made["eventstream.decode"])
    lines += [
        "]",
        "",
        'test "fuzz vectors: a message is read as a decoder written from the description of the format reads it" {',
        "    let parted: u64 = 0",
        "    for v in FUZZ_VECTORS {",
        "        let read = try decode(aws.fuzz.unhex(v[0]))",
        "        let shown = match read {",
        "            .Ok(m) => fuzz_canon(m),",
        '            .Err(_) => "!",',
        "        }",
        "        if shown != v[1] {",
        '            dbg("${v[0]} is read as ${shown}, and elsewhere as ${v[1]}")',
        "            parted += 1",
        "        }",
        "    }",
        "    assert parted == 0",
        "}",
        "",
    ]
    return "\n".join(lines)


def main(argv) -> int:
    if len(argv) == 2 and argv[1] == "check":
        return check(sys.stdin)
    if len(argv) == 2 and argv[1] == "vectors":
        sys.stdout.write(vectors())
        return 0
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))

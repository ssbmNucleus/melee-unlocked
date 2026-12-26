#!/usr/bin/env python3
# Generates port/runtime/abi/mu_wire.gen.h from port/runtime/abi/mu_wire.toml.
# SPDX-License-Identifier: GPL-2.0-or-later
"""usage: gen_wire.py [--check] [--schema FILE] [--out FILE]

mu_wire.toml is the one definition of the byte layouts the game and the host exchange through
the command channel (MuHostApi.slippi_command). This writes the C header both programs include:
named offsets and sizes, typed big-endian accessors, the payload-size validator, and a hash
of every layout.

--check writes nothing: it exits 1 when the header on disk is not what the schema generates
(the quick tier runs this, so a schema edit without a regenerated header cannot merge), or when
the schema is inconsistent (a field not at its declared `at`, a size that does not add up).

The header is committed, so neither build needs Python to compile."""
import argparse
import hashlib
import re
import sys
import tomllib
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
SCHEMA = ROOT / "port/runtime/abi/mu_wire.toml"
OUT = ROOT / "port/runtime/abi/mu_wire.gen.h"
# (bytes, C type, signed, little-endian). leu32 and lef32 still travel as the machine's own bytes.
SCALARS = {
    "u8": (1, "unsigned int", False, False), "s8": (1, "int", True, False),
    "u16": (2, "unsigned int", False, False), "s16": (2, "int", True, False),
    "u24": (3, "unsigned int", False, False),
    "u32": (4, "unsigned int", False, False), "s32": (4, "int", True, False),
    "f32": (4, "unsigned int", False, False),   # raw IEEE-754 bits: no float crosses as a float
    "leu32": (4, "unsigned int", False, True), "lef32": (4, "unsigned int", False, True),
}
class SchemaError(Exception):
    pass
def dims_of(field):
    count = field.get("count", [])
    dims = [count] if isinstance(count, int) else list(count)
    if any(not isinstance(d, int) or d < 1 for d in dims) or len(dims) > 2:
        raise SchemaError(f"{field['name']}: count must be one or two positive numbers")
    return dims
def element_size(field, structs):
    kind = field["type"]
    if kind in SCALARS:
        return SCALARS[kind][0]
    if kind == "bytes":
        if not isinstance(field.get("size"), int) or field["size"] < 1:
            raise SchemaError(f"{field['name']}: bytes needs a size")
        return field["size"]
    if kind in structs:
        return structs[kind]["size"]
    raise SchemaError(f"{field['name']}: unknown type {kind}")
def layout(fields, structs, where):
    """Returns (placed fields, total size). A placed field: dict with offset, element, dims."""
    placed, offset, seen = [], 0, set()
    for field in fields:
        name = field["name"]
        if name in seen:
            raise SchemaError(f"{where}: field {name} appears twice")
        seen.add(name)
        dims = dims_of(field)
        element = element_size(field, structs)
        if "at" in field and field["at"] != offset:
            raise SchemaError(f"{where}.{name}: declared at {field['at']}, laid out at {offset}")
        total = element
        for d in dims:
            total *= d
        placed.append({**field, "offset": offset, "element": element, "dims": dims, "total": total})
        offset += total
    return placed, offset
def claim(names, name, message):
    if name in names: raise SchemaError(message)
    names.add(name)
def load(schema_path):
    data = tomllib.loads(schema_path.read_text(encoding="utf-8"))
    if data.get("schema") != 1:
        raise SchemaError("schema must be 1")
    structs = {}
    for name, table in data.get("struct", {}).items():
        for field in table["fields"]:
            if field["type"] not in SCALARS and field["type"] != "bytes":
                raise SchemaError(f"struct {name}: members must be scalars or bytes")
            if "count" in field:
                raise SchemaError(f"struct {name}: members cannot be arrays")
        placed, size = layout(table["fields"], {}, f"struct {name}")
        structs[name] = {"fields": placed, "size": size}
    messages, operations, names, headers = [], [], set(), set()
    for command, table in data.get("command", {}).items():
        short = table["name"]
        claim(names, short, f"command name {short} appears twice")
        if "ops" in table:
            ops = table["ops"]
            if not isinstance(ops, dict) or not ops:
                raise SchemaError(f"{command}: ops needs a table of named byte values")
            seen = set()
            for name, number in ops.items():
                if not re.fullmatch(r"[a-z][a-z0-9_]*", name) or type(number) is not int or not 0 <= number <= 255:
                    raise SchemaError(f"{command}: invalid opcode {name} = {number}")
                if number in seen:
                    raise SchemaError(f"{command}: duplicate opcode {number}")
                seen.add(number)
            header = table.get("op_header")
            if "op_header" in table:
                if not isinstance(header, str) or not re.fullmatch(r"mu_[a-z0-9_]+\.gen\.h", header) or header in headers or header == OUT.name:
                    raise SchemaError(f"{command}: invalid or duplicate opcode header {header}")
                headers.add(header)
            operations.append((command, short, ops, header))
        public_layouts = table.get("op_header") if "variants" in table else None
        messages.extend(message_layouts(command, short, table, structs, header=public_layouts))
        for variant, shape in table.get("variants", {}).items():
            operation = shape.get("op", variant)
            if operation not in table.get("ops", {}) or not re.fullmatch(r"[a-z][a-z0-9_]*", variant):
                raise SchemaError(f"{command}: invalid operation for layout {variant}")
            name = f"{short}_{variant}"
            claim(names, name, f"operation layout name {name} appears twice")
            messages.extend(message_layouts(command, name, shape, structs, operation, table.get("op_header")))
        for fmt, shape in table.get("formats", {}).items():
            if not re.fullmatch(r"[a-z][a-z0-9_]*", fmt):
                raise SchemaError(f"{command}: invalid format {fmt}")
            name = f"{short}_{fmt}"
            claim(names, name, f"format layout name {name} appears twice")
            messages.extend(message_layouts(command, name, shape, structs))
    return (structs, messages, payload_sizes(data.get("command", {}), messages), operations,
            load_streams(data.get("stream", {})))
def message_layouts(command, short, table, structs, operation=None, header=None):
    for side in ("payload", "reply"):
        if side not in table:
            continue
        part = table[side]
        where = f"{command}.{short}.{side}"
        placed, size = layout(part["fields"], structs, where)
        if part.get("size") != size:
            raise SchemaError(f"{where}: size says {part.get('size')}, fields add up to {size}")
        minimum = part.get("min_size", size)
        if side == "payload" and ("min_size" in part or part.get("open_tail")):
            raise SchemaError(f"{where}: a payload has one exact size")
        if minimum > size or (minimum != size and minimum not in [f["offset"] for f in placed]):
            raise SchemaError(f"{where}: min_size must be the offset of a field")
        empty_variant = part.get("empty_variant", False)
        if "empty_variant" in part and (side != "payload" or size == 0 or type(empty_variant) is not bool):
            raise SchemaError(f"{where}: empty_variant requires a nonempty payload")
        yield {"command": command, "short": short, "side": side, "fields": placed,
                         "size": size, "min_size": minimum, "open_tail": bool(part.get("open_tail")),
                         "empty_variant": empty_variant, "doc": table.get("doc", ""),
               "operation": operation, "header": header}
def load_streams(tables):
    """A variable-length record: fields in order, read and written with a cursor."""
    streams = []
    names = set()
    for name, table in tables.items():
        if not re.fullmatch(r"[a-z][a-z0-9_]*", name) or name in names:
            raise SchemaError(f"invalid or duplicate stream {name}")
        names.add(name)
        steps, seen = [], set()
        for step in table["steps"]:
            sname, kind = step["name"], step["type"]
            if not re.fullmatch(r"[a-z][a-z0-9_]*", sname) or sname in seen:
                raise SchemaError(f"stream {name}: invalid or duplicate step {sname}")
            seen.add(sname)
            if kind not in SCALARS and kind not in ("str", "lstr"):
                raise SchemaError(f"stream {name}.{sname}: unknown type {kind}")
            if kind in SCALARS and SCALARS[kind][3]:
                raise SchemaError(f"stream {name}.{sname}: little-endian types belong on a fixed layout")
            count = step.get("count", 1)
            if isinstance(count, str):
                if not re.fullmatch(r"[a-z][a-z0-9_]*", count):
                    raise SchemaError(f"stream {name}.{sname}: bad repeat {count}")
            elif type(count) is not int or count < 1:
                raise SchemaError(f"stream {name}.{sname}: count must be a positive number or a step name")
            steps.append({"name": sname, "type": kind, "count": count})
        streams.append({"name": name, "doc": table.get("doc", ""), "steps": steps,
                        "max_bytes": int(table.get("max_bytes", 0)),
                        "reply_limit": int(table.get("reply_limit", 0))})
    return streams
def payload_sizes(commands, messages):
    """Group exact payload widths by the registry entry that owns the command byte."""
    owners = {}
    for message in messages:
        if message["side"] != "payload" or message["operation"] is not None:
            continue
        command = message["command"]
        table = commands[command]
        owner = table.get("shares_id_with", command)
        if owner != command:
            target = commands.get(owner, {})
            if ("payload" not in target or "shares_id_with" in target or
                    target.get("validate_payload", True) != table.get("validate_payload", True)):
                raise SchemaError(f"{command}: invalid shared payload owner {owner}")
        if not table.get("validate_payload", True):
            continue
        sizes = owners.setdefault(owner, {})
        for size in ((0, message["size"]) if message["empty_variant"] else (message["size"],)):
            if size in sizes:
                raise SchemaError(f"{command}: {owner} already has a {size}-byte payload")
            sizes[size] = f"MUW_{message['short'].upper()}_TX_SIZE" if size else "0"
    return owners
def canonical(structs, messages, payloads, operations, streams):
    """The text the schema hash covers: every name, type and offset; no comments."""
    lines = []
    for name in sorted(structs):
        for f in structs[name]["fields"]:
            lines.append(f"struct {name} {f['name']} {f['type']} {f['offset']} {f['element']}")
    for m in messages:
        if m["operation"] is not None:
            lines.append(f"layout {m['short']} op {m['operation']}")
        lines.append(f"{m['command']} {m['side']} {m['size']} {m['min_size']} {int(m['open_tail'])}")
        for f in m["fields"]:
            lines.append(f"  {f['name']} {f['type']} {f['offset']} {f['element']} {f['dims']}")
    for command, sizes in sorted(payloads.items()):
        lines.append(f"validate {command} {sorted(sizes)}")
    for command, _, ops, _ in operations:
        lines.extend(f"op {command} {name} {number}" for name, number in ops.items())
    for stream in streams:
        lines.append(f"stream {stream['name']} {stream['max_bytes']} {stream['reply_limit']}")
        for step in stream["steps"]:
            lines.append(f"  {step['name']} {step['type']} {step['count']}")
    return "\n".join(lines) + "\n"
def reader(kind, expr):
    size, _ctype, signed, little = SCALARS[kind]
    if size == 1:
        return f"(int)(signed char){expr}[0]" if signed else f"{expr}[0]"
    parts = []
    for i in range(size):
        shift = 8 * i if little else 8 * (size - 1 - i)
        parts.append(f"{expr}[{i}]" if shift == 0 else f"((unsigned int){expr}[{i}] << {shift})")
    value = "(" + " | ".join(parts) + ")"
    if size == 2 and signed:
        return f"(int)(short){value}"
    if signed:
        return f"(int){value}"
    return value
def writer(kind, expr):
    size, _ctype, _signed, little = SCALARS[kind]
    shifts = [8 * i if little else 8 * (size - 1 - i) for i in range(size)]
    return " ".join(f"{expr}[{i}] = (unsigned char)((unsigned int)v >> {s});" if s
                    else f"{expr}[{i}] = (unsigned char)v;" for i, s in enumerate(shifts))
def emit_accessors(out, const, func, field, member=None):
    """Accessors for one field, or for `member` of the struct elements of `field`."""
    dims = field["dims"]
    index_params = "".join(f", unsigned int {n}" for n in "ij"[:len(dims)])
    base = const
    if len(dims) == 1:
        position = f"{base} + i * {base}_STRIDE"
    elif len(dims) == 2:
        position = f"{base} + (i * {dims[1]}u + j) * {base}_STRIDE"
    else:
        position = base
    kind, name = field["type"], func
    if member:
        kind, name = member["type"], f"{func}_{member['name']}"
        position = f"{position} + {member['offset']}"
    if kind == "bytes":
        out.append(f"static inline const unsigned char* {name}(const unsigned char* p{index_params}) "
                   f"{{ return p + {position}; }}")
        out.append(f"static inline unsigned char* {name}_mut(unsigned char* p{index_params}) "
                   f"{{ return p + {position}; }}")
        return
    ctype = SCALARS[kind][1]
    out.append(f"static inline {ctype} {name}(const unsigned char* p{index_params}) "
               f"{{ const unsigned char* q = p + {position}; return {reader(kind, 'q')}; }}")
    setter = name.replace(func, func.rsplit("_" + field["name"], 1)[0] + "_set_" + field["name"], 1)
    out.append(f"static inline void {setter}(unsigned char* p{index_params}, {ctype} v) "
               f"{{ unsigned char* q = p + {position}; {writer(kind, 'q')} }}")
def emit_ops(out, command, short, ops):
    out.extend([f"/* ---- {command} opcodes ---- */", "enum {"])
    out.extend(f"    MUW_{short.upper()}_OP_{name.upper()} = {number}," for name, number in ops.items())
    out.extend(["};", ""])
def emit_layout(out, m, structs):
    side = "TX" if m["side"] == "payload" else "RX"
    const = f"MUW_{m['short'].upper()}_{side}"
    func = f"muw_{m['short']}_{side.lower()}"
    out.append(f"/* ---- {m['command']} {m['side']}"
               + (f": {m['doc']}" if m["doc"] and m["side"] == "payload" else "") + " ---- */")
    out.append("enum {")
    for f in m["fields"]:
        name = f"{const}_{f['name'].upper()}"
        doc = f"   /* {f['doc']} */" if f.get("doc") else ""
        out.append(f"    {name} = {f['offset']},{doc}")
        if f["dims"]:
            out.append(f"    {name}_STRIDE = {f['element']},"); out.append(f"    {name}_COUNT = {f['dims'][0]},")
            if len(f["dims"]) == 2: out.append(f"    {name}_COUNT2 = {f['dims'][1]},")
        if f["type"] == "bytes": out.append(f"    {name}_BYTES = {f['element']},")
        if f["type"] in structs:
            for member in structs[f["type"]]["fields"]:
                if member["type"] == "bytes" and m["operation"] is not None:
                    out.append(f"    {name}_{member['name'].upper()}_BYTES = {member['element']},")
    out.append(f"    {const}_SIZE = {m['size']},")
    if m["side"] == "reply":
        out.append(f"    {const}_MIN_SIZE = {m['min_size']},"); out.append(f"    {const}_OPEN_TAIL = {int(m['open_tail'])},")
    out.append("};")
    for f in m["fields"]:
        if f["type"] in structs:
            for member in structs[f["type"]]["fields"]:
                emit_accessors(out, f"{const}_{f['name'].upper()}", f"{func}_{f['name']}", f, member)
        else:
            emit_accessors(out, f"{const}_{f['name'].upper()}", f"{func}_{f['name']}", f)
    out.append("")
def emit_streams(streams):
    """Cursor readers and writers. `str` is a length byte plus ASCII; `lstr` skips the ASCII check."""
    out = []
    for stream in streams:
        name, prefix = stream["name"], f"muw_{stream['name']}"
        const = f"MUW_{name.upper()}"
        doc = f": {stream['doc']}" if stream["doc"] else ""
        out.append(f"/* ---- stream {name}{doc} ---- */")
        limits = []
        if stream["max_bytes"]:
            limits.append(f"    {const}_MAX_BYTES = {stream['max_bytes']},")
        if stream["reply_limit"]:
            limits.append(f"    {const}_REPLY_LIMIT = {stream['reply_limit']},")
        for step in stream["steps"]:
            if isinstance(step["count"], int) and step["count"] != 1:
                limits.append(f"    {const}_{step['name'].upper()}_COUNT = {step['count']},")
            elif isinstance(step["count"], str):
                limits.append(f"    /* {step['name']} repeats {step['count']} times */")
        if limits:
            out.extend(["enum {", *limits, "};"])
        out.append(f"typedef struct {prefix}_cursor {{ const unsigned char* p; unsigned int n, at; int bad; }} {prefix}_cursor;")
        out.append(f"typedef struct {prefix}_writer {{ unsigned char* p; unsigned int cap, at; int bad; }} {prefix}_writer;")
        for chunk in (
            f"static inline unsigned int {prefix}_take(struct {prefix}_cursor* c, unsigned int n) {{\n    unsigned int v = 0, i;\n    if (c->bad || c->at + n > c->n) {{ c->bad = 1; return 0; }}\n    for (i = 0; i < n; ++i) v = (v << 8) | c->p[c->at++];\n    return v;\n}}",
            f"static inline const unsigned char* {prefix}_take_bytes(struct {prefix}_cursor* c, unsigned int* n) {{\n    unsigned int len; const unsigned char* s;\n    *n = 0;\n    if (c->bad || c->at >= c->n) {{ c->bad = 1; return 0; }}\n    len = c->p[c->at++];\n    if (c->at + len > c->n) {{ c->bad = 1; return 0; }}\n    s = len ? c->p + c->at : 0;\n    c->at += len; *n = len; return s;\n}}",
            f"static inline void {prefix}_put(struct {prefix}_writer* w, unsigned int n, unsigned int v) {{\n    unsigned int i;\n    if (w->bad || w->at + n > w->cap) {{ w->bad = 1; return; }}\n    for (i = 0; i < n; ++i) w->p[w->at++] = (unsigned char)(v >> (8 * (n - 1 - i)));\n}}",
            f"static inline void {prefix}_put_bytes(struct {prefix}_writer* w, const char* s, unsigned int n, int ascii) {{\n    unsigned int i;\n    if (n > 255u) {{ w->bad = 1; n = 0; }}\n    if (ascii) for (i = 0; i < n; ++i) {{\n        unsigned char ch = (unsigned char)s[i];\n        if (ch < 32u || ch >= 127u) {{ w->bad = 1; n = 0; break; }}\n    }}\n    if (w->bad || w->at + 1u + n > w->cap) {{ w->bad = 1; return; }}\n    w->p[w->at++] = (unsigned char)n;\n    for (i = 0; i < n; ++i) w->p[w->at++] = (unsigned char)s[i];\n}}",
        ):
            out.extend(chunk.split("\n"))
        for step in stream["steps"]:
            kind, step_name = step["type"], step["name"]
            take, put = f"{prefix}_take_{step_name}", f"{prefix}_put_{step_name}"
            if kind in ("str", "lstr"):
                ascii = 1 if kind == "str" else 0
                out.append(f"static inline const unsigned char* {take}(struct {prefix}_cursor* c, unsigned int* n) "
                           f"{{ return {prefix}_take_bytes(c, n); }}")
                out.append(f"static inline void {put}(struct {prefix}_writer* w, const char* s, unsigned int n) "
                           f"{{ {prefix}_put_bytes(w, s, n, {ascii}); }}")
            else:
                width = SCALARS[kind][0]
                out.append(f"static inline unsigned int {take}(struct {prefix}_cursor* c) "
                           f"{{ return {prefix}_take(c, {width}u); }}")
                out.append(f"static inline void {put}(struct {prefix}_writer* w, unsigned int v) "
                           f"{{ {prefix}_put(w, {width}u, v); }}")
        out.append("")
    return out
def opcode_headers(operations, structs, messages):
    for command, short, ops, header in operations:
        if not header:
            continue
        guard = header.upper().replace(".", "_")
        lines = ["/* GENERATED by tools/gen_wire.py from mu_wire.toml. Do not edit.",
                 " * SPDX-License-Identifier: GPL-2.0-or-later */",
                 f"#ifndef {guard}", f"#define {guard}", ""]
        emit_ops(lines, command, short, ops)
        for message in messages:
            if message["header"] == header:
                emit_layout(lines, message, structs)
        yield header, "\n".join([*lines, "#endif", ""])
def generate(structs, messages, payloads, operations, streams):
    digest = hashlib.sha256(canonical(structs, messages, payloads, operations, streams).encode()).hexdigest()
    out = ("/* GENERATED by tools/gen_wire.py from mu_wire.toml. Do not edit: edit the schema and run\n"
           " * the generator. Both programs include this file.\n * SPDX-License-Identifier: GPL-2.0-or-later\n *\n"
           " * MUW_<COMMAND>_<TX|RX>_<FIELD>          byte offset of the field\n"
           " * ..._STRIDE / ..._COUNT / ..._COUNT2    for arrays: bytes per element, elements\n"
           " * MUW_<COMMAND>_OP_<NAME>                opcode or selector byte\n"
           " * ..._BYTES                              for byte fields: bytes per element\n"
           " * MUW_<COMMAND>_<TX|RX>_SIZE             fixed layout size; _MIN_SIZE its shortest prefix\n"
           " * muw_<command>_<tx|rx>_<field>(p[, i[, j]])        read (big-endian, unless the type is leu32 or lef32)\n"
           " * muw_<command>_<tx|rx>_set_<field>(p[, i[, j]], v) write\n"
           " * muw_<stream>_take_<field> / muw_<stream>_put_<field>   a variable-length record, in schema order\n"
           " * TX is what the game sends (the payload), RX what the host answers (the reply). */\n"
           "#ifndef MU_WIRE_GEN_H\n#define MU_WIRE_GEN_H\n\n#include \"mu_commands.h\"\n\n"
           "/* Fingerprint of the layouts below. */\n" + f"#define MUW_SCHEMA_HASH 0x{digest[:8]}u\n\n"
           "/* The accessors assume 8-bit bytes and 32-bit int, as every target of this port has. */\n"
           "typedef char muw_int_is_32_bits[(sizeof(int) == 4 && sizeof(short) == 2) ? 1 : -1];\n").split("\n")
    for command, short, ops, header in operations:
        if header:
            out.extend([f'#include "{header}"', ""])
        else:
            emit_ops(out, command, short, ops)
    for message in messages:
        if message["header"] is None:
            emit_layout(out, message, structs)
    out.extend(emit_streams(streams))
    out.extend([
        "/* The bridge checks fixed sizes and requires storage for nonempty payloads.",
        " * Commands with their own validation fall through to their handlers. */",
        "static inline int muw_payload_valid(unsigned int command, const unsigned char* payload, unsigned int size)",
        "{",
        "    switch (command) {",
    ])
    for command, sizes in payloads.items():
        checks = [f"(size == {name} && payload)" if size else "size == 0"
                  for size, name in sorted(sizes.items())]
        out.append(f"    case {command}: return {' || '.join(checks)};")
    out.extend(["    default: return 1;", "    }", "}", ""])
    out.append("#endif")
    return "\n".join(out) + "\n"
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--schema", type=Path, default=SCHEMA)
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    try:
        structs, messages, payloads, operations, streams = load(args.schema)
        outputs = [(args.out, generate(structs, messages, payloads, operations, streams))]
        outputs.extend((args.out.with_name(name), text) for name, text in opcode_headers(operations, structs, messages))
    except (SchemaError, KeyError, tomllib.TOMLDecodeError) as error:
        print(f"gen_wire: {args.schema.name}: {error}", file=sys.stderr)
        return 1
    for path, text in outputs:
        current = path.read_text(encoding="utf-8") if path.exists() else ""
        if args.check:
            if current != text:
                print(f"gen_wire: {path.name} is not what {args.schema.name} generates.\n"
                      "Run: python tools/gen_wire.py", file=sys.stderr)
                return 1
            print(f"gen_wire: {path.name} matches {args.schema.name}")
        elif current != text:
            path.write_text(text, encoding="utf-8", newline="\n")
            print(f"gen_wire: wrote {path}")
    return 0
if __name__ == "__main__":
    sys.exit(main())

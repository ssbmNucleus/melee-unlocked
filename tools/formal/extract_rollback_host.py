#!/usr/bin/env python3
"""Cut the production rollback functions out of their sources for the rollback model check.

    python tools/formal/extract_rollback_host.py OUT_DIR DECOMP_DIR

The model check (sourceport/game/tests/formal/) runs the real rollback code of both peers in one
process. That code lives in large files full of process-wide state, so the check compiles the text
of the functions it needs, unchanged, inside small fixtures. Every piece is found by its exact
first line: a rename or a removed function fails the build here, so the check cannot keep running
against a stale copy. PIECES below is the whole list: one output file per source file.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOKENS = re.compile(r'/\*[\s\S]*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{};]')

# Output file -> (source, pieces). A piece is the first line of a definition (leading spaces
# aside); it is copied through its closing brace, or through its semicolon when that comes first.
# A pair (case label, method head) wraps the braced body of one `case LABEL: {` in a method, inside
# a do/while so that its `break` still leaves it.
PIECES = {
    # The Slippi layer's network half: the pad queue, send, receive and ack.
    "rollback_net.inc": ("port/runtime/hle/slippi_net.cpp", [
        "void Packet::append(",
        "Packet& Packet::operator<<(uint8_t v)",
        "Packet& Packet::operator<<(uint16_t v)",
        "Packet& Packet::operator<<(uint32_t v)",
        "bool Packet::check(",
        "Packet& Packet::operator>>(uint8_t& v)",
        "Packet& Packet::operator>>(uint32_t& v)",
        "Packet& Packet::operator>>(int32_t& v)",
        "void NetplayClient::SendSlippiPad(",
        "std::unique_ptr<RemotePadOutput> NetplayClient::GetSlippiRemotePad(",
        "void NetplayClient::DropOldRemoteInputs(",
        "void NetplayClient::FillDroppedPlayerInputs(",
        "void NetplayClient::ForceDisconnectPlayer(",
        "void NetplayClient::ForceDisconnect(",
        ("NP_MSG_SLIPPI_PAD", "void NetplayClient::OnPad(Packet& packet, ENetPeer* peer)"),
        ("NP_MSG_SLIPPI_PAD_ACK", "void NetplayClient::OnAck(Packet& packet, ENetPeer* peer)"),
    ]),
    # The Slippi layer's per-frame half, included inside the fixture's host struct.
    "rollback_online.inc": ("port/runtime/hle/slippi_online.cpp", [
        "bool should_skip_online_frame(",
        "bool should_advance_online_frame(",
        "void prepare_opponent_inputs(",
        "void handle_online_inputs(",
    ]),
    # The direct two-client session (--p2p-*): members of RollbackSession::Impl, included inside the
    # fixture's session struct. InputTransport is compiled whole from its own file.
    "rollback_p2p.inc": ("port/runtime/mu_net/rollback_session.cpp", [
        "struct Run {",
        "bool playable() const",
        "uint8_t local_input_delay() const",
        "void begin_match(",
        "void commit_local(",
        "int32_t window_base() const",
        "int32_t window_latest() const",
        "bool should_skip(",
        "bool should_advance(",
        "void compare_checksums(",
        "void build_reply(",
        "void early_block(",
        "void inputs(",
    ]),
    "rollback_p2p_constants.inc": ("port/runtime/mu_net/rollback_session.cpp", [
        "constexpr int kSyncInterval =",
        "constexpr size_t kMaxChecksums =",
        "const char kTranscriptDomain[] =",
    ]),
    # The game thread around the rollback code: the pad timer, the raw pad sample and the scene loop.
    "rollback_scene.inc": ("DECOMP", [
        ("src/melee/lb/lb_0195.c", "void fn_800195FC(void)"),
        ("src/sysdolphin/baselib/controller.c", "static void HSD_PadRawQueueShift("),
        ("src/sysdolphin/baselib/controller.c", "void HSD_PadRenewRawStatus(bool err_check)"),
        ("src/melee/gm/gmscene.c", "static inline void draw_scene(void)"),
        ("src/melee/gm/gmscene.c", "void gm_801A4D34(void (*on_frame)(void), UNUSED GameSceneInfo* info)"),
    ]),
}


def block(text, start):
    """The text from `start` through the brace that closes the first brace after it, or through
    the first semicolon when no brace is open."""
    depth = 0
    for token in TOKENS.finditer(text, start):
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
        if depth == 0 and token.group() in ("}", ";"):
            tail = re.match(r"[ \w]*;", text[token.end():]) if token.group() == "}" else None   # `struct Run {...} run;`
            return text[start:token.end()] + (tail.group() if tail else "")
    raise SystemExit("unbalanced braces after offset %d" % start)


def find_one(text, pattern, what, source):
    found = list(re.finditer(pattern, text, re.MULTILINE))
    if len(found) != 1:
        raise SystemExit("%s: expected one %s, found %d" % (source, what, len(found)))
    return found[0]


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    out_dir, decomp = Path(sys.argv[1]), Path(sys.argv[2])
    for name, (source, pieces) in PIECES.items():
        out = ["/* Generated from production sources by tools/formal/extract_rollback_host.py; do not edit. */\n"]
        for piece in pieces:
            path = ROOT / source
            if source == "DECOMP":
                path, piece = decomp / piece[0], piece[1]
            text = path.read_text(encoding="utf-8")
            if isinstance(piece, tuple):
                label, head = piece
                at = find_one(text, r"^[ \t]*case " + re.escape(label) + r": \{", "'case %s: {'" % label, path.name)
                out.append("%s {\n  do %s while (0);\n}\n" % (head, block(text, at.end() - 1)))
            else:
                at = find_one(text, r"^[ \t]*" + re.escape(piece), "definition starting with %r" % piece, path.name)
                out.append(block(text, at.start()) + "\n")
        (out_dir / name).write_text("".join(out), encoding="utf-8")


if __name__ == "__main__":
    main()

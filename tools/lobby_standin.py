"""HTTP helpers used by rotation_room_standin, excerpted from website scripts/lobby_standin.py."""
import hashlib
import hmac
import json
import re
import secrets
from http.server import BaseHTTPRequestHandler

MAX_BODY_BYTES = 1024
DRAIN_MAX_BYTES = 65536   # a refused body up to this size is read and dropped, not left on the socket
NAME_RE = re.compile(r'[A-Za-z0-9._!?-]([A-Za-z0-9 ._!?-]{0,13}[A-Za-z0-9._!?-])?')
BUILD_RE = re.compile(r'retail|[0-9a-f]{8,16}')
UUID_RE = re.compile(r'[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}')
TOKEN_RE = re.compile(r'[A-Za-z0-9_-]{43}')
BEARER_RE = re.compile(r'Bearer (\S+)')
CREDENTIAL_NAME_RE = re.compile(r'key|token|secret|pass|uid|auth|cookie|session', re.IGNORECASE)

class LobbyError(Exception):
    def __init__(self, status, code, message, headers=None):
        super().__init__(message)
        self.status = status
        self.code = code
        self.message = message
        self.headers = headers or {}


def bad_body(message):
    return LobbyError(400, 'invalid_body', message)


def _v4(text):
    parts = text.split('.')
    if len(parts) == 4 and all(re.fullmatch(r'[0-9]{1,3}', p) and int(p) <= 255 for p in parts):
        return '.'.join(str(int(p)) for p in parts)
    return None


def ip_key(raw):
    """The network an IP stands for, as doublesLobbies.js ipKey: IPv4 as is, IPv6 by /64."""
    ip = str(raw if raw is not None else '').strip().lower()
    if ':' not in ip:
        a = _v4(ip)
        return f'4:{a}' if a else None
    text = ip.split('%', 1)[0]
    tail = re.search(r'(?:^|:)([0-9]{1,3}(?:\.[0-9]{1,3}){3})\Z', text)
    if tail:
        a = _v4(tail.group(1))
        if not a:
            return None
        b = [int(x) for x in a.split('.')]
        text = f'{text[:len(text) - len(tail.group(1))]}{(b[0] << 8) | b[1]:x}:{(b[2] << 8) | b[3]:x}'
    halves = text.split('::')
    if len(halves) > 2:
        return None
    head = halves[0].split(':') if halves[0] else []
    groups = head
    if len(halves) == 2:
        rest = halves[1].split(':') if halves[1] else []
        missing = 8 - len(head) - len(rest)
        if missing < 1:
            return None
        groups = head + ['0'] * missing + rest
    if len(groups) != 8 or not all(re.fullmatch(r'[0-9a-f]{1,4}', g) for g in groups):
        return None
    full = [g.rjust(4, '0') for g in groups]
    if ':'.join(full[:6]) == '0000:0000:0000:0000:0000:ffff':
        n = int(full[6], 16) * 65536 + int(full[7], 16)
        return '4:' + '.'.join(str(x) for x in (n >> 24, (n >> 16) & 255, (n >> 8) & 255, n & 255))
    return '6:' + ':'.join(full[:4])


def hash_ip(key, salt):
    return hmac.new(salt, f'doubles-lobby-ip:v1:{key}'.encode(), hashlib.sha256).hexdigest()


def hash_token(token):
    return hashlib.sha256(token.encode()).hexdigest()


def new_token():
    return secrets.token_urlsafe(32)


def parse_lobby_id(raw):
    lobby_id = str(raw or '').lower()
    if not UUID_RE.fullmatch(lobby_id):
        raise LobbyError(400, 'invalid_parameter', 'id must be a lobby id (a UUID)')
    return lobby_id


def bearer_token(headers, what):
    m = BEARER_RE.fullmatch(headers.get('Authorization') or '')
    if not m or not TOKEN_RE.fullmatch(m.group(1)):
        raise LobbyError(401, 'unauthorized', f'Send the {what} token as "Authorization: Bearer <token>"')
    return m.group(1)


def _reject_constant(name):
    raise ValueError(name)


def read_json_body(request, allowed, required=False):
    text = request.read_text()
    if not text.strip():
        if required:
            raise bad_body('A JSON object body is required')
        return {}
    content_type = (request.headers.get('Content-Type') or '').split(';')[0].strip().lower()
    if content_type != 'application/json':
        raise LobbyError(415, 'unsupported_media_type', 'Send the body as Content-Type: application/json')
    try:
        body = json.loads(text, parse_constant=_reject_constant)
    except ValueError:
        raise bad_body('The body is not valid JSON') from None
    if not isinstance(body, dict):
        raise bad_body('The body must be a JSON object')
    for key in body:
        if key not in allowed:
            hint = ' Never send Slippi credentials (such as a play key) to this API.' \
                if CREDENTIAL_NAME_RE.search(key) else ''
            raise LobbyError(400, 'unknown_field',
                             f'Unknown field "{key}".{hint} Allowed: {", ".join(allowed) if allowed else "none"}')
    return body


def _is_integer(value):
    if isinstance(value, bool):
        return False
    return isinstance(value, int) or (isinstance(value, float) and value.is_integer())

def json_headers(cors=False, cache_control='no-store'):
    headers = {'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': cache_control,
               'X-Content-Type-Options': 'nosniff'}
    if cors:
        headers['Access-Control-Allow-Origin'] = '*'
    return headers


class Request:
    def __init__(self, handler, query):
        self.method = handler.command
        self.headers = handler.headers
        self.query = query
        self.peer = handler.client_address[0]
        self._handler = handler
        self._text = None

    def read_text(self):
        if self._text is None:
            self._text = self._handler.read_body_text()
        return self._text


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version = 'LobbyStandin/1'

    def read_body_text(self):
        """The body, as doublesLobbies.js readText: at most MAX_BODY_BYTES, UTF-8."""
        too_large = LobbyError(413, 'body_too_large', f'The body must be at most {MAX_BODY_BYTES} bytes')
        if 'chunked' in (self.headers.get('Transfer-Encoding') or '').lower():
            data, total, over = bytearray(), 0, False
            while True:
                line = self.rfile.readline(1024)
                try:
                    size = int(line.split(b';')[0].strip(), 16)
                except ValueError:
                    raise bad_body('The body is not valid chunked encoding') from None
                if size == 0:
                    while self.rfile.readline(1024) not in (b'\r\n', b'\n', b''):
                        pass
                    break
                total += size
                if total > DRAIN_MAX_BYTES:
                    raise too_large  # left unread: the connection closes
                chunk = self.rfile.read(size)
                self.rfile.readline(1024)
                over = over or len(data) + size > MAX_BODY_BYTES
                if not over:
                    data += chunk
            self.consumed = True
            if over:
                raise too_large
        else:
            declared = self.headers.get('Content-Length')
            if declared is None:
                data = b''
            elif not re.fullmatch(r'[0-9]+', declared) or int(declared) > MAX_BODY_BYTES:
                raise too_large  # respond() drains it, or closes the connection
            else:
                data = self.rfile.read(int(declared))
        self.consumed = True
        try:
            return bytes(data).decode('utf-8')
        except UnicodeDecodeError:
            raise bad_body('The body is not valid UTF-8') from None

    def respond(self, status, body, headers):
        data = b'' if body is None else json.dumps(body, separators=(',', ':'), ensure_ascii=False).encode()
        declared = self.headers.get('Content-Length') or ''
        if not self.consumed and 'chunked' not in (self.headers.get('Transfer-Encoding') or '').lower() \
                and re.fullmatch(r'[0-9]+', declared) and int(declared) <= DRAIN_MAX_BYTES:
            # Read and drop a body that was refused unread, so the client gets this answer
            # rather than a reset connection, and the connection stays usable.
            self.rfile.read(int(declared))
            self.consumed = True
        if not self.consumed:
            self.close_connection = True  # an unread body would be taken for the next request
        self.send_response(status)
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header('Content-Length', str(len(data)))
        if self.close_connection:
            self.send_header('Connection', 'close')
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(data)

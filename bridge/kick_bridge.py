#!/usr/bin/env python3
"""
KickVita bridge - lets a PS Vita talk to Kick's API.

Kick's API sits behind Cloudflare, which turns away clients whose TLS handshake does not look like a real
browser's (the Vita's does not). Run this on any computer or phone on the same Wi-Fi as the Vita; it repeats the
Vita's small JSON requests to kick.com with Chrome's exact TLS fingerprint (curl_cffi) and passes the answers back.
Video never goes through here: the Vita fetches the stream straight from Kick's video servers.

    pip install curl_cffi
    python kick_bridge.py            # then enter the address it prints in KickVita > Settings > Bridge address

Only kick.com API paths are forwarded (it is not an open proxy).

Chatting from the Vita: sign in once on this computer with Kick's official login (OAuth). You need a free Kick
developer app (kick.com > Settings > Developer) with the redirect URL http://localhost:8787/callback and the
scopes "Read user information" and "Write to Chat"; then:

    python kick_bridge.py --client-id YOUR_ID --client-secret YOUR_SECRET     (saved for next time)

and open http://localhost:8787/login in a browser on this computer. Your password is typed only on Kick's page;
the bridge keeps the sign-in token in kick_bridge_token.json (readable only by you) and refreshes it itself.
"""
import argparse
import base64
import hashlib
import html
import json
import os
import secrets
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlencode, urlsplit

try:
    from curl_cffi import requests as cffi_requests
except ImportError:  # pragma: no cover - explained to the user
    cffi_requests = None

VERSION = "1.3"
KICK_BASE = os.environ.get("KICKVITA_UPSTREAM", "https://kick.com")
ALLOWED_PREFIXES = ("/api/", "/stream/")
# /fetch?u=<address>: only these Kick hosts (API, preview pictures, category art, avatars)
ALLOWED_HOSTS = ("kick.com", "web.kick.com", "files.kick.com", "images.kick.com")
CACHE_SECONDS = {"/stream/": 15.0, "/api/v2/channels/": 8.0, "/api/search": 30.0, "/api/v1/subcategories": 120.0,
                 "/api/v1/livestreams": 15.0, "/images/": 3600.0, "/thumbnail": 60.0}
UPSTREAM_OVERRIDE = os.environ.get("KICKVITA_UPSTREAM")      # tests: send every host there
IMPERSONATE = os.environ.get("KICKVITA_IMPERSONATE", "chrome")

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG_FILE = os.environ.get("KICKVITA_CONFIG", os.path.join(HERE, "kick_bridge_config.json"))
TOKEN_FILE = os.environ.get("KICKVITA_TOKEN", os.path.join(HERE, "kick_bridge_token.json"))
ID_BASE = os.environ.get("KICKVITA_ID_BASE", "https://id.kick.com")        # Kick's sign-in server
API_BASE = os.environ.get("KICKVITA_API_BASE", "https://api.kick.com")     # Kick's official API
SCOPES = "user:read chat:write"

_session = None
_session_lock = threading.Lock()
_cache = {}
_cache_lock = threading.Lock()
_stats = {"requests": 0, "upstream": 0, "errors": 0}


def session():
    global _session
    with _session_lock:
        if _session is None:
            _session = cffi_requests.Session(impersonate=IMPERSONATE)
            _session.headers.update({
                "Accept": "application/json, text/plain, */*",
                "Accept-Language": "en-US,en;q=0.9",
                "Referer": "https://kick.com/",
            })
        return _session


def cache_ttl(path):
    if "/messages" in path:          # chat: always fresh
        return 0.0
    for key, ttl in CACHE_SECONDS.items():
        if key in path:
            return ttl
    return 0.0


def check_url(url):
    """an absolute https address on one of Kick's hosts -> (url to fetch, cache key), else None"""
    u = urlsplit(url)
    if u.scheme != "https" or u.hostname not in ALLOWED_HOSTS or u.username or u.port not in (None, 443):
        return None
    path = u.path or "/"
    if ".." in path:
        return None
    if u.hostname in ("kick.com", "web.kick.com") and not path.startswith(ALLOWED_PREFIXES):
        return None
    full = path + ("?" + u.query if u.query else "")
    if UPSTREAM_OVERRIDE:
        return UPSTREAM_OVERRIDE + "/" + u.hostname + full, url
    return url, url


def fetch(path_and_query, absolute=None):
    """path_and_query on kick.com, or absolute=(url, key) from check_url"""
    if absolute is None:
        absolute = (KICK_BASE + path_and_query, KICK_BASE + path_and_query)
    target, key = absolute
    ttl = cache_ttl(key)
    now = time.time()
    if ttl:
        with _cache_lock:
            hit = _cache.get(key)
            if hit and now - hit[0] < ttl:
                return hit[1], hit[2], hit[3]
    _stats["upstream"] += 1
    image = "files.kick.com" in key or "images.kick.com" in key or "/thumbnail" in key
    r = session().get(target, timeout=15, headers={"Accept": "image/*"} if image else None)
    body = r.content
    ctype = r.headers.get("content-type", "application/json")
    if r.status_code == 403:
        # a fresh session (new cookies) sometimes gets through after a challenge
        global _session
        with _session_lock:
            _session = None
    if ttl and r.status_code == 200:
        with _cache_lock:
            if len(_cache) > 500:
                _cache.clear()
            _cache[key] = (now, r.status_code, ctype, body)
    return r.status_code, ctype, body


# ---------------------------------------------------------------------------------------------------------------
# Signing in (Kick OAuth 2.1 with PKCE) and sending chat through Kick's official API
# ---------------------------------------------------------------------------------------------------------------
def _write_private(path, data):
    tmp = path + ".tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(data, f, indent=1)
    os.replace(tmp, path)
    try:
        os.chmod(path, 0o600)
    except OSError:
        pass


def _read_json(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


class Account:
    def __init__(self, port):
        self.port = port
        self.lock = threading.Lock()
        cfg = _read_json(CONFIG_FILE) or {}
        self.client_id = os.environ.get("KICKVITA_CLIENT_ID") or cfg.get("client_id") or ""
        self.client_secret = os.environ.get("KICKVITA_CLIENT_SECRET") or cfg.get("client_secret") or ""
        self.token = _read_json(TOKEN_FILE)
        self.pending = {}          # state -> (code_verifier, time)
        self.broadcasters = {}     # slug -> broadcaster_user_id
        self.http = None

    # --- setup ---
    def configure(self, client_id, client_secret):
        self.client_id, self.client_secret = client_id, client_secret
        _write_private(CONFIG_FILE, {"client_id": client_id, "client_secret": client_secret})

    @property
    def configured(self):
        return bool(self.client_id and self.client_secret)

    @property
    def redirect_uri(self):
        return "http://localhost:%d/callback" % self.port

    def _http(self):
        if self.http is None:
            self.http = cffi_requests.Session(impersonate=IMPERSONATE)
        return self.http

    # --- login ---
    def login_url(self):
        verifier = secrets.token_urlsafe(64)
        challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b"=").decode()
        state = secrets.token_urlsafe(24)
        now = time.time()
        with self.lock:
            self.pending = {k: v for k, v in self.pending.items() if now - v[1] < 900}
            self.pending[state] = (verifier, now)
        q = urlencode({"response_type": "code", "client_id": self.client_id, "redirect_uri": self.redirect_uri,
                       "scope": SCOPES, "code_challenge": challenge, "code_challenge_method": "S256", "state": state})
        return ID_BASE + "/oauth/authorize?" + q

    def finish_login(self, code, state):
        with self.lock:
            entry = self.pending.pop(state, None)
        if not entry or time.time() - entry[1] > 900:
            raise RuntimeError("This sign-in link expired or was not started here. Open /login again.")
        r = self._http().post(ID_BASE + "/oauth/token", data={
            "grant_type": "authorization_code", "client_id": self.client_id, "client_secret": self.client_secret,
            "redirect_uri": self.redirect_uri, "code_verifier": entry[0], "code": code}, timeout=15)
        if r.status_code != 200:
            raise RuntimeError("Kick refused the sign-in (HTTP %d): %s" % (r.status_code, r.text[:200]))
        self._store(r.json())
        self._load_user()

    def _store(self, t):
        tok = dict(self.token or {})
        tok["access_token"] = t["access_token"]
        if t.get("refresh_token"):
            tok["refresh_token"] = t["refresh_token"]
        try:
            exp = int(t.get("expires_in") or 3600)
        except ValueError:
            exp = 3600
        tok["expires_at"] = time.time() + exp
        tok["scope"] = t.get("scope", tok.get("scope", ""))
        with self.lock:
            self.token = tok
        _write_private(TOKEN_FILE, tok)

    def _load_user(self):
        r = self._api("GET", "/public/v1/users")
        if r.status_code == 200:
            data = (r.json().get("data") or [{}])[0]
            with self.lock:
                self.token["username"] = data.get("name", "")
                self.token["user_id"] = data.get("user_id")
            _write_private(TOKEN_FILE, self.token)

    def logout(self):
        with self.lock:
            self.token = None
        try:
            os.remove(TOKEN_FILE)
        except OSError:
            pass

    # --- token use ---
    def _refresh(self):
        tok = self.token or {}
        if not tok.get("refresh_token"):
            raise RuntimeError("Signed out: sign in again on the bridge's computer")
        r = self._http().post(ID_BASE + "/oauth/token", data={
            "grant_type": "refresh_token", "client_id": self.client_id, "client_secret": self.client_secret,
            "refresh_token": tok["refresh_token"]}, timeout=15)
        if r.status_code != 200:
            self.logout()
            raise RuntimeError("Your Kick sign-in ended: sign in again on the bridge's computer")
        self._store(r.json())

    def _api(self, method, path, **kw):
        if not self.token:
            raise RuntimeError("Not signed in")
        if time.time() > self.token.get("expires_at", 0) - 60:
            self._refresh()
        for attempt in (0, 1):
            headers = {"Authorization": "Bearer " + self.token["access_token"], "Accept": "application/json"}
            r = self._http().request(method, API_BASE + path, headers=headers, timeout=15, **kw)
            if r.status_code == 401 and attempt == 0:
                self._refresh()
                continue
            return r
        return r

    def status(self):
        tok = self.token or {}
        return {"signed_in": bool(tok.get("access_token")), "configured": self.configured,
                "username": tok.get("username", ""), "login_url": "http://localhost:%d/login" % self.port,
                "error": "" if self.configured else
                "The bridge has no Kick app yet: start it with --client-id and --client-secret (see the README)."}

    def broadcaster_id(self, slug):
        if slug in self.broadcasters:
            return self.broadcasters[slug]
        r = self._api("GET", "/public/v1/channels?" + urlencode({"slug": slug}))
        if r.status_code != 200:
            raise RuntimeError("Could not find channel %s (HTTP %d)" % (slug, r.status_code))
        data = r.json().get("data") or []
        if not data:
            raise RuntimeError("Channel %s not found" % slug)
        bid = int(data[0]["broadcaster_user_id"])
        self.broadcasters[slug] = bid
        return bid

    def send_chat(self, slug, uid, text, reply_to=""):
        text = text.strip()
        if not text:
            raise RuntimeError("Empty message")
        if len(text.encode("utf-8")) > 2048:
            raise RuntimeError("Message too long")
        bid = uid if uid > 0 else self.broadcaster_id(slug)
        body = {"broadcaster_user_id": bid, "content": text[:500], "type": "user"}
        if reply_to:
            body["reply_to_message_id"] = reply_to
        r = self._api("POST", "/public/v1/chat", json=body)
        try:
            body = r.json()
        except ValueError:
            body = {}
        if r.status_code == 200 and (body.get("data") or {}).get("is_sent", True):
            return
        msg = body.get("message") or ("HTTP %d" % r.status_code)
        if r.status_code == 403:
            msg = "Kick did not allow it (%s). Missing the chat:write scope, followers-only or banned?" % msg
        raise RuntimeError("Not sent: %s" % msg)


ACCOUNT = None

PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>KickVita bridge</title>
<style>body{font-family:system-ui,sans-serif;background:#0b0e0f;color:#eee;max-width:620px;margin:60px auto;padding:0 20px}
h1{color:#53fc18;font-size:26px}a{color:#53fc18}code{background:#1a1f21;padding:2px 6px;border-radius:4px}</style></head>
<body><h1>KickVita bridge</h1>%s</body></html>"""


class Handler(BaseHTTPRequestHandler):
    server_version = "KickVitaBridge/" + VERSION
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        if self.server.verbose:
            sys.stderr.write("%s  %s\n" % (self.address_string(), fmt % args))

    def send(self, code, body, ctype="text/plain; charset=utf-8"):
        if isinstance(body, str):
            body = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)


    def from_this_computer(self):
        return self.client_address[0] in ("127.0.0.1", "::1", "::ffff:127.0.0.1")

    def page(self, code, body_html):
        self.send(code, PAGE % body_html, "text/html; charset=utf-8")

    def json_out(self, code, obj):
        self.send(code, json.dumps(obj), "application/json")

    def account_routes(self, path, q):
        """sign-in pages (this computer's browser) and the Vita's account calls; True when handled"""
        if path in ("/login", "/callback", "/logout"):
            if not self.from_this_computer():
                self.page(403, "<p>Open this page in a browser <b>on the computer running the bridge</b> "
                               "(<code>http://localhost:%d%s</code>).</p>" % (ACCOUNT.port, path))
                return True
            if path == "/logout":
                ACCOUNT.logout()
                self.page(200, "<p>Signed out. The Vita can no longer send chat until you sign in again.</p>")
                return True
            if not ACCOUNT.configured:
                self.page(200, "<p>The bridge needs a Kick developer app first:</p><ol>"
                               "<li>On kick.com: Settings &rarr; Developer &rarr; Create app.</li>"
                               "<li>Redirect URL: <code>%s</code></li>"
                               "<li>Scopes: <b>Read user information</b> and <b>Write to Chat</b>.</li>"
                               "<li>Restart the bridge with <code>--client-id ... --client-secret ...</code></li></ol>"
                               % html.escape(ACCOUNT.redirect_uri))
                return True
            if path == "/login":
                self.send_response(302)
                self.send_header("Location", ACCOUNT.login_url())
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
                return True
            # /callback
            if q.get("error"):
                self.page(400, "<p>Kick did not sign you in: %s</p>" % html.escape(q.get("error", [""])[0]))
                return True
            try:
                ACCOUNT.finish_login((q.get("code") or [""])[0], (q.get("state") or [""])[0])
            except Exception as e:
                self.page(400, "<p>%s</p><p><a href='/login'>Try again</a></p>" % html.escape(str(e)))
                return True
            name = html.escape((ACCOUNT.token or {}).get("username", "") or "your account")
            self.page(200, "<p>Signed in as <b>%s</b>. You can close this page and chat from the Vita "
                           "(press L while watching).</p>" % name)
            print("Signed in to Kick as %s" % name)
            return True
        if path == "/auth/status":
            self.json_out(200, ACCOUNT.status())
            return True
        if path == "/chat/send":
            # only the console sends this: browsers cannot add the X-KickVita header to a page or link request,
            # so a web page cannot make the bridge post as you
            if self.headers.get("X-KickVita") != "1" or self.headers.get("Origin"):
                self.json_out(403, {"ok": False, "error": "refused"})
                return True
            try:
                uid = int((q.get("uid") or ["0"])[0] or 0)
            except ValueError:
                uid = 0
            try:
                reply_to = (q.get("r") or [""])[0]
                if reply_to and not all(c.isalnum() or c == "-" for c in reply_to):
                    raise RuntimeError("bad reply id")
                ACCOUNT.send_chat((q.get("slug") or [""])[0].lower(), uid, (q.get("m") or [""])[0], reply_to)
            except Exception as e:
                self.json_out(200, {"ok": False, "error": str(e)})
                return True
            self.json_out(200, {"ok": True})
            return True
        return False

    def do_GET(self):
        _stats["requests"] += 1
        u = urlsplit(self.path)
        if self.account_routes(u.path, parse_qs(u.query)):
            return
        if self.path == "/ping":
            return self.send(200, "kickvita-bridge %s fetch\n" % VERSION)
        if self.path.startswith("/fetch?"):
            q = parse_qs(urlsplit(self.path).query)
            url = (q.get("u") or [""])[0]
            ok = check_url(url)
            if not ok:
                return self.send(403, "only Kick addresses are fetched\n")
            try:
                code, ctype, body = fetch(None, ok)
            except Exception as e:
                _stats["errors"] += 1
                return self.send(502, "bridge could not reach Kick: %s\n" % e)
            if code != 200:
                sys.stderr.write("Kick answered HTTP %d for %s\n" % (code, url[:120]))
            return self.send(code, body, ctype)
        if self.path == "/" or self.path == "/status":
            return self.send(200, "KickVita bridge %s is running.\nrequests %d, sent to Kick %d, errors %d\n"
                             % (VERSION, _stats["requests"], _stats["upstream"], _stats["errors"]))
        if not self.path.startswith("/kick/"):
            return self.send(404, "not found\n")
        target = self.path[len("/kick"):]
        if not target.startswith(ALLOWED_PREFIXES) or ".." in target:
            return self.send(403, "only kick.com API paths are forwarded\n")
        try:
            code, ctype, body = fetch(target)
        except Exception as e:  # network trouble on the PC side
            _stats["errors"] += 1
            return self.send(502, "bridge could not reach Kick: %s\n" % e)
        if code != 200:
            sys.stderr.write("Kick answered HTTP %d for %s\n" % (code, target))
        self.send(code, body, ctype)

    def do_HEAD(self):
        self.send(405, "")


def lan_addresses():
    addrs = set()
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("192.0.2.1", 80))        # no packet is sent; this only picks the outgoing interface
        addrs.add(s.getsockname()[0])
        s.close()
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            addrs.add(info[4][0])
    except OSError:
        pass
    return sorted(a for a in addrs if not a.startswith("127."))


def self_test():
    print("Checking that Kick answers through this computer...", end=" ", flush=True)
    try:
        code, _, body = fetch("/api/v2/channels/xqc")
        if code == 200 and body.lstrip().startswith(b"{"):
            print("OK")
            return True
        print("Kick answered HTTP %d." % code)
    except Exception as e:
        print("failed: %s" % e)
    print("  The bridge still runs, but Kick may be refusing this network too. Try updating curl_cffi\n"
          "  (pip install -U curl_cffi) or another impersonation target, e.g. KICKVITA_IMPERSONATE=chrome131.")
    return False


def main():
    ap = argparse.ArgumentParser(description="KickVita bridge: lets a PS Vita reach Kick's API.")
    ap.add_argument("--port", type=int, default=8787)
    ap.add_argument("--host", default="0.0.0.0", help="address to listen on (default: all)")
    ap.add_argument("--no-check", action="store_true", help="skip the start-up test request to Kick")
    ap.add_argument("-v", "--verbose", action="store_true", help="log every request")
    ap.add_argument("--client-id", help="your Kick developer app's client id (for signing in to chat; saved)")
    ap.add_argument("--client-secret", help="your Kick developer app's client secret (saved)")
    args = ap.parse_args()

    if cffi_requests is None:
        print("curl_cffi is missing. Install it with:\n\n    pip install curl_cffi\n")
        sys.exit(1)

    global ACCOUNT
    ACCOUNT = Account(args.port)
    if args.client_id and args.client_secret:
        ACCOUNT.configure(args.client_id, args.client_secret)
    elif args.client_id or args.client_secret:
        print("Give both --client-id and --client-secret.")
        sys.exit(1)

    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    srv.verbose = args.verbose
    srv.daemon_threads = True
    print("KickVita bridge %s" % VERSION)
    if not args.no_check:
        self_test()
    addrs = lan_addresses()
    print("\nOn the Vita: KickVita > Settings (START) > Bridge address, and enter:")
    for a in addrs or ["<this computer's IP address>"]:
        print("    %s:%d" % (a, args.port))
    st = ACCOUNT.status()
    if st["signed_in"]:
        print("\nChat: signed in to Kick as %s." % (st["username"] or "(unknown)"))
    elif ACCOUNT.configured:
        print("\nChat: to send messages from the Vita, open http://localhost:%d/login in a browser here." % args.port)
    else:
        print("\nChat (optional): see the README to set up signing in.")
    print("\nLeave this window open while you watch. Ctrl+C stops it.")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")


if __name__ == "__main__":
    main()

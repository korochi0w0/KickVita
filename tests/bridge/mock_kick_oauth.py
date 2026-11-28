import http.server, json, base64, hashlib, sys
from urllib.parse import urlsplit, parse_qs
state = {"challenge": None, "tokens": {}, "chat": [], "expire_first": True, "refreshes": 0}
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def out(self, code, obj):
        b = json.dumps(obj).encode(); self.send_response(code); self.send_header("Content-Type","application/json"); self.send_header("Content-Length",str(len(b))); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        u = urlsplit(self.path); q = parse_qs(u.query)
        if u.path == "/oauth/authorize":     # remember the challenge, "user approves", send code back
            state["challenge"] = q["code_challenge"][0]
            assert q["code_challenge_method"][0] == "S256" and q["response_type"][0] == "code"
            assert q["scope"][0] == "user:read chat:write", q["scope"]
            assert q["redirect_uri"][0].startswith("http://localhost:"), q["redirect_uri"]
            return self.out(200, {"code": "CODE123", "state": q["state"][0], "redirect_uri": q["redirect_uri"][0]})
        auth = self.headers.get("Authorization", "")
        if u.path == "/public/v1/users":
            if auth not in ("Bearer AT2", "Bearer AT1"): return self.out(401, {"message": "Unauthorized"})
            return self.out(200, {"data": [{"name": "VitaFan", "user_id": 4242, "email": "", "profile_picture": ""}], "message": "OK"})
        if u.path == "/public/v1/channels":
            if not auth.startswith("Bearer"): return self.out(401, {})
            return self.out(200, {"data": [{"broadcaster_user_id": 676, "slug": q["slug"][0]}]})
        self.out(404, {"message": "nope"})
    def do_POST(self):
        u = urlsplit(self.path); n = int(self.headers.get("Content-Length", 0)); body = self.rfile.read(n).decode()
        if u.path == "/oauth/token":
            f = {k: v[0] for k, v in parse_qs(body).items()}
            if f.get("client_id") != "CID" or f.get("client_secret") != "SECRET": return self.out(401, {"error": "bad client"})
            if f["grant_type"] == "authorization_code":
                v = f["code_verifier"]
                ch = base64.urlsafe_b64encode(hashlib.sha256(v.encode()).digest()).rstrip(b"=").decode()
                if ch != state["challenge"] or f["code"] != "CODE123": return self.out(400, {"error": "PKCE mismatch"})
                return self.out(200, {"access_token": "AT1", "refresh_token": "RT1", "expires_in": 3600, "token_type": "Bearer", "scope": "user:read chat:write"})
            if f["grant_type"] == "refresh_token":
                if f["refresh_token"] != "RT1": return self.out(400, {"error": "bad refresh"})
                state["refreshes"] += 1
                return self.out(200, {"access_token": "AT2", "refresh_token": "RT2", "expires_in": 3600})
        if u.path == "/public/v1/chat":
            auth = self.headers.get("Authorization", "")
            if auth == "Bearer AT1" and state["expire_first"]:      # the first token "expired"
                return self.out(401, {"message": "token expired"})
            if auth != "Bearer AT2": return self.out(401, {})
            j = json.loads(body); state["chat"].append(j)
            return self.out(200, {"data": {"is_sent": True, "message_id": "m-1"}, "message": "OK"})
        if u.path == "/_state":
            return self.out(200, state)
        self.out(404, {})
    def do_PUT(self): pass
http.server.ThreadingHTTPServer(("127.0.0.1", 9998), H).serve_forever()

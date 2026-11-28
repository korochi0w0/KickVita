#!/bin/bash
# Tests the bridge's sign-in (OAuth 2.1 + PKCE) and chat sending against a mock of Kick's servers.
# Needs curl_cffi. Run from this folder: bash run_oauth_test.sh
cd "$(dirname "$0")"
rm -f cfg.json tok.json
export NO_PROXY=127.0.0.1,localhost no_proxy=127.0.0.1,localhost
python3 mock_kick_oauth.py & MP=$!
KICKVITA_ID_BASE=http://127.0.0.1:9998 KICKVITA_API_BASE=http://127.0.0.1:9998 KICKVITA_CONFIG="$PWD/cfg.json" KICKVITA_TOKEN="$PWD/tok.json" \
  python3 ../../bridge/kick_bridge.py --port 8789 --no-check --client-id CID --client-secret SECRET > bridge.log 2>&1 & BP=$!
sleep 3
python3 - <<'PY'
import json, urllib.request, urllib.error, stat, os
B="http://127.0.0.1:8789"
class NoRedir(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a, **k): return None
op = urllib.request.build_opener(NoRedir)
def get(path, headers=None, opener=None):
    req = urllib.request.Request(B+path, headers=headers or {})
    try:
        r = (opener or urllib.request.build_opener()).open(req, timeout=10); return r.status, r.headers, r.read().decode()
    except urllib.error.HTTPError as e: return e.code, e.headers, e.read().decode()
ok = True
def check(name, cond):
    global ok; ok &= bool(cond); print(("PASS " if cond else "FAIL ") + name)
s, h, b = get("/auth/status"); st = json.loads(b)
check("status before sign-in: configured, not signed in", st["configured"] and not st["signed_in"])
s, h, b = get("/chat/send?slug=xqc&uid=0&m=hi", {"X-KickVita": "1"})
check("send before sign-in is refused politely", json.loads(b)["ok"] is False and "Not signed in" in json.loads(b)["error"])
s, h, b = get("/login", opener=op); loc = h.get("Location", "")
check("/login redirects to Kick's authorize page", s == 302 and "/oauth/authorize?" in loc and "code_challenge=" in loc)
# the "browser" follows it: the mock approves and returns the code + state
auth = json.loads(urllib.request.urlopen(loc, timeout=10).read())
s, h, b = get("/callback?code=%s&state=%s" % (auth["code"], auth["state"]))
check("callback exchanges the code (PKCE verified by the mock)", s == 200 and "VitaFan" in b)
s, h, b = get("/callback?code=CODE123&state=%s" % auth["state"])
check("the same state cannot be used twice", s == 400)
st = json.loads(get("/auth/status")[2])
check("status: signed in as VitaFan", st["signed_in"] and st["username"] == "VitaFan")
mode = stat.S_IMODE(os.stat("tok.json").st_mode)
check("token file readable only by its owner (%o)" % mode, mode == 0o600)
check("config file private too", stat.S_IMODE(os.stat("cfg.json").st_mode) == 0o600)
s, h, b = get("/chat/send?slug=xqc&uid=0&m=hello%20from%20a%20Vita%20%5Bemote%3A37226%3AKEKW%5D")
check("send without the console's header is refused (browser CSRF)", s == 403)
s, h, b = get("/chat/send?slug=xqc&uid=0&m=x", {"X-KickVita": "1", "Origin": "https://evil.example"})
check("send from a web page (Origin) is refused", s == 403)
s, h, b = get("/chat/send?slug=xqc&uid=0&m=hello%20from%20a%20Vita%20%5Bemote%3A37226%3AKEKW%5D", {"X-KickVita": "1"})
check("send works (expired token refreshed on the way)", json.loads(b) == {"ok": True})
s, h, b = get("/chat/send?slug=xqc&uid=999&m=second", {"X-KickVita": "1"})
check("second send with a known broadcaster id", json.loads(b) == {"ok": True})
s, h, b = get("/chat/send?slug=xqc&uid=999&m=agreed&r=bcad89bf-35b7", {"X-KickVita": "1"})
check("reply is sent with reply_to_message_id", json.loads(b) == {"ok": True})
s, h, b = get("/chat/send?slug=xqc&uid=999&m=x&r=bad%22id", {"X-KickVita": "1"})
check("a strange reply id is refused", json.loads(b)["ok"] is False)
s, h, b = get("/chat/send?slug=xqc&uid=0&m=%20%20", {"X-KickVita": "1"})
check("empty message refused", json.loads(b)["ok"] is False)
req = urllib.request.Request("http://127.0.0.1:9998/_state", data=b"", method="POST")
mst = json.loads(urllib.request.urlopen(req).read())
check("Kick received the messages as type=user to the right broadcaster", mst["chat"] == [
    {"broadcaster_user_id": 676, "content": "hello from a Vita [emote:37226:KEKW]", "type": "user"},
    {"broadcaster_user_id": 999, "content": "second", "type": "user"},
    {"broadcaster_user_id": 999, "content": "agreed", "type": "user", "reply_to_message_id": "bcad89bf-35b7"}])
check("exactly one token refresh", mst["refreshes"] == 1)
tok = json.load(open("tok.json"))
check("refreshed token saved", tok["access_token"] == "AT2" and tok["refresh_token"] == "RT2")
s, h, b = get("/logout"); st = json.loads(get("/auth/status")[2])
check("logout forgets the token", not st["signed_in"] and not os.path.exists("tok.json"))
print("ALL OK" if ok else "SOME FAILED")
PY
# from another address (not this computer): login pages refused
LAN=$(hostname -I | awk '{print $1}'); echo "LAN $LAN"; [ -n "$LAN" ] && curl -s -o /dev/null -w "login from LAN address -> %{http_code}\n" --noproxy '*' http://$LAN:8789/login
kill $BP $MP; tail -3 bridge.log

rm -f cfg.json tok.json bridge.log

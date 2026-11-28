import urllib.request, urllib.parse, re, time, json, html
V = "http://127.0.0.1:8787"
def post(path, data):
    r = urllib.request.urlopen(urllib.request.Request(V + path, data=urllib.parse.urlencode(data).encode()), timeout=20); return r.read().decode()
ok = True
def check(n, c):
    global ok; ok &= bool(c); print(("PASS " if c else "FAIL ") + n)
while True:
    try: pin = open("pin.txt").read().strip(); break
    except OSError: time.sleep(0.1)
b = urllib.request.urlopen(V + "/", timeout=10).read().decode()
check("phone sees the PIN page", "Type the PIN" in b)
b = post("/start", {"pin": "0000" if pin != "0000" else "1111"})
check("wrong PIN refused", "Wrong PIN" in b)
b = post("/start", {"pin": pin})
check("right PIN: asks for the Kick app", "Client ID" in b and "localhost:8787/callback" in b)
b = post("/save", {"pin": pin, "id": "CID", "secret": ""})
check("secret required the first time", "Enter both" in b)
b = post("/save", {"pin": pin, "id": " CID ", "secret": "SECRET"})
m = re.search(r"href='([^']+oauth/authorize[^']+)'", b)
check("sign-in link offered", m is not None)
auth_url = html.unescape(m.group(1))
check("link has PKCE S256 + scopes", "code_challenge_method=S256" in auth_url and "chat%3Awrite" in auth_url)
a = json.loads(urllib.request.urlopen(auth_url, timeout=10).read())       # Kick "approves"
landed = "http://localhost:8787/callback?code=%s&state=%s" % (a["code"], a["state"])
b = post("/finish", {"pin": pin, "landed": "  " + landed + "\n"})
check("finish: signed in", "Signed in as VitaFan" in b)
open("go.txt", "w").write("1")
print("PHONE OK" if ok else "PHONE FAILED")

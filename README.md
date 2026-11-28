# KickVita

An unofficial [Kick](https://kick.com) client for the PlayStation Vita and PS TV. Watch live streams with the
Vita's hardware video decoder, browse categories and live channels with preview pictures, follow channels,
search, and read chat beside the picture. Two layouts:

- **TV**: looks like kick.com on a computer. Top bar (Home / Browse / Following / search box), a sidebar with
  your followed channels, rows of stream cards and category tiles, and a theater-style player with the chat in a
  column and the channel info under the video. Made for a PS TV on a big screen (chosen automatically there).
- **Handheld**: made for the Vita screen. Big cards and category art you can tap, swipe to scroll, a full-screen
  player with chat floating on the side and tappable controls.

Switch any time in **Settings → Layout**.

## What's new in 1.4

- **Sign in on the Vita itself, no computer needed.** Settings → Kick account → *Sign in on this Vita*. The Vita
  shows a QR code and a PIN; your phone does Kick's login once, and the Vita keeps the sign-in and sends chat
  straight to Kick's official API. The PC bridge is now optional for chat.

## What's new in 1.3

- **Channel pages with past broadcasts (VODs) and clips.** Press SELECT on any channel (or ✕ on an offline one).
  Recordings play with pause (✕) and seeking (←/→ 30 seconds, ↑/↓ 5 minutes, or tap the bar).
- **Go-live alerts**: while the app is open, you get a notice when a channel you follow goes live, even while
  you're watching something else.
- **Chat replies**: pick a message with ↑/↓ (or tap it), then press L to answer it.
- **Update the bridge too** (replies need it).

## What's new in 1.2

- **Emotes in chat**: Kick emotes show as pictures inline (animated ones show their first frame).
- **Chat from the Vita once you're signed in**: press L while watching (or tap the message box). You sign in
  once on your computer with Kick's own login page, through the bridge. See *Signing in to chat* below.
- A new fan-made icon, LiveArea and in-app logo (original art, not Kick's logo).

## What's new in 1.1

- **Fixed "Server answered HTTP 400" on every stream.** Kick's stream links carry a signed token and are about
  1,000 characters long; 1.0 cut them at 768 (and the player at 512), which broke the token.
- TV and handheld layouts, categories (Browse), preview pictures, avatars and category art.
- Quality: **Auto** now plays 720p60, the best the Vita's decoder shows smoothly, and drops to 480p / 360p by
  itself when the Wi-Fi can't keep up. The quality menu lists the sizes the channel really offers.
- A stream that stops (expired link, Wi-Fi hiccup) reconnects by itself with a fresh link.
- Touch screen support, a "Hide 18+ streams" option, and smaller fixes (pending requests no longer overwrite each
  other, a channel tap no longer waits behind a long Following refresh).
- **Update the bridge too**: 1.1 needs the new `kick_bridge.py` (it also carries the pictures). The Vita tells you
  if the old one is running.

> KickVita is a fan-made homebrew app. It is not made, endorsed or supported by Kick.

## What you need

- A PS Vita or PS TV running **HENkaku / Ensō** (any homebrew-enabled firmware) with **VitaShell**.
- Wi-Fi.
- Usually also **the bridge**: a small script on a PC, Mac, Raspberry Pi or Android phone (Termux) on the same
  Wi-Fi. See below for why.

## Install

1. Copy `KickVita.vpk` to the Vita (USB or FTP in VitaShell).
2. In VitaShell, select the file and press X to install.
3. Open **KickVita** from the home screen.

## Why the bridge exists

Kick's website and API sit behind Cloudflare, which turns away apps whose secure-connection (TLS) handshake
doesn't look like a real web browser's. The Vita's doesn't, so Kick usually answers the console with
"403 Forbidden".

KickVita always tries Kick directly first. If Kick refuses, it sends the same request to the bridge on your
network. The bridge repeats it with Chrome's exact TLS fingerprint and passes Kick's answer back.

**Only small requests go through the bridge**: channel info, lists, search, chat, and the preview pictures. **The video
itself always comes straight from Kick's video servers** (Amazon IVS) to the Vita, so the bridge uses almost
no bandwidth or CPU.

### Run the bridge

Needs Python 3.8+.

```sh
pip install curl_cffi
python bridge/kick_bridge.py
```

It checks that Kick answers, then prints the address to enter on the Vita, for example:

```
On the Vita: KickVita > Settings (START) > Bridge address, and enter:
    192.168.1.20:8787
```

On the Vita: press **START** → **Bridge address** → type it in → **Test connection**.

Options: `--port 8787`, `-v` (log every request), `--no-check`. If Kick starts refusing the bridge too, update
curl_cffi (`pip install -U curl_cffi`) or try another browser profile, e.g.
`KICKVITA_IMPERSONATE=chrome131 python bridge/kick_bridge.py`.

The bridge only forwards kick.com API paths (`/api/...` and `/stream/...`), so it is not an open proxy. Run it on
your home network only.

## Signing in to chat

### On the Vita (recommended, no computer)

1. On the Vita: START → **Kick account (chat)** → **Sign in on this Vita (with your phone)**.
2. On your phone (same Wi-Fi), scan the QR code shown on the Vita and type the **PIN** shown under it.
3. The first time, the page asks for a free **Kick developer app**. On kick.com (the phone's browser is fine):
   Settings → Developer → Create app, with redirect URL `http://localhost:8787/callback` and the scopes
   **Read user information** and **Write to Chat**. Paste its Client ID and Client Secret into the page.
4. Tap **Sign in on kick.com**, sign in and approve. The phone then lands on a `http://localhost:8787/callback?...`
   page that shows an error. That's expected. Copy that page's address, go back to the KickVita page and paste
   it into the box.
5. The Vita says *Signed in as …*. Press ✕. While watching, press L to chat.

The Vita stores the sign-in and the app's secret in `ux0:data/KickVita/account.json` and renews the sign-in
itself. Anyone with your memory card could use it, so sign out (same screen) before lending it. The sign-in page
only runs while that screen is open, and it's locked with the PIN.

### Through the PC bridge (alternative)

If you already run the bridge on a computer, you can sign in there instead:

1. **Make a free Kick developer app.** On kick.com, go to Settings → Developer → Create app. Use any name, and set:
   - Redirect URL: `http://localhost:8787/callback`
   - Scopes: **Read user information** (`user:read`) and **Write to Chat** (`chat:write`)

   Kick shows you a **Client ID** and a **Client Secret**.
2. **Start the bridge with them** (they're saved, so you only do this once):
   ```sh
   python kick_bridge.py --client-id YOUR_CLIENT_ID --client-secret YOUR_CLIENT_SECRET
   ```
3. **Sign in.** On the same computer, open **http://localhost:8787/login** in a browser. You land on Kick's own
   login page; sign in and approve. The page then says "Signed in as …".
4. On the Vita: Settings → **Kick account (chat)** shows *Signed in as …*. While watching, press **L** (or tap the
   message box under the chat) to type a message.

How it stays safe:
- Your password is only typed on Kick's page, never on the Vita or in the bridge.
- The bridge keeps the sign-in token in `kick_bridge_token.json` next to the script (readable only by your user)
  and refreshes it automatically. Delete that file, or open `http://localhost:8787/logout`, to sign out.
- The login pages only work from the computer running the bridge. Only the KickVita app can send messages
  through it, not web pages. Anyone else on your home Wi-Fi running KickVita with your bridge address could also
  chat as you, so only run the bridge on a network you trust.
- Kick's normal chat rules apply: followers-only, subscriber-only or slow mode can stop a message, and the Vita
  shows Kick's reason.

## Controls

**Lists (both layouts)**

| Button | Action |
|---|---|
| D-pad / left stick | Move |
| ✕ | Open (watch / open a category) |
| ○ | Back |
| L / R | Switch tabs (TV: Home · Browse · Following · Search, handheld: Following · Live · Browse · Search) |
| △ | Follow / unfollow |
| □ | Refresh |
| SELECT | The channel's page (past broadcasts, clips). On Home with nothing focused: follow a channel by name |
| START | Settings |
| Touch (handheld) | Tap to open, swipe to scroll, tap tabs and the gear |

In the TV layout, press ← on the left column to go to the followed-channels sidebar, and ↑ on the top row to go
to the top bar and search box.

**Watching**

| Button | TV layout | Handheld layout |
|---|---|---|
| ○ | Back | Back |
| △ | Quality menu | Quality menu |
| □ | Theater ↔ full screen | Chat on / off |
| R | Chat on / off | |
| L | Write a chat message, or reply to the picked one (signed in) | Same |
| ↑ / ↓ | Pick a chat message to reply to | Same (or tap a message) |
| START | Follow / unfollow | Follow / unfollow |
| SELECT | Stream stats | Stream stats |
| Touch | | Tap to show the controls, then tap them. Tap the message box to chat |

On Japanese consoles ✕ and ○ are swapped, following the system setting.

**Past broadcasts and clips** have their own controls: ✕ pause / play, ← / → 30 seconds, ↑ / ↓ 5 minutes, or tap
the seek bar.

**Following** refreshes itself every 2 minutes and tells you when a followed channel goes live, live channels first. The list is saved in
`ux0:data/KickVita/following.txt` (one name per line, so you can also edit it on a PC).

## Video quality

The Vita's hardware decoder shows every frame of 720p at 60 fps, but only 30 of 60 frames at 1080p60. So
**Auto** plays up to **720p60** and steps down (480p, 360p) when the Wi-Fi is too slow. You can also pick a size in
the quality menu (△). It lists what the channel offers, usually 1080p60, 720p60, 480p, 360p and 160p.

## Settings

- **Layout**: *Auto* (TV on a PS TV, handheld on a Vita), *TV (desktop style)* or *Handheld (PS Vita)*.
- **Kick account (chat)**: whether you're signed in through the bridge; ✕ checks again.
- **Connection**: *Auto* (direct, then the bridge; recommended), *Direct only*, or *Bridge only*.
- **Bridge address**: `IP:port` of the computer running the bridge.
- **Test connection**: checks Kick directly and through the bridge.
- **Default quality**: Auto (up to 720p60) or a fixed size.
- **Chat while watching**: on or off by default.
- **Hide 18+ streams**: hides streams Kick marks as mature.

## Known limits

- Sending chat needs a sign-in (on the Vita or through the bridge, see above). There's no emote picker yet. To use an emote, type its
  code the way Kick's chat does.
- Animated emotes show their first frame. Non-Latin text (Thai, Arabic, emoji) may show as boxes because the
  Vita's system font lacks those characters.
- **Following is kept on the Vita.** Kick's official API has no way to follow a channel or read your follows, so
  KickVita can't sync them with your Kick account. Add your channels once, with △ or in `following.txt`.
- No subscribing, gifting or Kicks. Those are payments, so use Kick's own app or site.
- Go-live alerts only work while KickVita is open (homebrew can't send system notifications).
- Recordings play from the start of the nearest segment, so a jump can land a few seconds early. Chat replay for
  past broadcasts isn't supported. If Kick ever serves a recording in a format the player can't read, the player
  says so.
- Preview pictures refresh every couple of minutes, not live.
- Subscriber-only or age-restricted streams that need a login won't play.
- Stream certificates aren't verified (the player's TLS code doesn't check them). No password or account
  information is ever sent.
- The log is at `ux0:data/KickVita/log.txt`. It's useful if something doesn't play.

## Building from source

Needs [VitaSDK](https://vitasdk.org) with `libvita2d`, `libwebp`, `freetype`, `libpng`, `libjpeg-turbo` and `zlib`
(`vdpm libvita2d libwebp freetype libpng libjpeg-turbo zlib`).

```sh
export VITASDK=/usr/local/vitasdk
export PATH=$VITASDK/bin:$PATH
mkdir build && cd build
cmake .. && make
# -> KickVita.vpk
```

`tools/make_assets.py` (Pillow) redraws the LiveArea images. `tests/host_test.c` checks the Kick API code on a PC
against saved responses:

```sh
cd tests
cc -I../src -I../third_party/vitaiptv -I../third_party/cjson host_test.c ../src/kick.c ../third_party/cjson/cJSON.c -lpthread -o host_test && ./host_test
```

## Credits

- Video player, HLS, MPEG-TS demuxer, audio and TLS client:
  [Vita IPTV](https://github.com/emrhky/VitaIPTV) by emrhky (MIT), in `third_party/vitaiptv/` (changes: longer URL
  buffers for Kick's signed links, starting recorded HLS videos at a time, extra HTTP headers, log path).
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (Apache-2.0), [cJSON](https://github.com/DaveGamble/cJSON) (MIT),
  [libwebp](https://github.com/webmproject/libwebp) (BSD), [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo),
  [stb_image](https://github.com/nothings/stb) (public domain / MIT, GIF emotes),
  [QR Code generator](https://github.com/nayuki/QR-Code-generator) by Project Nayuki (MIT),
  minimp3 (CC0), [libvita2d](https://github.com/xerpi/libvita2d), VitaSDK.
- The fallback request approach follows [Streamlink](https://github.com/streamlink/streamlink)'s Kick plugin.

The KickVita icon and logo are original fan art made for this project.

MIT licensed. See `LICENSE`.

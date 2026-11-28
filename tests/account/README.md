# Sign-in on the Vita: host test

Runs the real `src/account.c` and `src/setup_server.c` on a PC against a mock of Kick's sign-in server and API
(`../bridge/mock_kick_oauth.py`), with `phone.py` playing the phone (PIN, Kick app, authorize, paste-back).
See the build line in this folder's history (`gcc ... -DKICK_ID_BASE='"http://127.0.0.1:9998"' ...`).

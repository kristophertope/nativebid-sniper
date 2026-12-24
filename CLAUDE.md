# NativeBid sniper

## Flashing the settings image

Flashing the settings image overwrites the device's saved state (snipes, Telegram offset, NativeBid cookie) with `snipes.json` from this Mac. Always pull the device's state first:

1. `firmware/tools/.venv/bin/python firmware/tools/pull_state.py /dev/cu.usbserial-XXXX` writes the board's state to `snipes.json` (the old file is kept as `snipes.json.bak`).
2. Make any edits.
3. Regenerate the settings image with `firmware/tools/make_settings.py` and flash it.

Stop the Mac bot (`firmware/host/sniper bot`) while the board is running; both use the same Telegram bot.

## Cloudflare and sign-in

Cloudflare challenges `/Account/*` on nativebid.com, so the board can't post the sign-in form. It signs in with cookies copied from a browser instead: `.AspNet.ApplicationCookie` and `userId`. They come from DevTools → Application → Cookies on www.nativebid.com. Never use `cf_clearance`.

The cookie lives in the saved state as `"cookie": ".AspNet.ApplicationCookie=...; userId=..."`. To replace it, pull the state, edit that field in `snipes.json` and delete `cookie_expires`, then flash the settings image. The daily Telegram check-in shows the expiry date; if it moves forward, NativeBid is renewing the cookie.

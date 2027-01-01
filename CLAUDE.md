# NativeBid sniper

## Flashing the settings image

Flashing the settings image overwrites the device's saved state (snipes, Telegram offset, NativeBid cookie) with `snipes.json` from this Mac. Always pull the device's state first:

1. `firmware/tools/.venv/bin/python firmware/tools/pull_state.py /dev/cu.usbserial-XXXX` writes the board's state to `snipes.json` (the old file is kept as `snipes.json.bak`).
2. Make any edits.
3. Regenerate the settings image with `firmware/tools/make_settings.py` and flash it.

Stop the Mac bot (`firmware/host/sniper bot`) while the board is running; both use the same Telegram bot.

## Wireless updates and logs

From a Mac on the same network as the board, using `OTA_PASS` from `.env`:

- `firmware/tools/.venv/bin/python firmware/tools/wireless.py log` prints the recent log. It survives restarts but not a power cut.
- `~/.platformio/penv/bin/pio run -d firmware`, then `firmware/tools/.venv/bin/python firmware/tools/wireless.py update` sends new firmware. The board refuses while a bid is within 5 minutes.
- `firmware/tools/.venv/bin/python firmware/tools/wireless.py record` saves the log and ping results to `firmware/logs/` about every 3 minutes, for as long as it runs and the computer is awake.

If `nativebid-sniper.local` isn't found, add the board's IP address to the end of the command. The settings image, including the cookie and `OTA_PASS` itself, still needs USB.

## Cloudflare and sign-in

Cloudflare challenges `/Account/*` on nativebid.com, so the board can't post the sign-in form. It signs in with cookies copied from a browser instead: `.AspNet.ApplicationCookie` and `userId`. They come from DevTools → Application → Cookies on www.nativebid.com. Never use `cf_clearance`.

The cookie lives in the saved state as `"cookie": ".AspNet.ApplicationCookie=...; userId=..."`. To replace it, pull the state, edit that field in `snipes.json` and delete `cookie_expires`, then flash the settings image. The daily Telegram check-in shows the expiry date. NativeBid does renew the cookie: on 2026-12-31 the date moved from Jan 6 to Jan 14, 2027, which fits a 14-day cookie renewed about halfway through. Replace it by hand only if the date stops moving or sign-in fails.

## How it's put together

- The board is a classic ESP32 DevKit (CH340C USB chip, no PSRAM). Memory is tight: each HTTPS connection takes about 45 KB.
- `firmware/lib/sniper` is the portable core: page scanning, NativeBid, Telegram and the bot.
- `firmware/src` is the board layer: WiFi, watchdog, log and wireless updates.
- `firmware/host` runs the same core on a Mac. `cd firmware/host && make sim && ./sim` runs the simulator checks; run them before every flash. The Makefile downloads ArduinoJson into `firmware/third_party`.
- Bidding starts 60 seconds before a lot ends. Telegram pauses about 15 seconds before that so the bid has the connection to itself.
- Only one program can read the bot's Telegram messages. A "Telegram conflict" line right after a timeout is usually the board's own earlier request still open, not a second bot.
- "Trying again: no response from www.nativebid.com" about every 5 minutes is normal: NativeBid closes the idle connection and the board reconnects.

## Setting up another computer

`.env` isn't in git. Copy it over; it holds `NB_USER`, `NB_PASS`, `TG_TOKEN`, `TG_CHAT_ID` and `OTA_PASS`. `snipes.json` isn't in git either, but the board has the current copy, so pull it from there. `make_settings.py` takes the WiFi name as an argument and the password from `WIFI_PASS` in the environment. The tools have only been used on a Mac.

If macOS can ping the board but `wireless.py` says "No route to host", check that the terminal app is allowed under Privacy & Security → Local Network.

## Restarts and WiFi dropouts

The board restarts itself when:

- the main loop is stuck for 60 seconds (watchdog)
- no site has answered for 2 minutes, whether or not WiFi looks connected. This one waits from 30 seconds before bidding starts until bidding is over.
- WiFi has been down for 10 minutes, which only matters when the 2-minute restart is waiting

Snipes survive a restart, and Telegram says why it happened.

WiFi power saving must stay on, which is the default. Turning it off (`WiFi.setSleep(false)`, in 772395b) came with 6 dropouts in about 6 hours on 2026-12-28. With it back on there were about 9 bad spells in 3.4 days, and the no-answer restart, then set to 10 minutes, fired twice and recovered both times. The cause of the remaining dropouts isn't known; signal was good throughout. The next thing to test is turning off the wireless updates and log server.

## Changing the firmware

Get a baseline over hours, change one thing, then compare the same numbers from the log. Don't call something fixed without that data, and don't flash when a snipe is about to end.

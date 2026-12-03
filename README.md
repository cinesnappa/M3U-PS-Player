# IPTV Player for PS4 (homebrew)

Plays M3U / M3U8 IPTV playlists on a jailbroken PS4 (GoldHEN). Playlists can come from a
link sent from your phone (QR code), a USB drive, or the on-screen keyboard.

## Install
1. Download [`release/IV0000-IPTV00001_00-IPTVPLAYER000000.pkg`](release/IV0000-IPTV00001_00-IPTVPLAYER000000.pkg) and copy it to a USB drive (exFAT or FAT32).
2. On the PS4, with GoldHEN running: Settings > GoldHEN > Package Installer, pick the pkg.
3. Start **IPTV Player** from the home screen.

## Screens
![Home](docs/01_home.png)
![Send from phone](docs/02_phone.png)
![Channels](docs/07_search.png)
![Xtream login](docs/03_xtream.png)
![My playlists](docs/04_playlists.png)

## Use
- **Log in with Xtream Codes**: enter your provider's server, username and password with the
  PS4 keyboard, or on your phone (scan the QR code and use the Xtream form on the page).
- **My playlists**: every link, file or login you open is saved here. Press ✕ to open one,
  □ to delete it (pasted playlists and saved passwords are removed too), △ to delete
  everything including favourites.
- **Send a link from my phone**: scan the QR code with your phone (same Wi-Fi), paste your
  link, tap *Send to PS4*. You can also paste the whole playlist text.
- **Open a playlist from USB**: put `.m3u` / `.m3u8` files on the top level of the drive or in
  a folder named `IPTV`.
- **Type a link**: uses the PS4 keyboard.
- The last playlist reloads automatically next time you open the app.

## Controls
| Where | Button | Action |
|---|---|---|
| Channel list | ✕ | Watch |
| | □ | Add / remove favourite |
| | △ | Search |
| | L1 / R1 | Page up / down |
| | ← → | Switch between groups and channels |
| | OPTIONS | Main menu |
| Watching | ▲ ▼ (or R1 / L1) | Previous / next channel |
| | ✕ | Show channel info (or retry if it failed) |
| | ○ | Back to the list |
| | R3 | Technical info (for troubleshooting) |
| | L3 | Switch colour fix A/B (if colours look wrong) |

Settings, saved playlists/logins and favourites are stored in `/data/ps4iptv/`.

## Good to know
- Video uses the PS4's own player (hardware decoding). HLS links (`.m3u8`) work best. If your
  provider's channels end in `.ts` and won't play, ask for the M3U8/HLS version of the playlist
  (many providers have an `output=m3u8` or `output=hls` option in the playlist link).
- Streams that need special headers (user agent, referrer) or DRM won't play.

## Build from source
Needs the OpenOrbis PS4 Toolchain (`OO_PS4_TOOLCHAIN` set) with clang/lld:
```
make            # builds eboot.bin, param.sfo and the .pkg
cd host && make && ./test   # desktop tests + screenshots of every screen
```
Third-party code: stb_truetype (public domain), Nayuki QR Code generator (MIT),
DejaVu fonts (free licence, see src/DEJAVU_LICENSE.txt).

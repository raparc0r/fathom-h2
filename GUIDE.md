# Using Fathom

Most of it should feel familiar. This guide covers the keys, then each feature that needs
a word of explanation. In Settings, **Menu** on any setting says in a line or two what it
does.

## The keys

| Key | Press | Hold |
|---|---|---|
| Wheel | move through a list | |
| Play | choose; on Now Playing, play or pause | |
| Back | go back | jump to Now Playing, and back |
| Menu | options for what's selected (shuffle an album or an artist, play next, add to a playlist, go to the album...) | quick settings: brightness, shuffle, repeat, EQ, stereo width, Bluetooth, Wi-Fi, sleep timer, stop after this track |
| Menu + wheel | | brightness: hold Menu and turn the wheel |
| Prev / Next | previous or next track | seek |
| Power | screen off or on | switch off (2 seconds) |

With the screen off, Play, Prev, Next and the volume keys still work. To keep presses in a
pocket or bag from doing anything, turn any of them off in Settings → Display → Keys with
screen off (Power and headphone buttons always work).

## Adding music

Plug the H2 into a computer and choose **Use as a USB drive** (or Settings → USB
connection → USB drive mode). The card appears on the computer: copy your music into its
`Music` folder, then eject it. Fathom picks up what changed by itself. Fathom reads FLAC,
MP3, ALAC, AAC, WAV, AIFF, WavPack, APE, TTA, Opus, Ogg Vorbis and DSD, and albums ripped
as one file with a CUE sheet.

One limit: a single AAC file (`.m4a`, `.m4b`) that runs for hours, an audiobook or a long
mix, can need more memory to open than the H2 has. Fathom lists it all the same, and says
"too long for the H2's memory" if it can't play it then; about two hours is where that
starts. Cut into shorter files, it plays. Other formats have no such limit.

A file Fathom can't read (a damaged one, or one it can't get past while it reads your
library) is left out, and Fathom says so when it's done. Settings → Library → **Files not
read** lists them, and **Play** on one says where it is on the card. A file left out is
tried again when it changes, so replacing it with a good copy brings it in.

You can also take the card out and put it back: Fathom stops, shows "No/bad card", and
starts again with your new music when the card is back. Over Wi-Fi, the network drive
(below) lets you copy music while the H2 plays.

## Search

Home → **Search**: turn the wheel to a letter and press Play to type it (Back takes one
away; Prev and Next move the cursor back into what you've typed, to put a letter right
without deleting the rest); the results change as you type, and Menu (or **Results** at the end of the wheel's letters)
takes you down to them. From then on the wheel moves through the list, the row with what you
typed included: Back takes you up to that row, where Play types again and Back once more
leaves Search. Artists, albums and songs come in one list, each with its icon, the
names closest to what you typed first: the name itself, then names that start with it,
then names that have it, then names with all your words somewhere. A word you've typed a
space after counts as a whole word, so "in the" finds *In the Night* and not *Infinite*.
Typing an artist's name gives the artist: open it for the albums and songs. If hardly
anything matches, looser matches follow: words that only begin the way you typed ("dav
mat"), and an artist's name with a title ("marley exodus"). Up to 40 results are shown:
type a little more to narrow them.

## Smart playlists

At the top of Playlists, Fathom keeps a few lists up to date by itself, from what you play:

- **Never played**: songs you haven't played or skipped yet, album by album.
- **On repeat**: what you've played most in the last 30 days (2 plays or more).
- **Not heard in a while**: songs you've played, but not in the last 3 months.
- **Forgotten favourites**: favourites you haven't played in the last 2 months.
- **Often skipped**: songs you skipped in their first 30 seconds twice or more.

A song counts as played once it has played past its first 30 seconds. Only lists with
songs in them show. Menu on one plays it, shuffles it, or adds it to one of your own
playlists as it is now.

## Lyrics

**Menu → Lyrics** on a song, or on Now Playing, shows the song's lyrics. Fathom looks
for them in this order: a file beside the song with the same name and `.lrc`, the lyrics
in the song's own tags, and lyrics it found online before.

Lyrics with times (an `.lrc` file's `[01:23.45]`) follow the song that's playing: the
line being sung is in the middle, in the theme's colour, with the lines before it above
and the ones to come below. Turn the wheel to read ahead or back; a few seconds after you
stop, it follows the song again. **Menu** switches between following the song and moving
only with the wheel (the line being sung stays marked), and says which. Lyrics without
times, and those of a song that isn't the one playing, are a page the wheel moves through.
**Play** still plays and pauses, and **Back** puts the lyrics away. The album's cover fills the screen behind the
words, out of focus and shaded so they stay easy to read.

When a song has none, **Play** on that screen looks them up on
[LRCLIB](https://lrclib.net), a free collection of lyrics that needs no account. This
needs Wi-Fi, and sends the song's artist, title, album and length. Lyrics with times are
taken first: when LRCLIB has only the words for your recording, Fathom looks through its
other recordings of the song for timed lyrics of the same length (give or take three
seconds), and keeps the words alone only if there are none. Words alone found this way
are looked at again: when you open their lyrics with Wi-Fi connected, Fathom asks LRCLIB
for timed ones (at most once a month a song), and if it now has them they replace the
words on the screen and on the card. What it finds is saved
in the card's `fathom/lyrics/` folder, never beside your music, so it's there the next
time without Wi-Fi. A track of an album ripped as one file with a CUE sheet only has
lyrics found this way: the file's tags and its `.lrc` are the whole album's.

## The H2 as your computer's sound card

Plug it in and choose **Use as a USB DAC** (or Settings → USB connection → USB DAC mode). The
computer then plays through the H2's headphone or line out, at the H2's volume. On a Mac,
the first time, allow the accessory to connect when macOS asks, then choose "Fathom Audio"
as the output. Play, Prev and Next on the H2 control the computer's player; Back ends it.

Settings → USB connection → On a computer chooses what happens when you plug in: ask
(the default), USB drive, USB DAC, or just charge.

## Covers, artists and themes

Settings → Interface holds the look: the theme, the Home screen's items, album covers in
the lists, how albums are browsed, artist names in Albums, and the language. **Cover flow**
shows lists of albums by their covers: **Everywhere** (Albums, an artist's, a genre's, a
year's) or only **Inside artists** (an artist's albums, with Albums itself staying a
list). The wheel goes from one album to the
next and a quick turn from one letter to the next (the alphabet runs along the bottom,
the album's letter lit); Play opens the album and Menu is its menu, as in the list. **Home screen items** lists everything
Home can show: Play shows or hides an item, and Menu picks it up to move: it says
**Moving**, with arrows up and down in place of its icon, the other items are dimmed, and the wheel takes it up or down
the list; Menu again (or Play, or Back) puts it down (Settings always stays). Menu on an item on Home itself hides it (**Hide
from Home**), and its last entry, **Edit home screen**, opens this page. Your own themes go in the card's `fathom/themes/` folder
([THEMES.md](THEMES.md) explains every option); restart the H2 to see a new one.
To make your own theme on the H2: Settings → Interface → Theme → **New basic theme**, or
**Menu** on a theme to change it (a built-in one opens as a copy). Choose dark or light and
an accent colour, then, if you like, each colour (Play, then turn the wheel through 134
named colours: greys, and each accent from pale to night), the shapes, the font and the
text size. The strip at the top
shows the theme as you make it, and says when some text and its background have bad contrast.
**Save** switches to it; a new text size shows once it's saved. Back without saving asks
you to press it twice.

**Missing covers.** On an album without a cover (in Albums, on one of its songs, or on
Now Playing), **Menu → Find cover** looks it up online, on MusicBrainz and then Apple,
and shows what it finds one at a time: turn the wheel for another, **Play** to use it.
Settings → Library → **Find missing covers** does it for every album without a cover, once,
and keeps only sure matches (the same artist and title, from a year that fits). When it's
done it says how many it found and how many it wasn't sure of; Find cover shows you those.
Found covers are saved in the card's `fathom/covers/` folder, never beside your music.
A cover of your own (a `cover.jpg` in the album's folder, or one in its files) comes first
(one inside a song is used up to 4 MB, and only the first in a file; an image in the
folder has no such limit), unless it's wrong: on an album with a cover, **Menu → Find another cover** looks one up the
same way, and the one you pick stays ahead of the album's own. **Menu → Remove cover**
takes a found one away: back to the album's own cover if it had one; if it had none, Find
missing covers then leaves that album alone. Your music files are never changed, so other
players still show their own covers. Finding covers needs Wi-Fi, and sends the album's
artist and title.

**Names in Japanese, Korean and Chinese.** Fathom's own fonts don't hold these
characters, so such names show as boxes until you get a language pack. Settings →
Interface → **Language packs** lists four: Japanese, Korean, Chinese (Simplified) and
Chinese (Traditional). **Play** on one downloads it over Wi-Fi, once (2.4 to 6.3 MB each),
and the names appear at once, with no restart; **Menu** on an installed pack removes it.
When your library has such names, Home shows **Get language packs**, and the page's first
row, **Needed by your library**, downloads what your songs need in one press (**Hide from
Home** takes the row off Home; the packs stay in Settings). Chinese and Japanese share
many characters, drawn a little differently: with packs for both, **Chinese characters as**
chooses whose shapes are used. Without Wi-Fi, download a pack's zip on a computer from
[Language packs](https://github.com/raparc0r/fathom-h2/releases/tag/packs-1), unzip it and
copy its `.bin` file into the card's `fathom/packs/` folder; Fathom uses it from its next
start. Packs stay through updates.

Translations go in `fathom/lang/`, one `English text = translation` per line.
`python3 tools/lang/strings.py` in the source lists every text, and
`--update YourFile.txt` adds the ones a new version brought.

## EQ

Fathom plays your music untouched unless you turn something on. To correct your
headphones' sound, get their profile from [AutoEQ](https://autoeq.app) (choose your
headphones, then "Equalizer APO" / Parametric EQ, and download `ParametricEQ.txt`), and
copy it to the card's `fathom/eq/` folder. Then, with the headphones plugged in or
connected: Settings → Sound → EQ, and choose it. Fathom remembers the choice for each
output (the headphone jack, the line out, each USB DAC, each pair of Bluetooth
headphones), so the EQ follows your headphones. Now Playing shows "EQ" while it's on, and
quick settings can switch between Off and your EQs as you listen.

To make your own or change one: in Settings → Sound → EQ, **New EQ** starts five flat
bands, and **Menu** on any EQ opens it. Choose the preamp or a band, press Play, and turn
the wheel; press Play again when it's right. You hear each change as you make it, and see
it: the EQ's curve, from 20 Hz to 20 kHz, sits above the list, each band a dot on it, the
selected one highlighted. If the curve with the preamp goes above 0 dB, it says by how
much: lower the preamp by that, or loud passages may clip. A band's Type switches between
peak, low shelf and high shelf.

**Crossfeed** (Settings → Sound → Crossfeed, press Play to change it) lets each ear hear a
little of the other side, low in the mix and mostly the bass, as it would from speakers.
Recordings with instruments panned hard to one side are less tiring on headphones.
**Light**, **Medium** and **Strong** set how much; like the EQ, each output keeps its own
(off by default), so it can be on for your headphones and off for the line out.

**Volume levelling** (Settings → Sound) plays every song at about the same loudness
(**Track**), or keeps each album's own loud and quiet songs (**Album**). Songs with
ReplayGain tags are levelled straight away; the rest are measured on the H2, only while it
is charging and not playing, which can take hours for a big library. While it measures, the
setting shows how far it has got ("Track, 63%"), and Menu on it gives the number of songs.
With levelling off (the default) nothing is measured.

**Stereo width** (Settings → Sound → Stereo width: press Play, turn the wheel, Play again)
sets how far apart left and right are: Mono, 50 %, 75 %, Off, then 110 % to 200 % in tens.
Narrower brings sounds panned hard to one side toward the middle; Mono is for one earbud;
wider spreads them further and turns the level down so nothing clips (0.8 dB at 110 %,
3.5 dB at 150 %, 6 dB at 200 %). Each output keeps its own, and at Off the sound is left exactly
as it is.

**Pure mode** (Settings → Sound) turns off the EQ, crossfeed, stereo width, balance and volume levelling in
one go, and Now Playing shows "Bit-perfect" while the music reaches the DAC exactly as in the file.

## Bluetooth headphones

Settings → Bluetooth, turn it on, put the headphones in pairing mode, choose **Find
headphones** and select them. Playback moves to them while they're connected, the volume
keys set their volume, and their own buttons play, pause and skip. Menu on a paired
device forgets it.

Settings → Bluetooth → Audio is **Longer range** by default: it sends less over the air, so
the link holds further away. **Best sound** sends more, for when the H2 stays close. With
Wi-Fi on, Bluetooth shares the radio with it, so turning Wi-Fi off can help too.

**AirPods** (and Beats that do the same) pause the music when you take one out of your ear,
and play again when you put it back within 2 minutes, as on an iPhone. Settings → Bluetooth
→ **Ear detection** turns that off. Their battery shows when they connect (left and right
buds, and the case as it was when they were last in it with the lid open) and next to them
in Settings → Bluetooth. **Bose** headphones show their battery the same way (asked again
every 5 minutes); their own wear detection pauses and plays as it does with a phone.

AirPods that are also paired with an iPhone may move to the iPhone while the H2 is paused,
and play nothing when it resumes. To stop that, on the iPhone: Settings → Bluetooth → (i)
next to the AirPods → Connect to This iPhone → When Last Connected to This iPhone.

## Wi-Fi

Settings → Wi-Fi, turn it on, choose your network and type its password with the wheel:
Play adds the letter shown, Menu switches between lower case, capitals, digits and
symbols, Back deletes, Prev and Next move the cursor, and **Join** at the end of the
letters (one turn back from a) joins. Play always types a letter, so a doubled letter can
be typed as quickly as you like. Saved networks are
joined by themselves next time; Menu on one forgets it. If you use something that needs
Wi-Fi while it's off, the H2 offers to turn it on. A network set to WPA3 only shows
**WPA3 only** and can't be joined: the H2's Wi-Fi chip can't do WPA3. Routers set to
WPA2/WPA3 work.

Or type it on a computer instead: with the card in the computer (USB drive mode works),
make a text file `wifi.txt` in the card's `fathom` folder, with your network's name and
password:

```
network = My home network
password = my password
```

(More networks: another `network =` line, then its `password =`; an open network needs no
password line.) At its next start the H2 turns Wi-Fi on, saves the networks as if you'd
typed them, says so, and deletes the file, so the password isn't left there. A network
that isn't in range is saved all the same, and joined when it is.

The H2 sets its clock over Wi-Fi when it connects, since it has no clock that keeps
running while it's off.

Some networks (hotels, cafés, trains) want you to accept their terms in a web browser
before anything works. The H2 has no browser, so it can join them but not get past that
page: it says so, and Settings → Wi-Fi shows **Needs a sign-in**. A phone's hotspot works
instead. (To tell, the H2 asks one page that Firefox asks for the same reason,
detectportal.firefox.com, after each join.)

## Internet radio

Home → Radio plays stations over Wi-Fi. Fathom comes with a few, and **Find stations**
searches a directory of thousands: by name, by genre or country, the most popular, or a
random one. Menu on a station adds it to your stations. Play stops and starts the stream;
Prev and Next change station: through your stations, or, for a station played from a list
in Find stations, through that list while it is open. Once you leave the list, they go
through your stations if the station is one of yours; if it isn't, it plays on by itself
and there is no next. A station played from Find stations is counted at the directory, as
one more play of it.

A station added from Find stations shows its logo beside its name when the directory has
one (not in the list while Settings → Interface → Covers in lists is Off), and on Now
Playing when the song has no cover of its own. When the directory has
none that can be used, Fathom looks on the station's own website for its icon (the one a
phone would put on its home screen, or its favicon; a small favicon is shown on Now Playing
at its own size, in the middle of the cover's square).

A station with no logo and no website icon that can be used (one you typed into
`radio.txt` yourself, say, or added before Fathom kept websites) is looked up in the
station directory, radio-browser.info: Fathom sends it the station's stream address, and
keeps the answer, so each station is asked about once. It does this by itself when it
reads your stations with Wi-Fi connected: when you open Radio, or add or remove a station.
No setting turns it off. A stream address that looks private is never sent: one with a
login, a `?`, a `#` or an `=` in it; one on your home network (a name with no dot, or one
ending in `.local`, `.lan`, `.home`, `.internal`, `fritz.box` and the like); one under a
dynamic-DNS name (`duckdns.org`, `ddns.net`, `myfritz.net` and the like), as a server at
home has; one given as a number, unless it's a plain public one of four parts; or one
with a long random-looking part (24 letters and digits or more), which is likely a
personal key. Fathom can't recognise a server of your own under a name of your own: to
keep one to yourself, end its line with an ` | icon: ` or a ` | site: ` (below). The
directory is asked only once a station's own logo and website have answered and had
nothing that can be shown, never because one of them couldn't be reached.

Your stations are kept in the card's `fathom/radio.txt`, one per line, which you can also
edit on a computer:

```
Radio Paradise = https://stream.radioparadise.com/flacm
```

The address can be the stream itself (MP3, AAC, FLAC, Ogg, over http or https) or the
station's playlist link (`.m3u`, `.pls`, `.m3u8`). To give a station a logo yourself, end
its line with ` | icon: ` and the address of a PNG or JPEG picture, or with ` | site: ` and
the address of the station's website, and Fathom finds the icon there.

## Podcasts

Home → **Podcasts**. To add shows: **Find podcasts** and type a name with the wheel (it
searches Apple's podcast directory a second after your last letter; Menu goes down to the
shows found), then Play on a show to add it. Or bring your shows
from another podcast app: export them as an OPML file, put it at the top of the card, in
`Music` or in `fathom/podcasts`, and choose **Import NAME.opml** at the bottom of the list.
Shows are kept in `fathom/podcasts/shows.txt`, one `Title = feed address` per line, which
you can also edit on a computer. Each show has its picture beside its name, a moment after
you add it (unless Settings → Interface → Covers in lists is Off).

A show's episodes are newest first. Each says how it stands: **New**, **12 min left**,
**Played**, or its length, and one on the card has a small arrow onto a line beside that.
Play on an episode on the card goes on from where you left it; one that isn't is played over Wi-Fi from its
start (download it to skip around and pick up where you left off). On an episode, Prev
and Next skip 15 seconds back and 30 forward. **Menu** on an episode downloads it,
cancels or deletes its download, and marks it played or not; Menu on a show checks it for
new episodes, or unsubscribes (press twice: its downloads go too).

While the H2 charges on Wi-Fi, each show's two newest unplayed episodes download by
themselves, and a played episode's download is deleted a week later. Settings →
**Podcasts** changes how many, how long, or turns it off.

On Now Playing, the show's cover, and the chapter you're in when the episode has
chapters: **Menu** → **Chapters** jumps to one. Menu → **Speed** plays episodes faster
(1.25× to 2×) without the voices going up; music always plays as it is.

## Network drive

Copy music to the H2 over Wi-Fi, while it plays. Turn on Settings → Network drive; once
Wi-Fi is connected, the screen shows the address, the user (`fathom`), a password made up
for your H2 (New password makes another) and the start of its certificate's fingerprint.

The drive only works over a secure connection (HTTPS), so the password and your files
never cross the network in the clear. The H2 makes its own certificate, so the first time
your computer asks whether to trust it: check that the fingerprint it shows starts with
the one on the H2's screen, then trust it.

- **Mac:** Finder → Go → Connect to Server, `https://fathom-h2.local`. Accept the
  certificate (Show Certificate → "Always trust" spares you the question next time), then
  choose Registered User, change the name Finder fills in (your Mac's) to `fathom`, and
  enter the password. The music folder opens like a disk.
- **Windows:** USB drive mode is the simpler way from Windows (above). The network drive
  can work too, but it hasn't been tried yet: Windows only connects to a certificate it
  already trusts, so open `https://fathom-h2.local` in a browser, save the certificate and
  install it under "Trusted Root Certification Authorities" (Local Machine); then File
  Explorer → This PC → Map network drive, folder `https://fathom-h2.local`, with the user
  and password.

New music appears in the library about 10 seconds after the copying stops. Copies run at
about 1 to 2 MB/s, so for a whole library USB drive mode is faster.

## Battery

Settings → Power → Battery shows how much charge is left and roughly how long it lasts,
and opens a graph of the last day or week. **Power off when idle** switches the H2 off
when it's paused and untouched on battery (15 minutes by default). The **sleep timer**
(Settings → Playback, and in quick settings) stops the music after a while or at the end
of the album.

## Updating Fathom

Three times a day, while the H2 rests on a Wi-Fi network it has joined before, Fathom asks GitHub
whether there's a newer version, tells you the next time you wake the H2, and puts
**Update available!** at the top of Home. Choose it, then **Install new version** to get
it, or **Ignore** to hide it until a newer one comes out. Turn it off in Settings → About
→ Check automatically. Besides that, Fathom contacts by itself only: a time server when
Wi-Fi connects (GitHub's server for the time instead, when the time server doesn't
answer); if you've added podcasts, their feeds and new episodes (Settings → Podcasts);
and, when you open Radio, your stations' logos, from the address each station has, from
its website, or by asking the station directory (see Internet radio). Everything else goes
out when you ask for it: Find stations, Find podcasts, Find cover, playing a station.
Every request says it comes from Fathom, and most say which version.

To update: Settings → About → **Check for updates** (it reads **Update available** once
Fathom has seen one), then **Update to vX.Y.Z**. It
downloads (about 14 MB) while the music plays on, checks every file, then asks: **Play**
installs it and restarts the H2, **Back** cancels. It needs about 65 MB free on the card
while it works. Your music, settings, library, playlists, EQs, themes and Wi-Fi networks
stay as they are. The first time the new version starts, it shows **What's new**; turn the
wheel to read it all, and press Play or Back to carry on. Settings → About → **What's new**
shows it again.

Install needs at least 15 % of battery, or the H2 plugged in. Don't turn the H2 off while it
says "Installing" (a few seconds); if it loses power anyway,
it finishes at the next start. If a new version's system ever fails to start, the H2 goes
back to the one it had before by itself and tells you; Fathom itself stays at the new
version (with the bootloader from Fathom 0.9.0 or later: see [ADVANCED.md](ADVANCED.md)).

Without Wi-Fi, copy the new release's `sd/` folder over the old files on the card (USB
drive mode works). Each release's notes say if anything else is needed.

## Uninstalling Fathom

HiBy's own firmware is still on the H2: hold **Play** while turning it on to start it, any
time. To go back to it for good, its bootloader included, Fathom can do it from the H2:

1. Download the firmware for the H2 from HiFi Walker's website (their
   [H2 firmware guide](https://hifiwalker.com/blogs/hifi-walker-h2/h2-firmware-update-guide)
   leads to it): the version your H2 came with, or a newer one (an older one can leave
   the screen blank). HiBy's firmware shows its version in System Settings → About.
2. Put its `.upt` file at the top of the card, from a computer (the card in a card reader,
   or the H2 as a USB drive). Not in the `Music` folder: Fathom doesn't look there, since
   the network drive can write to it. There's no need to rename it.
3. Settings → About → **Uninstall Fathom**. Fathom checks the file (a few seconds) and
   shows its date. Choose **Uninstall Fathom** and press **Play** twice. The H2 needs half
   its battery, or to be plugged in.
4. **Play** restarts the H2 into HiBy's recovery, which installs HiBy's firmware and starts
   it, in a few minutes. Don't turn the H2 off meanwhile. **Back** instead puts everything
   back as it was.

If the H2 starts Fathom again instead, turn it off, hold **Vol+** while turning it on and
choose **Boot select → HibyOS Recovery**.

Your music and Fathom's folder stay on the card. To install Fathom again later, on a
computer rename HiBy's `update.upt` at the top of the card (back to its download name,
say) and name Fathom's installer `update.upt` (Uninstall set it aside as
`fathom-install.upt` if it was on the card), then run **System Settings → Firmware
Update** as in [INSTALL.md](INSTALL.md). Your settings and library are where you left them.

## What's in the `fathom` folder

Fathom keeps its settings, library and cover cache in the card's `fathom` folder, and
that's where you add things of your own: `radio.txt`, `eq/`, `themes/`, `lang/` and
`packs/` (all above). `podcasts/` holds your shows, their episodes' downloads and where you left each;
`lyrics/` the lyrics found online; `radio-icons/` your stations' logos and what the station directory said about them, fetched and asked again if you delete them. Wi-Fi passwords and the network drive's password are kept there too, so anyone
holding the card can read them.

More for the technically minded (SSH, logs, recovery): [ADVANCED.md](ADVANCED.md).

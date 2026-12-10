# Making a Fathom theme

Until now, themes could mostly change colors. With its new theme engine, Fathom can now change the
whole interface, not just its colors. Fathom now includes four additional themes that use the new
theme engine.

The real power of the theme engine is in designing your own themes: give the theme kit
(`fathom-theme-kit-VERSION.zip`, included in each
[release](https://github.com/raparc0r/fathom-h2/releases) page) to any AI agent and create your
theme together. Be as specific or general as you want. Give it a palette, an image for
inspiration, describe the feel you want... your imagination is the only limit. You can create
themes with any level of customization and complexity: from a text-only theme with minimal
information, to a theme like the provided Side B, which has buttons that depress as you press
play/pause/prev/next and a tape animation where the spools turn and the tape switches from one
spool to the other as a song plays. Or anything in between!

## How to make a theme

### With an AI agent (Claude or any other)

Download the theme kit (`fathom-theme-kit-VERSION.zip`) from the
[release page](https://github.com/raparc0r/fathom-h2/releases/latest) and give the whole zip
to the agent. It has an md file that describes the theme format and a python script that checks
the theme and draws a picture of it. Tell it what you'd like ("a clean flat dark theme with pastel
colors", "a terminal-like theme"), give it a picture of a design you drew, an image for
inspiration or describe a theme in great detail. How you do it is up to you! The agent will tell
you what can be changed, ask a few questions, and show you a picture before writing anything. You
can keep working with the agent until it looks exactly like you want it to. If your agent can't
run python, you can run the checker yourself:

```
python3 fathom_theme_check.py --mockup pictures "My Theme"
```

and open the svg it writes in a browser.

### With a text editor

This document explains every setting. The easiest way to start is the
[complete example theme](#where-themes-go) in THEMES.md: save it as
`fathom/themes/My Theme.theme`, give it a name of its own, and make it yours. The checker from the
theme kit works for this too.

## Where themes go

On the H2's microSD card, in `fathom/themes/`:

| Form | Use it for |
|---|---|
| `fathom/themes/My Theme.theme` | Colours and shapes only |
| `fathom/themes/My Theme/theme.ini` | A theme with its own font, layouts or pictures: put the files next to it, e.g. `fathom/themes/My Theme/fonts/MyFont.ttf`, `fathom/themes/My Theme/nowplaying.layout` |

The player reads this folder when it starts and each time Settings → Interface → Theme opens,
so a theme copied there appears in that list without a restart (from a computer by USB drive
mode or SFTP; with the card itself in a computer, turn the H2 on again once it's back). A theme
changed there is read again too: pick it again to see its new `theme.ini` and layouts (a
picture or font changed under the same name shows at the next start). The built-in themes
always come first.

The list holds 32 themes: Fathom's nine and the first 23 of yours by name (a folder counts only
when it holds a `theme.ini`); any after those aren't shown. A `.theme` file's name may be 127
characters long at most (`.theme` included), a theme folder's 117.

The example below is a complete theme: save it as `fathom/themes/My Theme.theme`, give it a
`name` of its own, and make it yours. Fathom's own themes show how far a theme can go: `Side B` (an old
cassette player in black plastic, with pictures), `Hifi system` (a 1990s hi-fi receiver: a
spectrum meter, a volume knob that turns, buttons with LEDs), `Nocturne` (words alone, a thin
bar its one shape) and `Shell` (a terminal: a prompt, status lines under the lists, bars in
`#`). Make something new rather than a version of one of them.

## The file

`key = value` lines in sections. `;` starts a comment.

```ini
[theme]
name    = Night Owl          ; required: shown in the theme list
author  = Your name
licence = GPL-3.0-or-later   ; how others may share it (and its fonts)
preview = preview.png        ; optional: a picture of the theme for the theme list (PNG, 160x120 at most)
format  = 1                  ; the theme format this file is written for: 1
base    = dark               ; dark | light

[color]                      ; #RRGGBB
bg          = #0B1622        ; required: the background
surface     = #1B2B3D        ; required: cards, toasts, panels
text        = #EAF2FA        ; required: main text
text_muted  = #A9BBCD        ; required: secondary text (artist, times)
select_bg   = #F2C46D        ; required: the selection pill or bar
select_fg   = #1A1300        ; required: text on the selection
signal      = #7FD8BE        ; required: playing indicator, progress, "Bit-perfect"
info        = #A9BBCD        ; optional: format chip, output name (default: signal)
mode        = #7FD8BE        ; optional: the top bar's play/pause/stop icon (default: signal); the other status icons use text
battery     = #A9BBCD        ; optional (default: text_muted)
warning     = #FFC845        ; optional
danger      = #FF6B6B        ; optional
artist      = #C9B8FF        ; optional: Now Playing's artist (default: text_muted)
album       = #A8D8FF        ; optional: Now Playing's album (default: text_muted)
chip_bg     = #2A2545        ; optional: the format chip (default: surface; info with stepped corners)
chip_fg     = #F1EDFF        ; optional: its text (default: text; select_fg with stepped corners)

[font]
family = atkinson            ; a built-in family: atkinson | arkpixel | galmuri | vt323
; or your own font, relative to the theme's folder:
file       = fonts/MyFont.ttf
file_title = fonts/MyFont-Medium.ttf   ; optional, for titles and the header
extra      = fonts/Digits.ttf   ; optional, with either: a second font for a layout's texts
                                ; that say face = extra (segment digits for the time, say)
; pixel sizes per role (optional; defaults 15, 20, 18, 22, 16):
meta  = 15                   ; times, counts, the header's battery (with atkinson, a row's value and
                             ; the artist after an album's name are drawn 1 px bigger than this)
body  = 20                   ; list rows, and the artist on Now Playing
sub   = 18                   ; the help Menu shows on a setting, and Find cover's artist
title = 22                   ; the title on Now Playing (two lines)
head  = 16                   ; the header
small = no                   ; yes: text under 15 px is your choice (6 px at least here, 8 in a
                             ;   layout): no warning for it. Harder to read at arm's length

[shape]
selection = pill             ; pill | bar
corner    = round            ; round | stepped | square
radius    = 10               ; 0..20 px
shadow    = none             ; none | hard
progress  = bar              ; bar | segments
cursor    = none             ; none | arrow
playing   = dot              ; dot | equalizer
motion    = smooth           ; smooth | stepped

[icons]                      ; optional: your own header icons, 16x16 PNG with transparency
play       = icons/play.png
pause      = icons/pause.png
shuffle    = icons/shuffle.png
repeat     = icons/repeat.png
repeat_one = icons/repeat-one.png
charging   = icons/charging.png
stop       = icons/stop.png       ; nothing playing
bluetooth  = icons/bluetooth.png  ; Bluetooth on (drawn faded until headphones are connected)
wifi       = icons/wifi.png       ; Wi-Fi on (drawn faded until a network is joined)

[decor]
icons = line                 ; line | pixel (Home's icons; pixel by default with arkpixel and galmuri)

[popup]                      ; optional: the toasts ("Added to queue"), helps, and the volume and brightness bar
bg = surface                 ; a colour of [color] by name, or #RRGGBB (surface)
color = text                 ; its words (text)
border = 2                   ; px, 0 to 6
border_color = signal        ; (signal)
bar_color = signal           ; optional: the volume and brightness bar's lit part (signal)
bar_bg = bg                  ; optional: ...and its track (bg): give one that shows on the pop-up's bg
radius = 10                  ; px 0 to 40, or pill ([shape] radius)
pad = 14                     ; px at its sides, 0 to 24 (above and below, 4/7 of it)
font = 18                    ; optional: its words' size in px, 8 to 40 (Fathom's own sizes)
face = main                  ; extra: in [font] extra (needs font in px): an LCD, a typewriter
place = bottom               ; bottom | middle | top
```

Any icon you leave out is drawn with the built-in symbol: the play state in your `mode` colour,
the others in `text`. Your icons are
drawn as they are (their own colours).

Keys this firmware doesn't know are ignored (the theme list says so), so a theme written for a
newer firmware still loads, its new keys aside. A theme of a newer `format` (2 or more: one whose
keys mean other things) is refused. `[art] style` and `[decor] header_pattern`, in older themes, are
ignored without a word: they were never drawn.

### A preview in the theme list

`preview` names a picture of your theme (a PNG in its folder, at most 160 x 120 pixels and
128 KB): a small screenshot of it, say. In Settings → Interface → Theme it shows at the right of
the list, in a frame, while your theme's row is selected: at the bottom of the list when the row
is in its top half, at the top when it is in the bottom half. It covers the right of the rows it
is over, so keep the picture narrow if your theme's name is long. It is read when the row is
selected and let go when the selection moves on: it is not one of the theme's pictures, and
doesn't count in their 600 KB. One that is missing, isn't a PNG or is larger is a warning, and
isn't shown; the theme itself loads. Fathom's own themes have none: their rows show their
colours, as every theme's row does. The theme editor's copy of a theme has none either.

## Rules

A theme that breaks a **legibility rule** still loads, with "warning" in the theme list and the
reason shown when you pick it:

| Rule | Why |
|---|---|
| Text on background at least **7:1** contrast (`text` on `bg` and on `surface`, `select_fg` on `select_bg`) | Reading titles at arm's length, in daylight |
| Secondary text and indicators at least **4.5:1** on `bg` | Times, counts and icons stay readable |
| No text role under **15 px** (unless `[font] small = yes`) | The smallest size that stays readable on the H2's screen; a theme that wants smaller text says so, and isn't warned |
| Your font has the accented letters of western European languages (À to ÿ) the default font has, and most of its others | Names in other languages show in your font: a letter it lacks shows in Fathom's fallback font, and the theme list warns when that's any of À to ÿ or more than ten others |
| Icons are 16x16 pixels (others are not used) | They sit in the 28 px header next to the battery |

Contrast is measured after the colour is reduced to the panel's RGB565, as the H2 shows it.

A theme with an **error** can't be used: the list shows "can't load" and why. Errors are a
colour that isn't `#RRGGBB`, a missing required colour, a value that isn't one of the choices
above, or a font or icon file that's missing or can't be read. Values are read exactly as
written above: words in lower case (`base = light`, not `Light`; `family = atkinson`), sizes
as a plain number of px (`body = 20`, not `20px`), `format = 1`, and a file named after
`file`, `extra` or an icon's key. Anything else is refused, with its line and what the key
takes (`line 12: [shape] radius = big: 0 to 20 px`). A section's line holds its name alone:
`[font]`, then its keys on the lines below. Font, icon and preview files must be inside the
theme's folder, with `/` between folders (`fonts/MyFont.ttf`; not `\` or `:`). A font file
(`file`, `file_title` or `extra`) must be a TrueType or OpenType font of 2 MB at most; an icon,
a PNG of 64 KB at most.

## Fonts

Bundle only fonts you're allowed to share, such as fonts under the SIL Open Font License, and
include their licence file in the theme's folder. Characters your font lacks are drawn with the
default font. Fonts load only when the theme is shown, but every font you pick stays in memory
until the player restarts, so keep font files small (a few hundred kB; 2 MB a file at most).

## Layouts

A theme in a folder can describe parts of the interface itself, each in a file of its own in
the theme's folder, in the same `key = value` style as `theme.ini`:

| File | What it lays out |
|---|---|
| `nowplaying.layout` | Now Playing: where the cover, the texts and the bar go, and what shows when |
| `header.layout` | The header of every screen: the screen's name, the status icons, the battery, the time; and its height, at the top or the foot, or none: [below](#the-headers-size-and-place) |
| `list.layout` | Every list: how many rows a screen has, their text sizes and colours, the selection, and boxes or pictures in each row |
| `home.layout` | The same for Home alone, if Home's rows should differ from the other lists' |
| `albums.layout`, `songs.layout`, `settings.layout`, `artists.layout`, `stations.layout` | The same for one kind of list, if it should differ from `list.layout`: [below](#a-kind-of-lists-own-layout) |

A part with no file looks as it always has, in the theme's colours. A layout with a mistake is
not used (that part looks as it always has), and the theme list says "warning" and which line
is wrong. Lyrics, the cover flow and the screens over everything (the volume, an update) are
Fathom's own in every theme.

Now Playing first; [the header](#the-header-headerlayout) and
[lists](#lists-and-home-listlayout-homelayout) have sections of their own below.

```ini
[layout]
format = 1                 ; required: the layout format this file is written for

[screen]
bg = bg                    ; the background: one of the theme's colours, or #RRGGBB
image = back.png           ; optional: a picture behind everything, from its top left corner

[cover art]                ; an element: [kind name]. Elements are drawn in the file's order.
x = 12
y = 6
size = 136

[text title]
x = 160
y = 8
w = 150
lines = 2
text = {title}
font = title
color = text

[text position]
x = 12
y = 186
text = {position}
font = meta
color = text_muted
color.scrubbing = signal   ; another colour while a state holds

[text remaining]
right = 12                 ; from the right edge
y = 186
text = {remaining}
font = meta
when = !radio              ; shown only when it is not the radio

[progress bar]
x = 12
y = 174
w = 296
h = 6
```

Fathom's own layouts are in `fathom/assets/layouts/` on the card (`nowplaying.layout`,
`header.layout`, `list.layout`): copy one into your theme's folder and change it.

`;` starts a comment at the start of a line or after a space. Every element has a name of its
own (letters, digits, `_`, `-`); it is used in messages and by `between` and `gives_way_to`.

### Where things go

Now Playing is the **320 x 212** pixels under the header, or the whole **320 x 240** screen
when it hides the header ([below](#now-playing-on-the-whole-screen)). (212 under a header of
28 px, Fathom's own: a theme's `header.layout` may change that, and every screen's area with it:
[the header's size and place](#the-headers-size-and-place).) `x` and `y` count from its top left
corner, `right` and `bottom` from the opposite edges. Give `x` or `right`, and `y` or `bottom`.
`w` and `h` are the size; a text or a picture without them is as large as what it shows. `x`
with `right` (or `y` with `bottom`) gives the size between the two.

Instead of `y`, a text, a box or a picture can follow another: `below = title` puts it right
under the text named `title`, at the height its letters really take, so the artist sits under a
title of one line as closely as under one of two; `below = title, 6` leaves 6 px (0 to 40) between
them. When `title` shows nothing (the radio has no album), it takes its place. What it follows
must come before it in the file, and may itself be placed below another: a column of texts
that closes up.

The other way round, a text of several lines can stand on what is under it: with `bottom`
instead of `y`, its last line stays put and a second line goes up, so the artist, the album and
what comes next keep their places whether the title takes one line or two (Nocturne's):

```ini
[text title]
x = 24
bottom = 140                  ; its last line ends 140 px above the area's foot
w = 272
lines = 2
text = {title}
font = title

[text artist]
x = 24
y = 82                        ; always here, under a title of one line or two
w = 272
text = {artist}
```

### Every element

| Key | For | What it does |
|---|---|---|
| `x`, `y`, `right`, `bottom` | all | Where it is (px) |
| `when` | all | The states it shows in, separated by commas; `!` before one means "not": `when = playing, !radio`. Up to four |
| `opacity` | all | 0 (unseen) to 100: the element is blended with what is under it. Its text's contrast is measured as if it were 100 |
| `key.state = value` | `color`, `bg`, `border_color`, `opacity`, `text`, `file`, `x`, `y`, `right`, `bottom` (a cover: not `color`, `bg`) | That key's value while the state holds: `color.scrubbing = signal`, `file.paused = dot-off.png`. Later lines win. Up to six per element. Seeking a paused song, `paused` holds too: an `opacity.paused` line dims the time while seeking unless a later `opacity.scrubbing = 100` says otherwise |
| `x.state`, `y.state`, `right.state`, `bottom.state` | all | A place while a state holds: `y.paused = 40` moves it to 40 while paused, by the difference from its own `y` (so it needs `y`; `right.state` needs `right`). Elements placed by it (`below`, `left_of`) don't follow. In a list's rows, a box or picture can move on the selected or current row (`x.selected = 8`) |

### `box`: a rectangle

`w`, `h`; `bg` (its colour); `radius`; `border` (0 to 8 px) and `border_color`.

A text, picture, cover or plain bar may have a `border` and `border_color` too (default
`text_muted`; `border_color.playing = signal` lights it while the music plays). It is drawn
over the element's edge, inside its box, and moves nothing in it: give a text some `pad`.

### `text`

| Key | What it does |
|---|---|
| `text` | What it says: any words, with calls in braces: `{position} / {length}`. `{{` writes a brace. Empty, the element isn't drawn |
| `font` | One of the theme's text sizes (`meta`, `body`, `sub`, `title`, `head`, `value`), or a size in px (8 to 120) of the theme's font. A layout may use six sizes of its own, and a theme's layouts 24 together (a size in both faces, `main` and `extra`, is two; over that, none of the layouts is used); each is a font held in memory (a big one, 100 KB or more), so use few |
| `face` | `main` (the theme's font) or `extra`: the theme's `[font] extra`, at the px size `font` gives (`font = 48`). A theme without one draws it in its own font, with a warning |
| `case` | `upper`: in capitals, whatever the tags say (Latin, Greek and Cyrillic letters; `ß` stays). `normal`, the default: as written |
| `color`, `bg` | The text's colour; a colour behind it (a chip) |
| `w`, `h` | Its box. Without `w` it is as wide as its text |
| `lines` | 2 to 6: the text wraps onto that many lines at most (needs `w`). From `y` it grows down; from `bottom` (instead of `y`) it grows up: its last line stays where it is, so a title of two lines doesn't push what is under it |
| `wrap` | `yes`: wraps within `h` px, as many lines as fit |
| `overflow` | A text too long for its width: `dots` (the default), `scroll` (it scrolls after a moment, back and forth twice, then rests cut with "…"; needs `w`), `clip` |
| `align` | `left`, `center`, `right`, within `w` |
| `valign` | One line in a box with `h`: `top`, `middle`, `bottom`, or `caps` (its capitals in the middle: for a chip) |
| `pad` | Room left and right of the text, inside its box (0 to 40 px) |
| `letter_space` | px added between its letters, -4 to 20 (spaced capitals: `case = upper` and 2 or 3). Default 0 |
| `line_space` | px added between its lines (a text with `lines` or `wrap`), -8 to 20. Default 0 |
| `radius` | Of its `bg` and `border`: px (0 to 120), `pill` or `theme` (the theme's `radius`) |
| `h = sub` | `h` as a text size: the room of one line of that size, with `valign = bottom` to stand on its foot |
| `below = a` | Instead of `y`: right under the text, box or picture named `a`, as tall as it is now (`below = a, 6`: 6 px lower). Also for boxes and pictures |
| `right_of = a` | Pictures: instead of `x` and `y`, just after the text named `a`, centred on it (`right_of = a, 10`: 10 px after it) |
| `level_with = a` | Pictures: instead of `y`, level with the first line of the text named `a` (centred on its capitals), and moving with it |
| `between = a, b` | Instead of `y`: half way between the texts named `a` and `b` (needs `h` in px) |
| `gives_way_to = a` | Hidden while its letters would touch those of the text named `a` |

### `image`: a picture of the theme's

`file` (a PNG in the theme's folder; folders inside it are fine: `art/glow.png`). It is drawn at
its own size. `radius` cuts a still picture's corners (at a small cost each time it is drawn;
a PNG with round corners costs nothing), and `border` frames it. `color` draws it all in one of
the theme's colours, keeping its own transparency: a white heart with `color = select_bg` is a
heart in the theme's accent.

`right_of = a` places it instead of `x` and `y`: just after the text named `a` (after its box,
a chip's padding included), centred on that box's height, following it as the text changes
(`right_of = format, 10`: 10 px after it; 6 if left out). Fathom's own Now Playing puts a
favourite song's heart after the format's chip so:

```ini
[image favourite]
right_of = format, 10
file = heart.png
color = select_bg
when = favourite
```

A theme of your own that keeps Fathom's Now Playing shows that heart if its folder has a
`heart.png` (white, its colour given by `color`); it counts in the 600 KB of pictures then.

`level_with = a` places it down the screen (`x` still says where across): level with the
first line of the text named `a`, centred on that line's capitals, and it moves with that line.
Nocturne's heart sits so before a title that may take one line or two and grows up:

```ini
[image heart]
x = 24
level_with = title
file = heart.png
when = favourite
```

A picture can move: `frames = 8` makes it a strip of 8 frames of the same size, side by side,
shown one after the other, `fps = 6` of them a second (1 to 12; 4 if left out). `columns = 4`
lays them in a grid 4 across, read left to right, then down (a strip may be no wider than the
screen). With `when = playing` tape reels turn only while the music plays. A strip moves only
while it shows and the screen is on; each frame drawn costs a little battery, so a few small
ones, slowly, are best.

Instead of `fps`, `source = position` picks the frame by how far the song has got: the first
frame at the start, the last at the end, the rest spread between (tape wound from one reel to
the other, a candle burning down; the first frame on the radio). `source = battery` follows
the battery the same way, and `source = volume` the volume (a knob that turns as it is turned
up: its first frame silent, its last as loud as it goes); on Now Playing `source = level` (or
`level_left`, `level_right`) the music's level. The mock-up shows the frame for its
song's 1:27 of 3:39, a battery at 86 % and a volume of 60.

Both at once take `steps`: `frames = 6`, `fps = 8`, `source = position`, `steps = 10` is a grid of
6 frames across (turning at 8 a second) and 10 rows down (chosen by the source, as above):
reels that turn while the tape winds from one to the other. The picture is 6 frames wide and
10 high, and no larger than the screen (6 frames of 50 x 24 and 10 steps: 300 x 240);
`columns` is left out.

### `cover`: the cover

The album's cover, the station's logo or the show's picture; an icon when there is none. One per
layout. `size` (34 to 240 px, a square); `radius`; `shadow` (`theme`, `none`, `hard`: a square
`shadow_offset` px down and right, 1 to 16, default 4, in `shadow_color`, default near-black); `pause`
(`yes`: it dims and shows two bars while paused; `no`); `pause_color` (the bars' colour, white unless
said); `pause_image` (a picture of the theme's, in the cover's middle while paused, instead of the dimming
and the bars); `bg` and `color` (the square and the
icon when there is no picture; `surface` and `text_muted` unless said).

`spin` (1 to 60): the cover turns, that many times a minute, while it plays, and stops where it
is when paused: a record's label. With `radius = pill` it is round (Fathom cuts it, for any
album); without, the square turns, and a picture of the theme's drawn after it (a record's
vinyl round a hole) can hide its corners. It is drawn again at most 8 times a second, in
steps of a few degrees: a slow turn (5 to 15) looks smoother than a record's 33. It costs a
few hundredths of the processor while it turns, nothing paused or with the screen off.

```ini
[cover art]                ; a round cover, turning slowly while it plays
x = 10
y = 10
size = 120
radius = pill
spin = 10
```

### `progress`: a bar

`w`, `h`; `source` (`position`, the default, `battery`, `volume`, or on Now Playing the music's `level`, `level_left`, `level_right`: see below; in the header, `battery` or `volume`); `style` (`theme`: as the theme's
`progress`; `bar`; `segments`); `segments` (2 to 64) and `gap` (px between them, 0 to 8, default 2: segments are drawn 1 px larger on each
side across the bar than its box, so `h = 6` gives segments 8 px tall, and an upright `w = 10` gives them 12 px wide); `color` (the part done), `bg`
(the rest); `radius`; `marker` (`yes`: the seek marker, a line across the bar, shows while the wheel
moves it; `square`: a square as thick as the bar instead, staying inside it; `no`) and
`marker_color`; `knob` (a picture that moves along the bar, its middle where the bar has got to);
`direction` (`right`, the default: it fills from its left end towards its right; `left`, `up`,
`down`), for a bar and its segments, and its knob and seek marker follow it.

A bar may be drawn from two pictures of yours: `image` is the part done, cut where the bar has
got to (not squeezed: what shows of it stays where it is), and `bg_image` the track, drawn whole
behind it. Either may be left out (the other part is then in its colour). Without `w` and `h`
the bar is its pictures' size; with them, its pictures must be that size, or the layout isn't
used. A tube that fills up:

```ini
[progress volume]
x = 140
y = 22
source = volume
direction = up
image = tube-done.png      ; 12 x 96, lit lamps
bg_image = tube-track.png  ; 12 x 96, the dark glass
```

A bar of pictures is one bar (not `style = segments` or `text`); `color_to` is for a part done in
colours, so not with `image`, nor `bg_to` with `bg_image`. Its pictures count in the 600 KB, as
every picture does. Their corners are their own (`radius` doesn't cut them: draw them round). A
bar in characters fills towards the right only.

`style = text` writes the bar in characters, as a terminal program draws one: `[######.....]`
(the brackets are texts of the layout's own). `chars` is two characters, the part done and the
rest (`#.` if left out: `=-`, `|.` ...); `font` and `face` as a text's; `color` the part done,
`bg` the colour of the rest. It is as many characters as `w` holds of the wider of the two, one
line of its font high (`h` is optional), and moves a whole character at a time. While the wheel
seeks, the part done reaches the marker, in `marker_color`. In a font whose characters are all
as wide (VT323), it sits on the same grid as the texts.

```ini
[progress bar]
x = 16
y = 132
w = 288                    ; 36 characters of VT323 at 20 px (8 px each)
style = text
chars = #.
font = 20
color = signal
bg = text_muted
```

### `meter`: the music, as bars

A spectrum meter: what you hear, from the bass on its left to the treble on its right, as on
the display of a hi-fi of the 1990s. It is measured from the sound itself, as it is heard
(the H2 is given a second of sound ahead of you; the bars are not). The bars rise at once and
fall back slowly; paused, they fall to nothing. Now Playing only, at most two.

`w`, `h` (required); `bars` (2 to 32, default 10); `gap` (px between them, 0 to 8, default
2); `segments` (2 to 64: bars of lit segments a px apart, as a display's; left out, solid
bars); `color` (lit, default `text`); `bg` (the unlit part, or unlit segments: left out,
nothing); `peak` (`yes`: the top a bar reached stays lit a moment, in `peak_color`, default
`signal`); `radius` (round-topped bars; square unless the theme's corners are round). The mock-up draws a sample of music, fuller in the bass, while it plays.

```ini
[meter spectrum]           ; ten bars of ten segments, as a receiver's display
x = 20
y = 104
w = 68
h = 39
bars = 10
segments = 10
color = #4FD2FF
bg = #12313F
```

The meter is measured only while it shows and the screen is on. It costs a little battery
while it moves (about as much as a picture of frames at its fastest), and it shows nothing
for DSD sent to a DAC as DSD (DoP): that isn't sound until the DAC makes it so.

### The music's level: a VU meter

On Now Playing, a bar, a dial or a strip of frames may show how loud the music is now:
`source = level` (both channels together), `level_left` or `level_right`. Each goes from 0 to
100, even in dB: 0 is 40 dB or more under a full-scale sine, 100 is a full-scale sine (so 50 is
20 dB under it; loud pop sits around 75 to 90, quiet passages under 40). It is the loudness (the
RMS) of what is being heard, in step with it as the spectrum meter is, and moves as a VU meter's
needle does: it takes about 0.3 s to reach a new level, up or down alike. Paused, stopped or
between songs it falls to 0, and DSD sent to a DAC as DSD (DoP) shows 0.

A level bar may hold its peak, as a meter's lamps do: `peak = yes` keeps the highest it reached
lit a moment (0.7 s), then lets it fall back to the level, in `peak_color` (default `text`). With
`segments`, the peak is one segment above those lit; on a plain bar, a square as high as the bar
(as wide, upright) whose far edge is the peak. Not on a bar in characters or of pictures, nor on
a bar of the song, the battery or the volume (the layout isn't used).

```ini
[dial needle]              ; a VU meter's needle on a face of yours
x = 154
y = 86
size = 120
source = level
from = -50
to = 50
hand = needle
dot = 2
color = #B0302A

[progress left]            ; and each channel, a ladder of lamps
x = 120
y = 150
w = 188
h = 5
style = segments
segments = 24
source = level_left
color = #3DDC84
color_to = #FF4A3D
gradient = horizontal
peak = yes                 ; the loudest moment held a little, in white
peak_color = #FFFFFF
```

The music is measured only while Now Playing shows one of these and the screen is on; the level
alone costs a fraction of the spectrum meter (no FFT) and moves its elements 25 times a second.
Not in the header, the footer or a list (the layout isn't used). Playing, the mock-up shows a moment of
music: 72, the left 76, the right 66.

### `dial`: a hand that turns

A dot, or a needle, that turns about a centre with a value: a volume knob's mark, a tuner's
needle on a round scale, a tonearm crossing the record as the song plays, a battery gauge.
Fathom draws it, so it moves at every step of its value (a picture of frames has at most 32)
and costs nothing between them. Now Playing, its footer or the header (in the header, `battery`
or `volume`).

`size` (8 to 240, required): the square it turns in, placed by `x` or `right` and `y` or
`bottom`; it turns about the square's middle. `source` (`position`, the default, `battery` or
`volume`, or the music's `level`, `level_left`, `level_right`: Now Playing's alone; in the header, `battery` or `volume`). `from` and `to` (-360 to 360, default -135 and 135): the hand's angle at none and at
all of its value, in degrees clockwise from 12 o'clock (a knob's travel, 7 o'clock round the
top to 5). `hand` (`dot`, the default, or `needle`); `dot` (1 to 24, default 5): the dot's
size, or the needle's width; `inner` (0 to 120 px, less than half of `size`): where a needle
starts, out from the middle (0, the default: the middle). `color` (default `text`; `color.paused = ...` works); `when`, `opacity`.
While the listener seeks, a dial of the song's `position` is at the place the wheel has reached,
as the times are.

```ini
[dial knob]                ; a knob's mark: a dot that goes round with the volume
x = 262
y = 192
size = 38
source = volume
dot = 4
color = #FF4078
```

### `backdrop`: the cover, blurred

The album's cover blurred and darkened to fill the screen (or a box of it), behind everything
else: Now Playing takes the colours of what plays. Fathom makes it once when the cover changes,
from the cover it already has, so it costs nothing while the song plays.

```ini
[backdrop glow]            ; the whole of Now Playing (under the header, or the whole screen)
blur = 6
dim = 45
bg = surface               ; with no cover (the radio's icon, nothing playing): this
```

`blur` (1 to 10, default 5): how soft, from a slight softening (1, about 5 px) to colours alone
(10, about 50 px). `dim` (0 to 90, default 30): how much darker than the cover, in percent: the
more, the easier light text is to read on it. `bg` (default none: the screen's own shows): what
is there while no cover shows. Without `x`, `y`, `w`, `h` it fills the whole area; with them,
its box (`x`, `right`, `y`, `bottom` as any element's: `bottom = 60` alone fills all but the
foot), cropped from the cover's middle to the box's shape. `radius`, `when`, `opacity` as a
box's; `bg.state = ...` too.

Now Playing's alone, one a layout, and drawn under every other element wherever it is in the
file (over the `[screen]` `bg` and `image`). Its text's contrast isn't measured (it changes
with the cover): choose white or near-white text and a `dim` of 30 or more, or give texts a
`bg` of their own. Its pixels are held while the layout is in use: 2 bytes a pixel, about
133 KB for the whole of Now Playing under the header (150 KB on the whole screen), freed when
the theme or the layout changes; they are not counted in the pictures' 600 KB. The mock-up
draws it with the made-up cover and a blur of about the same size.

### Colours and corners

A colour is one of the theme's, by its `[color]` name (`bg`, `surface`, `text`, `text_muted`,
`select_bg`, `select_fg`, `signal`, `info`, `mode`, `battery`, `warning`, `danger`, `artist`,
`album`, `chip_bg`, `chip_fg`), or its own `#RRGGBB`. A theme with layouts is its designer's
look: the player's theme editor doesn't open on it (**Menu** on it says so), and settings that
would change what its layouts decide say so too (Covers in lists reads "Not in theme" where its
lists have none).

On Now Playing and in the header three more follow the cover that is showing: `art` (its most
vivid colours, lit enough to see), `art_dim` (the same, dark: a ground for light text) and
`art_text` (white or near-black, whichever reads better on `art`: at 7:1 or more, because a
cover's colour that neither reads on is made a little darker or lighter until one does). With no cover (nothing
playing, a station without a logo) they come from the theme's `signal` as if it were the
cover's colour. In the header on other screens they are those of what is playing now (the
song's cover, the station's logo or its song's cover, the show's cover), and the `cover`
state there says whether it has one. The checker can't know a cover, so it doesn't measure their contrast;
the mock-up draws them from `signal`.

`radius` is in px, `pill` (fully round ends) or `theme` (the theme's `radius`). Corners are
round only when the theme's `[shape] corner` is `round`.

### Gradients

A fill may run from one colour to another: `bg_to` is the colour its `bg` runs to, and
`gradient` the way it runs, `vertical` (top to bottom, the default) or `horizontal` (left to
right). They are for a box, a text's `bg` (a chip), a drawn bar (`bg_to` its track;
`color_to` its part done, from `color`), the `[screen]` of Now Playing, a list, Home, the
header and the footer, and a list's `[selection]` (`style` theme, pill or bar).

```ini
[box panel]
x = 8
y = 150
w = 304
h = 56
radius = 10
bg = #3A3470
bg_to = #10142A            ; the panel darkens towards its foot

[progress bar]
x = 20
y = 160
w = 280
h = 8
bg = surface
color = #FF3D7F
color_to = #FFC24B         ; the part done runs pink to gold across itself
gradient = horizontal
```

`bg_to` needs a `bg` said in the same place, even where there is a default (a bar's track,
the screen's): a gradient from a colour you didn't choose is a mistake. `gradient` without a
`bg_to` (or a bar's `color_to`) is one too, as is either on a bar in characters (`style =
text`) or `bg_to` on an outline, underline, lines or none selection. On a bar the part done
runs across itself, so its far end shows `color_to` however far the song has got; segments
across take each the colour at its place, segments down each run top to bottom. A text's
contrast is measured on both ends of what is behind it, and the worse one counts. The screen
has 65,536 colours, not millions, so Fathom draws a gradient dithered: a fine, even pattern of
the two nearest colours it has. Two close dark colours over a tall run (`#2B1E4F` to `#07080F`
down Now Playing) fade smoothly, with no steps; up close it is a grain of dots, as in the
blurred cover. A gradient costs nothing to keep and a little to draw.

### The calls

<!-- names:calls -->
| Call | Where | What it is |
|---|---|---|
| `{title}` | Now Playing | The first line: the song's title. On the radio the station, for a podcast the episode; with nothing playing, "Nothing playing". |
| `{artist}` | Now Playing | The second line: the artist. On the radio the song, for a podcast the show. |
| `{album}` | Now Playing | The third line: the album. On the radio the song's artist, for a podcast the chapter. |
| `{position}` | Now Playing | Time played, as 1:23. While seeking with the wheel, the time the marker is at; on the radio, the time listened. |
| `{remaining}` | Now Playing | Time left, as -2:10. Empty on the radio. |
| `{length}` | Now Playing | The song's length, as 3:33. Empty on the radio. |
| `{format}` | Now Playing | The format as Fathom writes it: FLAC 16/44.1, with "EQ" after it while an equalizer changes the sound. |
| `{codec}` | Now Playing | The kind of file alone: FLAC, MP3, DSD64. |
| `{bits}` | Now Playing | Bits per sample: 16, 24. Empty when the format has none (MP3). |
| `{rate}` | Now Playing | The sample rate in kHz: 44.1, 96. |
| `{output}` | Now Playing | Where the sound goes (Headphones, Line out, the Bluetooth headphones' name), with "Bit-perfect" after it in Pure mode. |
| `{next}` | Now Playing | "Next:" and the song after this one, or "Stops after this track". Empty when nothing follows. |
| `{next_title}` | Now Playing | The song after this one, without "Next:". |
| `{queue}` | Now Playing | The place in the queue, as 3/12. Empty when one song alone plays. |
| `{index}` | Now Playing | The song's number in the queue: 3. |
| `{count}` | Now Playing | How many songs the queue has: 12. |
| `{track}` | Now Playing | The track number on its album. Empty when the file has none. |
| `{disc}` | Now Playing | The disc number. Empty when the file has none. |
| `{year}` | Now Playing | The year. Empty when the file has none. |
| `{state}` | Now Playing | Playing, Paused or Stopped; on the radio Live, Connecting, Stopped or that the station can't be reached. |
| `{clock}` | every screen | The time of day as Settings > Interface > Clock has it: 14:05 (24-hour, the default) or 2:05 PM. Empty until the clock is set. |
| `{battery}` | every screen | The battery's charge, as 85%. Empty until it is known. |
| `{screen}` | the header, the footer | The screen's name, as the header says it: Albums behind a back mark, "Playing" and the place in the queue. In the footer: for a theme with no header. |
| `{place}` | the header, the footer | The screen's name alone, without the back mark: Albums, 16 pièces, Playing · 3/12. In the footer: for a theme with no header. |
| `{sleep}` | every screen | The sleep timer: the minutes left, as 25 min, or "End of album". Empty when it is off. |
| `{volume}` | every screen | How far the volume is turned up, 0 to 100, for what plays now (the headphones, Bluetooth headphones, a USB DAC; the line out is fixed at 100). Empty until it is known. |
| `{album_artist}` | Now Playing | The album's artist, as Albums names it: "Various Artists" for a compilation. Empty on the radio and for a podcast. |
| `{genre}` | Now Playing | The genre. Empty when the file has none. |
| `{composer}` | Now Playing | The composer. Empty when the file has none. |
| `{bitrate}` | Now Playing | The bitrate in kbit/s: 320. A file's is its average (its size over its length); on the radio, the stream's if it says. Empty when it isn't known. |
| `{file}` | Now Playing | The file's name, without its folders: 04 Lantern Weather.flac. Empty on the radio and for a podcast. |
| `{folder}` | Now Playing | The name of the folder the file is in. Empty on the radio and for a podcast. |
| `{date}` | every screen | Today's date, as 3 Dec, in the UI's language. Empty until the clock is set. |
| `{weekday}` | every screen | Today's name, as Thursday, in the UI's language. Empty until the clock is set. |
| `{next_artist}` | Now Playing | The artist of the song after this one. Empty when nothing follows, on the radio and for a podcast. |
| `{next_album}` | Now Playing | The album of the song after this one. Empty when nothing follows, on the radio and for a podcast. |
| `{percent}` | Now Playing | How much of the song has played, 0 to 100. Empty on the radio. |
| `{clock24}` | every screen | The time of day on a 24-hour clock, as 14:05, whatever the setting. Empty until the clock is set. |
| `{clock12}` | every screen | The time of day on a 12-hour clock, as 2:05 PM, whatever the setting. Empty until the clock is set. |
| `{lyric}` | Now Playing | The line of the song's lyrics being sung now, from timed lyrics it has on the card (a .lrc beside it, its tags, or ones found before). Empty before the first line, a while after the last, and for a song without timed lyrics. |
| `{lyric_next}` | Now Playing | The line of the lyrics after {lyric}. Empty before the first line, at the last line and after it, and for a song without timed lyrics. |
| `{volume_db}` | every screen | The volume in dB, as -6 or -6.5 (0 at the top): the headphones' and a USB DAC's; the line out is fixed at 0. Empty for Bluetooth headphones (they have no dB scale: {volume} then), and until it is known. |
<!-- /names -->

Now Playing's calls and states are the footer's and the header's too: there they say what
plays, on every screen. `{clock}` is the time as Settings > Interface > Clock has it (24-hour
unless 12-hour is chosen there); `{clock24}` and `{clock12}` are always the one or the other.
`{date}`, `{weekday}` and AM and PM are in the language the player speaks. A call with nothing
to say is empty, and a text that says nothing at all is not drawn.

**A line of the lyrics.** `{lyric}` is the line being sung now and `{lyric_next}` the one after
it, from the song's timed lyrics on the card: a `.lrc` beside it, its tags, or ones found
before from the Lyrics screen (Now Playing never looks online). The state `lyric` holds while
`{lyric}` has something to say. Both are empty before the first line, from the last line's
time plus the lines' average gap (3 to 10 s) on, with no lyrics or only untimed ones, on the
radio and for a podcast; `{lyric_next}` is empty at the last line too. They follow the song as
the Lyrics screen does (the same place, the sound as heard). Fathom reads the lyrics once a
song, only while a layout in use (Now Playing, the header or the footer) names one of them,
and looks at the time ten times a second; what shows them is drawn again when the line
changes. While the Lyrics screen is open it asks for them itself, and Now Playing waits.

```ini
[text sung]
x = 10
y = 150
w = 300
text = {lyric}
align = center
overflow = scroll
when = lyric

[text title]               ; and the title where the line goes, while nothing is sung
x = 10
y = 150
w = 300
text = {title}
align = center
when = !lyric
```

The mock-up shows a made-up line in the first three Now Playing pictures.

### The states

<!-- names:states -->
| State | Where | What it is |
|---|---|---|
| `active` | Now Playing | Something is loaded: playing, paused, or the radio. |
| `playing` | every screen | Sound is playing. |
| `paused` | every screen | Paused. |
| `stopped` | every screen | Nothing is loaded, or the queue played to its end. |
| `radio` | Now Playing | A radio station. |
| `podcast` | Now Playing | A podcast episode. |
| `live` | Now Playing | The radio, connected and playing. |
| `connecting` | Now Playing | The radio, connecting or reconnecting. |
| `cover` | Now Playing | There is a picture to show: the album's cover, the station's logo, the show's cover. |
| `scrubbing` | Now Playing | The wheel is moving the seek marker. |
| `shuffle` | every screen | Shuffle is on. |
| `repeat` | every screen | Repeat all is on. |
| `repeat_one` | every screen | Repeat one is on. |
| `stop_after` | Now Playing | Playback stops after this track. |
| `bitperfect` | Now Playing | Pure mode, and nothing changes the samples. |
| `next` | Now Playing | There is a song after this one. |
| `queue` | Now Playing | The queue has more than one song. |
| `eq` | every screen | An equalizer is changing the sound. |
| `charging` | every screen | The player is charging. |
| `bluetooth` | every screen | Bluetooth headphones are connected. |
| `wifi` | every screen | A Wi-Fi network is joined. |
| `selected` | a list's rows | The row the selection is on. |
| `current` | a list's rows | The row of what is playing: the song, its album in a list of albums, the station. |
| `odd` | a list's rows | Every other row of the list: the second, the fourth and so on. |
| `favourite` | Now Playing | The song is one of your favourites. |
| `lossless` | Now Playing | The file is lossless: FLAC, ALAC, WAV, AIFF, APE, WavPack or DSD. |
| `hires` | Now Playing | More than CD quality: over 16 bits, over 48 kHz, or DSD. |
| `low_battery` | every screen | The battery is at 15 % or less, and not charging. |
| `headphones` | every screen | The sound goes to the headphones socket. |
| `line_out` | every screen | The sound goes to the line out. |
| `sleep` | every screen | The sleep timer is on. |
| `prev_key` | every screen | Prev was just pressed: for half a second after it goes back a song, and as long as it is held to wind back. |
| `next_key` | every screen | Next was just pressed: for half a second after it skips to the next song, and as long as it is held to wind forward. |
| `artist` | Now Playing | Something is loaded and {artist} has something to show (with nothing playing it says what to do: not this). |
| `album` | Now Playing | Something is loaded and {album} has something to show. |
| `track` | Now Playing | The file has a track number: {track} has something to show. |
| `disc` | Now Playing | The file has a disc number: {disc} has something to show. |
| `year` | Now Playing | The file has a year: {year} has something to show. |
| `album_artist` | Now Playing | The song's album has an artist: {album_artist} has something to show. |
| `genre` | Now Playing | The file has a genre: {genre} has something to show. |
| `composer` | Now Playing | The file has a composer: {composer} has something to show. |
| `bitrate` | Now Playing | The bitrate is known: {bitrate} has something to show. |
| `bits` | Now Playing | The format has bits per sample: {bits} has something to show (not an MP3's). |
| `opens_more` | a list's rows | The row opens more when chosen: an album its songs, an artist their albums, a folder, a Home item its list, a Settings row its page. Not a song or a station, which play, nor a setting that changes in place. |
| `lyric` | Now Playing | A line of the song's lyrics is being sung: {lyric} has something to show. |
<!-- /names -->

The states named as calls (`artist`, `album`, `track`, `disc`, `year`, `album_artist`, `genre`,
`composer`, `bitrate`, `bits`) hold while that call has something to show for what is loaded. A
text with words of its own around a tag hides with them when the file has no such tag:

```ini
[text disc]
x = 12
y = 180
text = Disc {disc}         ; alone it would say "Disc " for a file without a disc number
when = disc
```

### The header (`header.layout`)

The header is the **320 x 28** pixels at the top (another height, the foot of the screen or
none: [below](#the-headers-size-and-place)). It takes boxes, texts, images and a `progress`
bar for the battery, as Now Playing does (no cover), and one kind of its own. Its texts may say
what plays with Now Playing's calls and states, on every screen (`{title}`, `{percent}`,
`when = active` ...), as the footer's do: they change with the song, with play and pause, and
each second when they show a time:

```ini
[layout]
format = 1

[screen]
bg = none                  ; none: the theme's bg shows (on every screen); or a colour, and image = ...

[text title]
x = 12
y = 0
h = 28
valign = middle
text = {screen}            ; the screen's name
font = head
overflow = scroll
ends_before = status       ; its width ends before the icons

[text battery]
right = 12
y = 0
h = 28
valign = middle
text = {battery}
font = meta
color = battery

[icons status]             ; the status icons that are on, drawn from the right
y = 4
left_of = battery          ; just left of that text, wherever it starts
```

| Key | For | What it does |
|---|---|---|
| `[icons name]` | the header | The row of status icons: what plays, shuffle, repeat, Bluetooth, Wi-Fi, charging. Those that are on are drawn from the row's right end. One per header. `x` or `right` places that end's box (132 px wide), `y` its top, `h` its height (20), `gap` the px between icons (6). The icons are centred in the box's height, so their middle is about `y + 10`: beside texts at `y = 0` in a band of 26 to 28 px (`valign = middle` or `caps`), `y = 3` or `4` sets them level with the texts, and `y = 6` sets them 2 to 3 px low |
| `hide = a, b` | `icons` | The icons the row leaves out, any of `play` (the play, pause or stop icon), `shuffle`, `repeat` (and repeat one), `bluetooth`, `wifi`, `charging`: for a layout that shows them its own way (lit words, keys pressed down) |
| `color`, `play_color` | `icons` | The ink of Fathom's own icons: `play_color` the first (what plays; default `mode`), `color` the others (default `text`), each one of the theme's colours or `#RRGGBB`; `color` may change with a state (`color.charging = battery`). A theme's own icon pictures keep their colours |
| `left_of = a` | `icons` | Instead of `x`: the row sits to the left of the text named `a`, `space` px from it (6), and follows it as that text grows |
| `ends_before = a` | `text` | Instead of `w`: the text's width ends `space` px (8) before the element named `a` (the icons, or another text) |

The theme's own icons (`[icons]` in `theme.ini`) are the ones drawn. On a header with a colour or picture of its own, `valign = caps` puts a
text's capitals in the middle of its box, which looks centred where `middle` looks a little high.

### The header's size and place

The header's `[screen]` may give it another height, put it at the foot of the screen, or leave
it out on every screen:

```ini
[screen]
height = 20                ; px, 16 to 40 (28 if left out)
place = bottom             ; top (the default), or bottom: at the screen's foot
bg = surface
```

```ini
[screen]
show = no                  ; no header on any screen (yes, the default)
```

| Key | What it does |
|---|---|
| `height = 16` to `40` | The header's height, px (28). Its elements are placed in its 320 x `height` |
| `place = top` or `bottom` | At the top of every screen (the default), or at its foot |
| `show = yes` or `no` | `no`: no header on any screen. Then `height` and `place` are mistakes, and the rest of the file is not drawn |

**Every screen's area is what the header leaves**: 320 x (240 - `height`), under the header, or
above it when it is at the foot; with `show = no`, the whole 320 x 240. Now Playing, Home and the
lists (their rows share the area's height), the albums' grid, Settings, the menus, typing, the
volume and brightness pop-ups and the messages (their `place`: `top`, `middle` and `bottom` are
the area's), the cover flow, the theme editor and the footer all sit in it; `y` counts from its
top and `bottom` from its foot, in every layout. So a layout depends on `header.layout`: the
same `nowplaying.layout` has 212 px under Fathom's header, 220 above a header of 20 px at the
foot, and 200 under one of 40 px. The checker and the player read `header.layout` first and check
every other layout in the area it leaves: an element outside it, rows or tiles too small, a
pane larger than it. A `header.layout` that is not used (a mistake) leaves Fathom's own header,
28 px at the top.

- **No header** (`show = no`): no screen shows its name or the back mark (‹). A footer can say
  where you are: `{place}` is the screen's name alone (Albums, 16 pièces), `{screen}` the name as
  the header says it (‹ Albums). Give the lists room for the footer with `[list] bottom`. The
  time and the battery show only where a layout shows them: the checker warns when neither the
  footer nor a list's layout shows the battery (`{battery}`, or a picture, bar or dial with
  `source = battery`).
- **At the foot** (`place = bottom`): the footer sits above the header, at the foot of the
  lists' area. Now Playing slides up from behind the header, which stays in front, and down
  behind it again.
- `header = hide` on Now Playing still gives it the whole screen with any header; with
  `show = no` it changes nothing.
- Fathom's own layouts fit under any header. Under one taller than 28 px, Fathom's Now Playing is
  drawn closer: `nowplaying-short.layout` (in `fathom/assets/layouts/`), with a smaller cover.

```ini
; footer.layout for a theme with no header: where you are, the time and the battery
[layout]
format = 1

[screen]
height = 24
bg = surface

[text where]
x = 10
y = 0
h = 24
valign = middle
text = {place}
font = meta
ends_before = battery

[text battery]
right = 10
y = 0
h = 24
valign = middle
text = {clock}  {battery}
font = meta
color = text_muted
```

### The footer (`footer.layout`)

A theme may have lines of its own at the foot of every list (Home's and Settings' too), as a
terminal music player has its status lines: what plays, a bar, the time. `footer.layout` takes
boxes, texts, images, `progress` bars and dials, with Now Playing's calls and states (`{title}`,
`{position}`, `when = active` ...) and every screen's; not the cover, the meter or the status
icons. It is not drawn on Now Playing, the cover flow or Find cover; Now Playing slides up over
it. Fathom has none of its own.

```ini
[layout]
format = 1

[screen]
height = 40                ; px, 12 to 80 (40 if left out); bg = none: the list's background shows
bg = surface

[text song]
x = 8
y = 0
w = 260
text = > {title} - {artist}
text.paused = | {title} - {artist}
when = active

[text time]
right = 8
y = 0
text = {position}
when = active

[progress bar]
x = 8
y = 20
w = 304
style = text
when = active, !radio
```

The footer is drawn over the foot of the list (above the header, when it is at the foot of the
screen): give every list's layout that much room under
its rows, with `[list] bottom` (`list.layout`, `home.layout` and the kinds' own). The checker
warns of a list that leaves it less, and of a footer without a `list.layout` (Fathom's own rows
would go under it). It stays still while the lists slide from one to the next.

### The volume on Now Playing

`{volume}` says how far the volume is turned up, 0 to 100, and a picture or a bar with
`source = volume` follows it (a knob turning). When Now Playing's layout shows the volume
itself, `volume = layout` in its `[screen]` keeps Fathom's volume pop-up off it: turning the
volume there then moves only the theme's own knob or number. On every other screen the pop-up
shows as before. `popup` is the default; the checker warns when `volume = layout` and nothing
on Now Playing shows the volume.

```ini
[screen]
volume = layout            ; popup (the default): Fathom's pop-up comes over Now Playing

[image knob]               ; 16 pictures of a knob, from silent to as loud as it goes
x = 254
y = 182
file = knob.png
frames = 16
columns = 8
source = volume

[text level]               ; and the number in it
x = 254
y = 196
w = 52
align = center
text = {volume}
```

### Now Playing on the whole screen

`header = hide` in Now Playing's `[screen]` hides the header there: Now Playing is then the
whole **320 x 240** pixels, and `y` counts from the screen's top. Every other screen keeps
its header; Now Playing slides up over it and down off it again. `show` is the default.

The time, the battery and the status icons show on Now Playing only if its layout shows them:
it may have a top line of its own, with `{clock}`, `{battery}` and one `[icons]` row, placed as
in the header (`left_of`, `ends_before`). The checker warns when nothing on it shows the
battery (`{battery}`, or a bar with `source = battery`). The volume, lyrics, menus and the
messages still come over everything, as in every theme.

```ini
[layout]
format = 1

[screen]
bg = bg
header = hide              ; show (the default): Now Playing is under the header

[text time]                ; a top line of its own: the time, the icons, the battery
x = 12
y = 0
h = 26
valign = middle
text = {clock}
font = meta

[text battery]
right = 12
y = 0
h = 26
valign = middle
text = {battery}
font = meta
color = battery

[icons status]
y = 3
left_of = battery

[cover art]
x = 12
y = 30
size = 150

[text title]
x = 174
y = 34
w = 136
lines = 3
text = {title}
font = title

[progress bar]
x = 12
y = 200
w = 296
h = 6
when = !radio
```

`header` is Now Playing's alone (in another layout it is a mistake), and the status icons on
Now Playing need `header = hide`. A layout made for the 212 px under the header sits 28 px
high on the whole screen: add 28 to its `y` values (`bottom` counts from the screen's foot), or
the header's `height` when the theme's header has another.

### Lists and Home (`list.layout`, `home.layout`)

A list's layout is not a free arrangement: what a row holds (its name, a value at its right,
an icon, a cover, the mark of what is playing) is placed by Fathom, as in every theme. The
layout says how many rows there are and what those parts look like, and may add boxes and
pictures to every row.

```ini
[layout]
format = 1

[screen]
bg = bg
image = back.png           ; optional: a picture behind the list
bg_to = surface            ; optional: the bg runs to this (gradient = horizontal: across; see Gradients)

[list]
rows = 5                   ; 3 to 16 rows a screen
gap = 4                    ; px between rows, 0 to 12
margin = 6                 ; px from the screen's sides, 0 to 40
margin_left = 40           ; optional: one side alone, 0 to 240 (a margin line to write after; a pane's room)
margin_right = 6           ;   (under 6, the selection runs under the scroll bar)
top = 0                    ; px left empty above the first row, 0 to 40
bottom = 0                 ; px left empty below the last, 0 to 80 (the footer's room)
detail = right             ; what follows a row's name (an album's artist): right, after it,
                           ;   or below, on a line of its own (in rows tall enough for both)
font = body                ; a row's name: one of the theme's sizes, or px
value_font = value         ; what is at its right: a count, a length, a setting's value
face = main                ; extra: those of the two in px in the theme's [font] extra
color = text
value_color = text_muted
artist_color = artist      ; the artist after an album's or a song's name (Albums, Search): the theme's
                           ;   artist unless said, or value_color when you give that and not this
icon_color = text_muted
mark_color = signal        ; the dot or bars on what is playing
selected_color = select_fg ; all of them, on the selected row
color.current = signal     ; optional: a colour in a row's state (current, odd, or every
value_color.odd = text_muted ;  screen's; the selected row is selected_color's): color, value_color,
                           ;  icon_color, mark_color
cover = 34                 ; px of the covers in rows, 20 to 72
cover_radius = pill        ; optional: their corners, px (0: square) or pill (discs); unsaid, the theme's
number = no                ; yes: each row's number at its left (1, 2, 3 ...)
icons = yes                ; no: no icons before the rows' names (Home's, Search's ...)
mark = yes                 ; no: no dot or bars on what is playing (give color.current one)
mark_image = needle.png    ; optional: the playing mark as a picture of yours, in the dot's place
mark_paused = needle-off.png ; optional: ...while paused
mark_edge = left           ; optional: a line at the playing row's left or right edge, in mark_color
mark_edge_w = 3            ;   px, 1 to 8
text_right = 30            ; optional: px kept free at a row's right, its words and value ending before (a lamp, a
                           ;   badge your layout draws there), 0 to 120; or -1 to -10: the value that much
                           ;   nearer the row's edge (it ends 10 px before it unless said)
text_left = 0              ; optional: px from a row's left edge to its words (or its icon), 0 to 40;
                           ;   10 unless said, 24 with the theme's cursor arrow
plain_left = 12            ; optional: the same for a row with no number, picture or icon before its words
                           ;   (text_left unless said): with pictures at the rows' edge (text_left = 0), the
                           ;   rows that have none (search results) don't start at the screen's edge

[selection]
style = theme              ; theme (as [shape] selection) | pill | bar (from edge to edge)
                           ;   | outline (a line round it) | underline (a line under it)
                           ;   | lines (a line above it and one under it)
                           ;   | none (nothing behind it: [list] selected_color, bold and indent mark it)
bg = select_bg             ; (outline, underline, lines: the lines' colour)
bg_to = signal             ; optional, theme, pill and bar: the bg runs to this (and gradient = horizontal)
line = 2                   ; outline, underline, lines: px, 1 to 6
radius = theme
image = select.png         ; optional: a picture in its place, the size of a row
slice = 6                  ; optional: the picture stretched to the selection, 6 px at its sides kept, 0 to 40
edge = left                ; optional: a line at the selection's left or right edge
edge_w = 3                 ;   px, 1 to 8
edge_color = signal
bold = yes                 ; optional: the selected row's name in the font's heavier weight (the theme's [font]
                           ;   file_title, or Atkinson's Medium; a font with one weight draws it as it is)
indent = 12                ; optional: the selected row's words moved right, px, 0 to 40
size = 24                  ; optional: the selected row's name in px, 8 to 120 (its line, a fifth taller, in the row)

[scrollbar]                ; optional: the bar at the right of a list longer than the screen
color = text_muted         ; any colour
opacity = 60               ; 0 to 100
w = 3                      ; px wide, 1 to 12
right = 1                  ; px from the screen's right side, 0 to 40
radius = 2                 ; 0 to 6 | pill (square unless the theme's corners are round)
show = yes                 ; no: none
; direction = horizontal     ; optional (default vertical): a bar across the list instead (a block moving along
;                          ;   a track, left at the list's top, right at its end), placed by these, not right:
; x = 20                     ;   its track's left, px from the screen's left, 0 to 304 (default 6)
; y = 12                     ;   px from the list area's top (under the header), its height is w
; length = 280               ;   the track's px, 16 to 320 (default: to x px from the right side)
; thumb = 23                 ;   optional: the block's px, 4 to the length (default: the part of the list shown)

[box line]                 ; a box or an image drawn in every row
x = 0
bottom = 0
w = 320
h = 1
bg = surface
when = !selected
```

With `detail = below` a row needs room for both lines: with Fathom's own type about 48 px, which
`rows = 4` gives; in lower rows the two stay on one line, as with `right`.

Rows share the 212 px under the header (the area's height, with Fathom's header: [the header's size](#the-headers-size-and-place); less `top` and `bottom`): with `rows = 5` each row and its gap take
42 px, with 8, 26 px. Under a header with a band of its own colour, a few px of `top` keep the
first row's text from sitting too close to it. A row must come out at least 9 px high. Boxes and images are placed in a row's
**cell**: 320 px wide and as high as from one row's top to the next (`x`, `y`, `right`, `bottom`
count from the cell's corners); they are drawn under what the row says. They take the
states `selected`, `current` (the row of what is playing), `odd` (every other row) and
`opens_more` (a row that opens more when chosen: an album its songs, an artist, a folder, a Home
item its list, a Settings row its page; not a song or a station, which play, nor a setting that
changes in place), and the states of every screen (`playing`, `charging` ...). A `>` of the
theme's own on the rows that open more: an image with `when = opens_more`. Up to eight per layout. One that is off on
the selected row (`when = !selected`: a line between rows, a stripe) is never drawn inside the
selection, nor while the selection slides from row to row or the rows slide under it. A list's layout
has no texts, cover or bars of its own.

A list is rows, one under the other: there are no grids or columns (Home may be
[tiles](#home-as-tiles), and the albums [a grid of covers](#albums-as-a-grid-of-covers)), and a row's parts (its
name, value, icon, cover, the playing mark) are placed by Fathom. Covers in lists (albums',
shows', stations') are 34 px, or `cover` px: `rows = 4` with `cover = 48` gives an album
list of big covers. A cover is never taller than its row: in rows lower than `cover` it
shrinks to the row's height less 2 (a pixel above and below), down to 20 px, and rows lower
still have none (a `cover` too large for its rows is warned of only then). Icons are left out of rows
too low for them. A text size above the row's height, or under 15 px, is warned of: 16 rows
are 13 px each, which nobody reads at arm's length.

Rows of words alone: `cover = no` leaves the covers and the shows' and stations' pictures
out of a list's rows (whatever Settings → Interface → Covers in lists says), `icons = no` the
icons before the names (Home's, Search's, Playlists'), and `mark = no` the dot or bars on the
row of what is playing, the chosen theme, the connected headphones; a `color.current` (and
`value_color.current`) then tells that row apart. The names start at the row's left.

With `number = yes` each row shows its place in the list, 1, 2, 3 ... (an album's songs: the
album's order), at its left before its cover or icon, right-aligned in a column as wide as the
list's largest number, in `value_font` and `value_color` (with its states, and
`selected_color` on the selected row). Only lists of things are numbered: the library's lists
(albums, artists, songs, playlists, genres, folders ...), the queue, a podcast's episodes and
chapters. Home, Settings and its pages, menus, Search, and Radio's and Podcasts' own pages
(whose first rows are things to do) never are.

`home.layout` has the same keys and is for Home alone; Home's rows have neither covers nor
numbers, so `cover` and `number = yes` there are warned of. Without it, Home looks as the
other lists do.

#### A kind of list's own layout

`list.layout` is every list's. A theme may lay out a kind of list apart, in a file of the same
keys, and that kind then takes it in place of `list.layout`; the others keep `list.layout` (or
Fathom's, if the theme hasn't one). Big covers for albums, say, and plain, close rows for
Settings:

| File | The lists it is for | Covers | Numbers |
|---|---|---|---|
| `albums.layout` | Every list of albums: Albums, an artist's, a genre's, a year's, Recently added ... | yes | yes |
| `songs.layout` | Every list of songs: an album's, a playlist's, Songs, Favourites, Most played ..., the queue, a podcast's episodes and its chapters | yes, if Settings → Interface → Covers in lists shows them for songs | yes |
| `artists.layout` | The lists of names that open more: artists, album artists, genres, composers, years, folders, playlists | no | yes |
| `stations.layout` | Radio and Podcasts (each station's or show's picture) and the stations and shows their searches find | yes: the pictures | no |
| `settings.layout` | Settings and every page under it, the menus (Menu, quick settings, Add to playlist), the questions, a song's Info, Search, and typing a name | no | no |

The rest (History's choices, Find stations' menus, Find cover) is laid out by `list.layout`.
A kind's file is whole: it takes nothing from `list.layout`, so give it its colours and
selection too (the same `[selection]` in each file, say).
A file that can't be used (a mistake in it) leaves its kind to `list.layout`, and says so in
the theme list. `cover` where a kind has none, or `number = yes` where it has no numbers, is
warned of; `tiles` is Home's and `albums.layout`'s alone ([a grid of covers](#albums-as-a-grid-of-covers)).

```ini
; albums.layout: three tall rows with big covers, numbered
[layout]
format = 1

[list]
rows = 3
gap = 0
cover = 64
number = yes
detail = below
```

```ini
; settings.layout: eight close rows in a smaller size
[layout]
format = 1

[list]
rows = 8
gap = 2
font = meta
```

Moving from one kind to another (Albums to an album's songs) makes the rows again for the new
kind's layout, as moving from Home to a list does with a `home.layout`. A picture named in
several layouts is held once, and counts once in the 600 KB.

#### Home as tiles

`home.layout` may lay Home out as a grid of tiles instead of rows: each item's icon, larger,
with its name under it.

```ini
[layout]
format = 1

[list]
tiles = 3                  ; tiles across: 2 or 3 (0, the default: rows)
rows = 3                   ; rows of tiles a screen: 2 to 4 (3 if left out)
gap = 6                    ; px between tiles, across and down
margin = 8                 ; px from the screen's sides
font = meta                ; the name under the icon
color.current = signal     ; Now playing's tile while music plays
tile_icon = 40             ; optional: their icons no larger than this, 16 to 72 px
tile_top = 12              ; optional: px kept free at each tile's top (a tape, a torn edge), 0 to 60
tile_pad = 12              ; optional: px at the sides of a tile's words, 0 to 40 (4)
tile_wrap = yes            ; optional: a name too long for a line on two (no: cut with ...)
tile_line_space = -4       ; optional: px added between a tile's lines (a tall font's closer), -8 to 12

[selection]
style = pill
radius = 10                ; the selection is the tile's size

[box frame]                ; drawn in every tile: its cell is the tile
x = 0
y = 0
w = 97
h = 64
radius = 10
border = 1
border_color = surface
when = !selected
```

A tile is `(320 - margins - the gaps between tiles) / tiles` px wide and `(212 - top - bottom) / rows - gap`
high (212, or the area's height under another header): above, 97 x 64; with `tiles = 2`, `rows = 2` and Fathom's margins and gap, 152 x 102. A
tile must come out at least 48 x 40. Inside it, the icon is as large as the room the name
leaves, up to 72 px (4 px are kept at its edges, 2 px between the icon and the name): with
Fathom's own type, about 46 px in 2 rows, 30 px in 3; in 4 rows only a small name
(`font = meta`) leaves room for one (about 20 px), else the name shows alone. Under "Now
playing" its song (the station, the episode) shows where the icons still have 24 px with it,
in 2 rows; elsewhere it is left out. Pixel Pastel's icons keep whole pixels: 20, 30, 40 px.

The wheel goes from tile to tile in reading order, left to right, then down; the screen moves
a row of tiles at a time, with a bar at the right when there are more rows than show.
`[selection]`'s colour, corners or picture take the tile's size (`style = bar`: a square
tile). Boxes and pictures are drawn in every tile, in its cell (the tile itself: `x`, `y`,
`right`, `bottom` from its corners), in the states they have in rows: `selected`, `current`
(Now playing while music plays, which has a dot in its corner too: or `mark_image` there,
and `mark_edge`'s line at its side; none with `mark = no`), `odd` (every other tile
in reading order) and `opens_more` (every item but Now playing and the two shuffles). A name too long for its tile is cut with "…", and scrolls when selected.
`detail` is not used with tiles, and `tiles` is for `home.layout` and `albums.layout`
([below](#albums-as-a-grid-of-covers)) alone: every other list is rows.

#### Albums as a grid of covers

`albums.layout` may lay every list of albums out as a grid: each album its cover, as large as its
tile holds, with its name under it. The same keys as [Home's tiles](#home-as-tiles), less
`tile_icon`, and `tile_name`:

```ini
; albums.layout: a wall of covers, three across, two rows a screen
[layout]
format = 1

[list]
tiles = 3                  ; covers across: 2, 3 or 4 (0, the default: rows)
rows = 2                   ; rows of them a screen: 2 to 4 (3 if left out)
gap = 4
margin = 6
font = meta                ; the album's name under its cover
selected_color = signal
tile_name = yes            ; optional: no shows the covers alone, larger (yes)

[selection]
style = outline            ; a line round the selected album's tile
line = 2
```

A tile is measured as Home's: `(320 - margins - gaps) / tiles` wide,
`(212 - top - bottom) / rows - gap` high (212, or the area's height), at least 48 x 40. The cover is as large as the tile less 4 px at its edges,
`tile_top`, and the name's line (two with `tile_wrap = yes`) and 2 px over it, up to 136 px (the
library's own size: none is blown up past it); under 16 px it is left out and the name shows
alone. With Fathom's own type (`font = body`) and margins: 3 across in 2 rows, 66 px covers; 3 in
3 rows, 30 px; 4 in 3 rows with `tile_name = no`, 58 px; 2 across in 2 rows with `tile_name = no`,
94 px. A cover
has the theme's corners (round, or square) and an album without one is a plain square in
`surface`. The name is the album's title (its artist isn't shown), in `font` and `color`
(`selected_color` on the selected one), cut with "…" and scrolling when selected, or on two lines
with `tile_wrap = yes`.

With `tile_name = no` no name shows at all, the selected album's neither: the header still says
which list it is, and the album's name is its first row's title once it is opened. Choose it for
covers you know by sight.

The wheel goes from album to album in reading order and the screen moves a row at a time, with
the scroll bar at the right; the cover flow (Settings → Interface → Cover flow), when it is on,
is shown in its place, and a list with no albums says so as rows do. `[selection]`, the boxes and
pictures in every tile and their states (`selected`, `current`: the album playing, with its dot
or `mark_image` in the tile's corner and `mark_edge`'s line; `odd`; `opens_more`, every album),
`[scrollbar]` and `[screen]`'s `bg` and `image` are as on Home's tiles. `cover` (the rows'
covers' size) is not used with a grid and is warned of; `number` and `detail` are not used.

Thousands of albums stay quick: only the tiles a screen shows are made (16 at most), and only
their covers are read, at the tile's size, once; while the wheel spins fast a cover not read yet
is its plain square, read as soon as the wheel rests. Memory: the covers of a screen and of two
rows more are kept while a list of albums is open, given back on leaving them (3 across in 2
rows, 66 px: 157 KB with round corners, 105 KB square; at most, 2 across in 2 rows with the
covers alone and no margins, about 230 KB), and a 37 KB picture to read them into. Not in the
600 KB of pictures.

#### Icons of your own (`[icon_images]`)

Any list's layout (`home.layout`, `list.layout`, `albums.layout` ...) may give Fathom's icons
pictures of the theme's: a line `name = file.png` for each icon, the names below. Where that
layout draws the icon (a Home row or tile, Search's typing row, Radio's "Find stations", a
smart playlist's row), your picture shows in its place; icons you don't name stay Fathom's.

```ini
[layout]
format = 1

[list]
rows = 6

[icon_images]
tint = no                  ; yes: drawn in the icons' colour (icon_color, selected_color, its row states),
                           ;   keeping its transparency: a white or black shape takes the theme's colours
albums = icons/disc.png
artists = icons/mic.png
songs = icons/note.png
settings = icons/gear.png
```

A picture is drawn at its own size (it is never scaled), in the middle of the icon's place:

- **In a row**, the icon's column is as wide as your widest picture (Fathom's icons take 22 px),
  so the names stay in line. A picture at most 48 px wide and as high as the row; a larger one is
  left out (warned of), and Fathom's icon shows.
- **On a tiled Home**, in the middle of where the tile's icon goes. The icon's room is what the
  tile leaves above its name (and no more than `tile_icon` and 72 px); a picture larger than that
  room is left out (warned of when it is larger than the tile allows even without its name), and
  Fathom's icon shows.

`tint = no` (the default) draws the pictures as they are, in their colours, on the selected row
too: make them to read on both the rows' background and the selection's. With `tint = yes`
each is drawn in one colour, as Fathom's own icons are, so a single white picture serves on
every row. A name that is not one of these is warned of ("not an icon") and left out. Each
picture counts in the 600 KB, once however many layouts name it. `[icons]` in theme.ini is
still the header's nine.

<!-- names:icons -->
| Name | The icon of |
|---|---|
| `now_playing` | Home's Now playing. |
| `shuffle` | Home's Shuffle all songs. |
| `search` | Home's Search; Search's typing row; Find stations and Find podcasts, first in Radio and Podcasts. |
| `albums` | Home's Albums; an album Search finds. |
| `artists` | Home's Artists; an artist Search finds. |
| `album_artists` | Home's Album artists. |
| `songs` | Home's Songs; a song Search finds. |
| `playlists` | Home's Playlists; each of your own playlists in Playlists. |
| `favourites` | Home's Favourites. |
| `recent` | Home's Recently added. |
| `history` | Home's History. |
| `radio` | Home's Radio; a station in Radio without a picture of its own. |
| `settings` | Home's Settings. |
| `genres` | Home's Genres. |
| `composers` | Home's Composers. |
| `years` | Home's Years. |
| `folders` | Home's Folders. |
| `podcasts` | Home's Podcasts; a show in Podcasts without a picture of its own. |
| `shuffle_albums` | Home's Shuffle all albums. |
| `update` | Home's Update available! and Get language packs, while one is offered. |
| `smart_playlist` | A smart playlist in Playlists (Most played, Recently played ...). |
| `moving` | Settings > Interface > Home screen items: the item being moved. |
<!-- /names -->

#### A pane beside Home's rows (`[pane]`)

`home.layout` may give Home a pane, as a classic click-wheel player has: the rows at one side, and
at the other a picture of the cover of what plays, or of the selected item's icon, with a line
under it. Leave the rows room with `margin_left` or `margin_right` (up to 240 px each).

```ini
[layout]
format = 1

[list]
rows = 7
gap = 0
margin_left = 0
margin_right = 152         ; the rows end at 168 px: the pane's room

[selection]
style = bar                ; a bar runs from the screen's edge to the pane, not under it

[pane]
x = 168                    ; its place in Home's 320 x 212 (the area), px (all four needed)
y = 0
w = 152
h = 212
show = playing             ; playing: the cover of what plays (a song's album's, an episode's show's, a
                           ;   station's logo), the selected item's icon when nothing plays or it has none;
                           ;   selected: always the selected item's icon
size = 120                 ; optional: the picture's px, 34 to 200 (as large as the pane holds if left out)
bg = surface               ; optional: the pane's colour (none: the list's background shows)
border = 1                 ; optional: px, 0 to 8
border_color = text_muted  ;   (surface)
radius = 6                 ; optional: its corners, and the cover's (square unless the theme's corners are round)
name = yes                 ; optional: a line under the picture: the song's title under its cover, else the
                           ;   selected item's name
font = meta                ;   in this size (body)
color = text               ;   and colour (text)
```

The picture and its name sit together in the middle of the pane, 4 px (and the border) kept at its
edges: a square as large as the pane holds less the name's line, up to 200 px, or `size`. The
item's icon is the layout's own picture for it (`[icon_images]`), drawn a whole number of times its
size, up to two thirds of the picture's room (a 20 px icon 4 times in a 120 px pane: softer than a
picture made that size), or Fathom's, large. The pane's place must hold a picture of at least 34 px.

The pane is drawn over the rows' boxes and pictures, so lines between rows (a `[box]` 320 px wide)
end under it. The scroll bar moves to the pane's left when the pane is at the right. A tiled
Home has no pane (`tiles` with `[pane]` is a mistake), nor does any other list. Warned of: a pane
that reaches outside Home's 320 x 212 (the area the header leaves), over the rows (between the margins), or into `bottom`'s room
(the footer's lines); a `size` larger than the pane holds (it is drawn smaller); a name's text under
15 px or under 4.5:1 on the pane's colour. In every list, margins that leave the rows under 100 px
are warned of (under 40, a mistake).

The cover is read once a song, at the pane's size: up to 200 x 200 px take 80 KB while Home shows
(a 120 px picture, 29 KB), given back when another screen shows.

### Pictures

PNG files in the theme's folder, none larger than the screen (320 x 240), each file at most
512 KB. The player has little memory: a picture takes 2 bytes a pixel once read, 3 with
transparency, and all of a theme's pictures together may take at most **600 KB** (a full-screen
background for Now Playing, without transparency, is about 130 KB). Over that, none of the theme's layouts is used.
Only the pictures of layouts that are used count (a layout refused for another reason adds
nothing), and `heart.png` when Now Playing is Fathom's own. Name pictures with `/` between
folders (`art/glow.png`; not `\` or `:`).

### Limits

A layout file is 16 KB at most, with at most 48 elements (4 of them progress bars, one a
cover, one a backdrop) and 6 text sizes of its own in px; its words, calls and file names together take
3,072 bytes at most. A text, once its calls are filled in, is cut at about 400 bytes (a
little under 400 letters in English, fewer in other scripts). A theme's layouts use at most 24
text sizes of their own together (a size in both faces is two) and 600 KB of pictures.
Nothing is shaded or lit on the player but a gradient, a cover's hard shadow and the backdrop's
blur and dim: a glow, a soft shadow or a dial's face is a picture you make beforehand. Use only pictures you made or may share.

### What a layout is warned about

It still loads, with "warning" in the theme list: text under 15 px; text under 4.5:1 contrast
on what is behind it (its own `bg`, or the screen's when that is a colour; with a gradient,
its worse end; not measured over a picture or a backdrop); an element that
reaches outside the screen (or, in a list, outside its row's cell; on a tiled Home, its tile);
a list's text larger than its rows (or tiles); a tiled Home's `font`, in px, that leaves no room
for an icon over the name (the albums' grid: for a cover); `cover` with the albums' grid; an `[icon_images]` name that isn't an icon, or a picture larger than
its place; a `[pane]` outside Home, over its rows or the footer's room, or with a `size` it doesn't hold;
rows under 100 px between the margins; a selection whose text is under 7:1 on it; a list's `cover` in rows
too low for any cover; `cover` or `number = yes` in a list that has none (Home, Settings; no
covers for artists, no numbers in Radio and Podcasts); a Now Playing that hides
the header and shows nothing of the battery.

## Checking a theme on a computer

With Python 3 and nothing else (the file is in the theme kit, `fathom-theme-kit-VERSION.zip`
beside each [release](https://github.com/raparc0r/fathom-h2/releases/latest)'s download, and in Fathom's source, `tools/themes/`):

```bash
python3 fathom_theme_check.py "path/to/My Theme"
```

It reports errors and warnings as the player would, with the line of each mistake, the contrast
ratios and what the pictures take of the 600 KB. If you build Fathom, `build/theme-check
"path/to/My Theme"` says the same. It also measures the layouts' texts as its mock-up lays
them out, in each of its pictures, and warns (`fit:`) of a fixed word cut short by its box,
letters taller than their box, a text running off the screen and two texts on each other:
the player draws those as they are, so the checker alone says it. A text drawn again under
itself as a shadow or an outline is not "on each other": two texts with the same `text` (the
same words and calls, and the same in each state) whose letters are no more than 3 px apart
across and down.

To see the theme without a player, the same file draws a mock-up:

```bash
python3 fathom_theme_check.py --mockup out "path/to/My Theme"
```

`out/My Theme.svg` opens in any browser: Home, three lists and Now Playing in six states
(playing, paused, seeking, Next held on a long song, the radio, nothing playing). It is
a sketch: places, sizes, colours and pictures are the theme's, the songs and covers made up.
Albums' covers are plain squares in the theme's `surface`, at the layout's `cover` size. The text is in Fathom's fonts when the checker finds them: in a `fonts/` folder next to it (as in
the theme kit) or in Fathom's source; `--fonts` names another folder (`fathom/assets/fonts` on
the card). Without them it is drawn in your computer's font, made as wide as the player's.

To see the theme, build Fathom's simulator, put the theme in `build/sim-data/themes/` and run
`build/sim/fathom-sim`, then Settings → Interface → Theme, or `T` to cycle themes.
`fathom-sim --theme-shots DIR` writes pictures of each of your themes, and of Fathom's folder themes (Hifi system, Nocturne, Shell, Side B):
Home, several lists, and Now Playing paused, playing, seeking, on the radio and with a podcast
(`--themes FOLDER` looks for the themes in another folder, and draws those alone).

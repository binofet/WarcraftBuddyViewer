# WarcraftBuddyViewer

`wb-view` shows a World of Warcraft 3.3.5a client on this machine what a WarcraftBuddy character sees, live or from a
recording. To the client it is a login server and a world server. It passes on the packets that the character's own
client was sent, each at its own time, and draws the character's own steps, which no server packet repeats.

It listens on loopback addresses only. What the client wants to do in the world goes nowhere.

## Build

Linux, CMake, a C++20 compiler, OpenSSL and zlib.

    cmake -S . -B build && make -C build && build/view_test

## Run

    wb-view --observation-only --buddy-rpc-port N --buddy-session ID --buddy-guid N --buddy-name NAME
            [--buddy-gender male|female] [--listen-ip 127.x.x.x] [--auth-port 3724] [--world-port 18085]
            [--viewer-watch-fd N] [--trace] [--keep-open] [--hold]

The source answers `session.describe`, `buddy-world.snapshot` and `buddy-world.packets` over HTTP on loopback. A source
that has none of the server's packets is refused at once. The program ends with 1 when the source, the session, the map
or the client goes, and with 2 when it is called wrongly.

Standard output and error hold only lines the recorder knows. Everything else is in the notes: `$WB_VIEW_NOTES`, or
`~/.local/state/wb-view/notes.log`.

## Another character in the same client

A line on standard input asks for it. `name` and `gender` may be left out; then those of the call stand.

    {"next": {"port": N, "characterGuid": "...", "sessionId": "...", "name": "...", "gender": "male"}}

Every order gets one answer on standard error, `Next character NAME accepted` or `Next character NAME refused: REASON`.
The old one plays on until the new source has shown whom it was asked for, and after a refusal. If the old source ends
meanwhile, the client is kept until the answer is there. A second order takes the place of one not answered yet.

After a yes comes `Left NAME`: the client has everything of the old one's, and nothing more follows. It is then logged
out to its character list. Somebody has to choose the character there, as at the start, and the lines are those of the
start without the login. If the new source goes before its character is on screen, the line is
`Next character NAME lost: REASON`, and the program ends with 1.

`"way": "transfer"` does it without the list, in a fraction of the time: to the client it is a journey to another map.
It then keeps what it learned at its login, and the add-on in [client/WarcraftBuddySwitch](client/WarcraftBuddySwitch)
puts right what of that can be seen: the name, the side, the group number, the damage meter, the chat, the bars. What
stays the first one's: the tabs of the spell book, and what `UnitName`, `UnitClass`, `UnitRace` and `UnitFactionGroup`
say of the player to other add-ons. The two ways may follow each other in any order; `"way": "logout"` is the default.

### Holding the client between two characters

With `--hold`, once somebody has been on screen, the end of the source is not the end of the program. It says
`Holding: REASON`, keeps the client connected with its last picture, standing still, and waits for an order, for as long
as it takes. An order that is refused, or whose character is lost on the way, leads back there, each time with that line.
The same character may come again, with another session or on another map.

A client that is not in the world then, at its character list or on a loading screen, can only be brought on by way of
the list: `"way": "transfer"` is refused. If the character it chose there has gone, it shows "Login failed", and a press
of Return clears that. The program still ends with 1 when the client goes, or when standard input is closed, for then
nobody can order.

With the add-on every entry, by either way, ends with the line `Client shows NAME`, which the client itself has sent.

### Questions on screen

Whoever is watched answers elsewhere, and the client closes a question only at a click or when its time is up. The viewer
closes an invitation to a group once the group is there, and a summons once the journey is made: for those there is a
packet. For being raised and a duel there is none, and what was answered to a ready check no client is told. The add-on in
[client/WarcraftBuddyAnswers](client/WarcraftBuddyAnswers) closes the first two and does not open the third. It needs nothing else, so any client may have it.

## Tables of your own

The client asks about items and creatures that no packet has explained. The answers are not part of this repository.
[src/templates.h](src/templates.h) says where they are looked for and how they are laid out. Without them a take goes
on; some names and loot lines are then missing.

`tools/make_tables.py` makes them: items, creatures and objects from AzerothCore's published world tables, the names of maps from
your client's `Map.dbc`, and the zone of each from its `AreaTable.dbc`.

    tools/make_tables.py ~/.local/share/wb-view --world azerothcore/data/sql/base/db_world --client DIR

## Tests

- `build/view_test`: the parts by themselves, with made-up data.
- `tests/switch_test.py`: another character in the same client, with a made-up client and made-up sources.
- `tests/compare.py`: one recording through two viewer programs, every packet their clients get beside each other.
- `tests/take.sh`: one off-air take with the real client.

Recordings can hold private talk. None belongs here.

## Where it comes from

It replaces `observer-replay` of agent-wow. Its movement, login and answers follow that program in substance, under the
MIT licence in [LICENSE-agent-wow.txt](LICENSE-agent-wow.txt).

## gpu/: a game client without a screen

The graphics part that goes with the viewer: a Direct3D 9 shim that lets a client draw without a window on a screen, at
`WB_OFFSCREEN_FPS` pictures a second (30 unless set), and a Vulkan layer that takes the finished picture on the card.
`make -C gpu test` builds both and runs the tests that need no card, no Wine and no game client. It was written for
[agent-wow](https://github.com/binofet/agent-wow) and moved here; its licence is in `LICENSE-agent-wow.txt`, those of the
parts it uses are named in `gpu/third_party.json`.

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
            [--viewer-watch-fd N] [--trace] [--keep-open]

The source answers `session.describe`, `buddy-world.snapshot` and `buddy-world.packets` over HTTP on loopback. A source
that has none of the server's packets is refused at once. The program ends with 1 when the source, the session, the map
or the client goes, and with 2 when it is called wrongly.

Standard output and error hold only lines the recorder knows. Everything else is in the notes: `$WB_VIEW_NOTES`, or
`~/.local/state/wb-view/notes.log`.

## Tables of your own

The client asks about items and creatures that no packet has explained. The answers are not part of this repository.
[src/templates.h](src/templates.h) says where they are looked for and how they are laid out. Without them a take goes
on; some names and loot lines are then missing.

`tools/make_items.py` makes the items from AzerothCore's `item_template.sql`. There is no tool here yet for creatures
and maps.

## Tests

- `build/view_test`: the parts by themselves, with made-up data.
- `tests/compare.py`: one recording through two viewer programs, every packet their clients get beside each other.
- `tests/take.sh`: one off-air take with the real client.

Recordings can hold private talk. None belongs here.

## Where it comes from

It replaces `observer-replay` of agent-wow. Its movement, login and answers follow that program in substance, under the
MIT licence in [LICENSE-agent-wow.txt](LICENSE-agent-wow.txt).

# Anti-Stuck

Guild Wars shows your character where your game client predicts it, not where the game server has it. Usually the two agree. When you run through enemies, they can drift apart: the server blocks you on a body your client let you through (or the other way round), and you keep running on your screen while enemies attack the spot the server has you at. Eventually the client snaps you back. That's a "stuck".

## What it does

- **Shows the server position.** A ring on the ground marks where the server has your character, with a line to where your screen shows you. It appears only when the two are at least a set distance apart (default 100 units, adjustable down to 0). Colour: green below 40 units, yellow below 100, red from 100. Turn it off with the plugin's "Visible" checkbox in the toolbox plugin list.
- **`/resync`** moves your character to where the server has it, the same thing the game does when it snaps you back. To use it from a key, bind `/resync` with a GWToolbox chat hotkey or an SST script.
- **Automatic resync** (off by default): resyncs whenever the server position stays at least a set distance away (default 150 units, minimum 75) for a quarter of a second, at most once per second.
- **Settings backups** like the other speedrun plugins: `/restore anti-stuck` (or `/restore antistuck`) brings back earlier settings.

A resync only changes what your game client shows. Nothing is sent to the server, which had you there all along.

## How it works

- The game keeps its own copy of where the server has each character, updated from the server's movement messages. The plugin reads it for your character and extrapolates it to the current moment. Recordings from two clients and the snap-backs in them confirmed it: the game always snapped you to within a few units of this position, and melee attacks only ever started within reach of it.
- `/resync` calls the game's own resync routine (found by byte pattern; the plugin reports in chat at load if a game update moved it). That routine only keeps you moving if the game's two movement clocks allow it, so the plugin waits up to half a second for them; usually that takes a frame or two.

## Debug builds

Debug builds add a window with the distance, a "Resync now" button and a recorder for studying desyncs: `/stuckrec [start|stop|mark [note]]` writes everything the client knows about your position, nearby agents and the packets exchanged with the server to `<plugins folder>/StuckRecordings/<date>_<time>_<process id>.gwrec`. **Recordings contain chat**, including whispers and player names; only share them with people you'd show your chat to.

`python read_recording.py <file.gwrec> [--csv <folder>] [--jump <units>] [--offset <units>]` summarises a recording: marks, jumps of your own position (server teleports and unexplained snap-backs), stretches where the server position was far from you, and packet counts. `--csv` writes `own.csv`, `agents.csv`, `server_packets.csv`, `client_packets.csv` and `marks.csv`.

File format: little-endian; a 16-byte header (`GWSTUCK\0`, format version, header size), then records of `u16 kind, u16 reserved, u32 size` followed by `size` bytes. Timestamps are `QueryPerformanceCounter` values; the Session record holds the counter frequency, the counter and the UTC time at the start. `read_recording.py` is the reference for each record's layout.

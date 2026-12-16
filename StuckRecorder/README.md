# StuckRecorder

Records what the game client knows about your position, the agents around you, and the packets exchanged with the server. The recordings are for studying position desyncs ("stucks"): the server has you somewhere other than where your client shows you, until the client snaps back.

## Using it

- Open the StuckRecorder window and press **Start recording**, or type `/stuckrec`. Press **Stop** (or `/stuckrec` again) when done.
- **Mark** (button, hotkey, or `/stuckrec mark [note]`) puts a timestamped mark in the recording, e.g. the moment you notice you're stuck.
- Hotkeys for start/stop and mark can be set in the plugin settings.
- Recordings are saved to `<plugins folder>/StuckRecordings/<date>_<time>_<process id>.gwrec`. "Open recordings folder" in the window opens it.
- About 10 MB per minute in combat. Recording while two clients run on the same PC works; the timestamps of both recordings share one clock.

## What is recorded

- Up to 60 times a second: map, instance time, your target, and your own character's full agent data and movement record.
- 20 times a second: position, movement, rotation, health, state, weapon and model of every living agent in compass range.
- 4 times a second: the movement record of every agent within spirit range.
- Every packet the server sends, in full.
- Every packet your client sends to the game server (moving, interacting, using skills, chat, ...), in full.
- Your key presses for game controls (not while typing in chat), target changes and world actions such as interacting with an agent.

**Recordings contain chat**: what you write and what you receive, including whispers, guild and alliance chat, and the names of the players involved. Only share them with people you'd show your chat to, and tell anyone whose recordings you collect.

## Reading a recording

```
python read_recording.py <file.gwrec> [--csv <folder>] [--jump <units>]
```

prints a summary: start time, duration, marks, jumps of your own position that your movement doesn't explain (the snap-backs), and the packet and message counts. `--csv` writes `own.csv`, `agents.csv`, `server_packets.csv`, `client_packets.csv` and `marks.csv`.

## File format

Little-endian. A 16-byte header (`GWSTUCK\0`, format version, header size), then records of `u16 kind, u16 reserved, u32 size` followed by `size` bytes. Timestamps are `QueryPerformanceCounter` values; the Session record holds the counter frequency, the counter and the UTC time at the start. `read_recording.py` is the reference for every record's layout.

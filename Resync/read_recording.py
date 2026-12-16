import argparse
import collections
import csv
import datetime
import math
import pathlib
import struct
import sys

KINDS = {
    1: "Session",
    2: "Templates",
    3: "Frame",
    4: "OwnAgent",
    5: "OwnMovement",
    6: "Agents",
    7: "Movements",
    8: "ServerPacket",
    9: "ServerPacketHeader",
    10: "ClientPacket",
    11: "UiMessage",
    12: "Mark",
    13: "End",
    14: "Estimate",
    15: "Clocks",
    16: "OwnPrediction",
}
ESTIMATE = struct.Struct("<fffI")

SESSION = struct.Struct("<qqQIIIIII16s")
FRAME = struct.Struct("<qIIIIIIII")
AGENT_STATE = struct.Struct("<IIIIIIIIHHHHBBBBffffIffffffff")
assert AGENT_STATE.size == 96
AGENT_STATE_FIELDS = (
    "agent_id type type_map model_state effects login_number animation_code animation_id "
    "player_number agent_model_type weapon_type skill allegiance primary secondary level "
    "hp x y z plane move_x move_y rotation width height animation_speed weapon_attack_speed attack_speed_modifier"
).split()
END = struct.Struct("<qQIIII")
OWN_POSITION = struct.Struct("<ff")
OWN_POSITION_OFFSET = 0x74
OWN_Z_OFFSET = 0x30
OWN_VELOCITY_OFFSET = 0xA0
OWN_ROTATION_OFFSET = 0x4C
FILETIME_EPOCH = datetime.datetime(1601, 1, 1, tzinfo=datetime.timezone.utc)
UPDATE_POSITION = 0x2C


def read_records(path):
    data = pathlib.Path(path).read_bytes()
    if data[:8] != b"GWSTUCK\0":
        raise ValueError(f"{path} is not a stuck recording")
    version, header_size = struct.unpack_from("<II", data, 8)
    offset = header_size
    while offset + 8 <= len(data):
        kind, _, size = struct.unpack_from("<HHI", data, offset)
        offset += 8
        if offset + size > len(data):
            break
        yield kind, data[offset:offset + size]
        offset += size


class Recording:
    def __init__(self, path):
        self.path = pathlib.Path(path)
        self.session = None
        self.templates = {}
        self.frames = []
        self.own = []
        self.own_movement = []
        self.agents = []
        self.movements = []
        self.server_packets = []
        self.server_headers = []
        self.client_packets = []
        self.ui_messages = []
        self.marks = []
        self.estimates = []
        self.clocks = {}
        self.own_prediction = []
        self.end = None
        self.counts = collections.Counter()
        frame = None
        for kind, payload in read_records(path):
            self.counts[KINDS.get(kind, kind)] += 1
            if kind == 1:
                values = SESSION.unpack_from(payload)
                self.session = dict(zip(
                    "qpc_frequency qpc_start utc_start process_id gw_build own_agent_bytes movement_bytes agent_state_bytes captures".split(),
                    values[:9]))
                self.session["plugin_version"] = values[9].split(b"\0")[0].decode()
            elif kind == 2:
                self.read_templates(payload)
            elif kind == 3:
                values = FRAME.unpack_from(payload)
                frame = dict(zip("qpc instance_time map_id instance_type controlled_agent_id target_id observing_id is_typing".split(), values[:8]))
                frame["t"] = self.seconds(frame["qpc"])
                self.frames.append(frame)
            elif kind == 4:
                agent_id = struct.unpack_from("<I", payload)[0]
                self.own.append((frame, agent_id, payload[4:]))
            elif kind == 5:
                agent_id = struct.unpack_from("<I", payload)[0]
                self.own_movement.append((frame, agent_id, payload[4:]))
            elif kind == 6:
                count = struct.unpack_from("<I", payload)[0]
                states = [dict(zip(AGENT_STATE_FIELDS, AGENT_STATE.unpack_from(payload, 4 + i * AGENT_STATE.size))) for i in range(count)]
                self.agents.append((frame, states))
            elif kind == 7:
                count = struct.unpack_from("<I", payload)[0]
                size = self.session["movement_bytes"]
                records = {}
                for i in range(count):
                    start = 4 + i * (4 + size)
                    records[struct.unpack_from("<I", payload, start)[0]] = payload[start + 4:start + 4 + size]
                self.movements.append((frame, records))
            elif kind == 8:
                qpc, header = struct.unpack_from("<qI", payload)
                self.server_packets.append((self.seconds(qpc), header, payload[8:]))
            elif kind == 9:
                qpc, header = struct.unpack_from("<qI", payload)
                self.server_headers.append((self.seconds(qpc), header))
            elif kind == 10:
                qpc, size = struct.unpack_from("<qI", payload)
                self.client_packets.append((self.seconds(qpc), size, payload[12:]))
            elif kind == 11:
                qpc, message, wparam = struct.unpack_from("<qII", payload)
                self.ui_messages.append((self.seconds(qpc), message, wparam, payload[16:]))
            elif kind == 12:
                qpc, index = struct.unpack_from("<qI", payload)
                self.marks.append((self.seconds(qpc), index, payload[12:].decode("utf-8", "replace")))
            elif kind == 13:
                self.end = dict(zip("qpc utc_end server_packets client_packets marks".split(), END.unpack_from(payload)[:5]))
            elif kind == 14:
                x, y, offset, flags = ESTIMATE.unpack_from(payload)
                if flags & 1:
                    self.estimates.append((frame, x, y, offset, bool(flags & 2)))
            elif kind == 15:
                self.clocks[id(frame)] = struct.unpack_from("<II", payload)
            elif kind == 16:
                agent_id = struct.unpack_from("<I", payload)[0]
                self.own_prediction.append((frame, agent_id, payload[4:]))

    def read_templates(self, payload):
        offset = 0
        while offset + 8 <= len(payload):
            header, count = struct.unpack_from("<II", payload, offset)
            offset += 8
            self.templates[header] = list(struct.unpack_from(f"<{count}I", payload, offset))
            offset += 4 * count

    def seconds(self, qpc):
        return (qpc - self.session["qpc_start"]) / self.session["qpc_frequency"]

    def wall_clock(self, seconds):
        start = FILETIME_EPOCH + datetime.timedelta(microseconds=self.session["utc_start"] / 10)
        return (start + datetime.timedelta(seconds=seconds)).astimezone()

    def own_track(self):
        for frame, agent_id, raw in self.own:
            x, y = OWN_POSITION.unpack_from(raw, OWN_POSITION_OFFSET)
            z = struct.unpack_from("<f", raw, OWN_Z_OFFSET)[0]
            vx, vy = OWN_POSITION.unpack_from(raw, OWN_VELOCITY_OFFSET)
            rotation = struct.unpack_from("<f", raw, OWN_ROTATION_OFFSET)[0]
            yield frame, agent_id, x, y, z, vx, vy, rotation

    def offset_stretches(self, threshold, gap=0.5):
        stretch = None
        for frame, x, y, offset, moving in self.estimates:
            if offset > threshold:
                if stretch and frame["t"] - stretch[1] <= gap:
                    stretch = (stretch[0], frame["t"], max(stretch[2], offset))
                else:
                    if stretch:
                        yield stretch
                    stretch = (frame["t"], frame["t"], offset)
        if stretch:
            yield stretch

    def position_updates(self, agent_id):
        return [t for t, header, raw in self.server_packets if header == UPDATE_POSITION and struct.unpack_from("<I", raw, 4)[0] == agent_id]

    def jumps(self, threshold):
        previous = None
        updates = {}
        for frame, agent_id, x, y, z, vx, vy, rotation in self.own_track():
            if previous and previous[0]["map_id"] == frame["map_id"] and previous[1] == agent_id:
                dt = frame["t"] - previous[0]["t"]
                distance = math.hypot(x - previous[2], y - previous[3])
                expected = math.hypot(vx, vy) * dt
                if distance - expected > threshold:
                    times = updates.setdefault(agent_id, self.position_updates(agent_id))
                    teleported = any(previous[0]["t"] - 0.1 <= t <= frame["t"] for t in times)
                    yield frame["t"], previous[2], previous[3], x, y, distance, expected, teleported
            previous = (frame, agent_id, x, y)


def print_summary(recording, jump_threshold, offset_threshold):
    session = recording.session
    duration = recording.frames[-1]["t"] if recording.frames else 0
    print(f"File:      {recording.path.name}")
    print(f"Started:   {recording.wall_clock(0):%Y-%m-%d %H:%M:%S.%f %Z}")
    print(f"Duration:  {duration:.1f} s, {len(recording.frames)} frames ({len(recording.frames) / max(duration, 1e-9):.0f}/s)")
    print(f"Process:   {session['process_id']}, Gw.exe build {session['gw_build']:#x}, plugin {session['plugin_version']}")
    print(f"Captures:  server packets {'yes' if session['captures'] & 1 else 'NO'}, client packets {'yes' if session['captures'] & 2 else 'NO'}")
    print(f"Complete:  {'yes' if recording.end else 'no (the game closed or crashed while recording)'}")
    print(f"Maps:      {sorted({frame['map_id'] for frame in recording.frames})}")
    print("Records:   " + ", ".join(f"{name} {count}" for name, count in recording.counts.most_common()))
    print()
    print("Marks:")
    for t, index, note in recording.marks:
        print(f"  {index:3}  {t:9.3f} s  {recording.wall_clock(t):%H:%M:%S.%f}  {note}")
    print()
    print(f"Own position jumps of more than {jump_threshold:g} units beyond the client's own movement:")
    for t, x0, y0, x1, y1, distance, expected, teleported in recording.jumps(jump_threshold):
        cause = "server moved you (skill or teleport)" if teleported else "UNEXPLAINED"
        print(f"  {t:9.3f} s  {recording.wall_clock(t):%H:%M:%S.%f}  ({x0:8.1f}, {y0:8.1f}) -> ({x1:8.1f}, {y1:8.1f})  {distance:6.1f} units (movement explains {expected:5.1f})  {cause}")
    print()
    if recording.estimates:
        print(f"Stretches where the estimated server position was more than {offset_threshold:g} units from you:")
        for start, end, largest in recording.offset_stretches(offset_threshold):
            print(f"  {start:9.3f} - {end:9.3f} s  {recording.wall_clock(start):%H:%M:%S}  ({end - start:5.1f} s, up to {largest:6.1f} units)")
        print()
    with_content = collections.Counter(header for _, header, _ in recording.server_packets)
    headers = with_content + collections.Counter(header for _, header in recording.server_headers)
    print("Server packets by header (most frequent):")
    for header, count in headers.most_common(25):
        print(f"  {header:#06x}  {count:7}  {'content' if header in with_content else 'header only'}")
    print()
    opcodes = collections.Counter(struct.unpack_from("<I", raw)[0] for _, _, raw in recording.client_packets if len(raw) >= 4)
    print("Client packets by opcode:")
    for opcode, count in opcodes.most_common(25):
        print(f"  {opcode:#06x}  {count:7}")
    print()
    messages = collections.Counter(message for _, message, _, _ in recording.ui_messages)
    print("UI messages:")
    for message, count in messages.most_common():
        print(f"  {message:#010x}  {count:7}")


def write_csvs(recording, folder):
    folder = pathlib.Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    estimates = {id(frame): (x, y, offset) for frame, x, y, offset, moving in recording.estimates}
    with open(folder / "own.csv", "w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["t", "wall_clock", "instance_time", "map_id", "agent_id", "target_id", "x", "y", "z", "move_x", "move_y", "rotation", "server_x", "server_y", "server_offset", "server_mirror_clock", "prediction_clock"])
        for frame, agent_id, x, y, z, vx, vy, rotation in recording.own_track():
            server = estimates.get(id(frame), ("", "", ""))
            clocks = recording.clocks.get(id(frame), ("", ""))
            writer.writerow([f"{frame['t']:.4f}", recording.wall_clock(frame["t"]).isoformat(), frame["instance_time"], frame["map_id"], agent_id, frame["target_id"], x, y, z, vx, vy, rotation, *server, *clocks])
    with open(folder / "agents.csv", "w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["t"] + AGENT_STATE_FIELDS)
        for frame, states in recording.agents:
            for state in states:
                writer.writerow([f"{frame['t']:.4f}"] + [state[field] for field in AGENT_STATE_FIELDS])
    with open(folder / "server_packets.csv", "w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["t", "header", "dwords"])
        for t, header, raw in recording.server_packets:
            dwords = struct.unpack_from(f"<{len(raw) // 4}I", raw)
            writer.writerow([f"{t:.4f}", f"{header:#x}", " ".join(f"{value:08x}" for value in dwords[1:])])
    with open(folder / "client_packets.csv", "w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["t", "size", "dwords"])
        for t, size, raw in recording.client_packets:
            dwords = struct.unpack_from(f"<{len(raw) // 4}I", raw)
            writer.writerow([f"{t:.4f}", size, " ".join(f"{value:08x}" for value in dwords)])
    with open(folder / "marks.csv", "w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["t", "wall_clock", "index", "note"])
        for t, index, note in recording.marks:
            writer.writerow([f"{t:.4f}", recording.wall_clock(t).isoformat(), index, note])


def main():
    parser = argparse.ArgumentParser(description="Summarise a StuckRecorder recording (.gwrec).")
    parser.add_argument("recordings", nargs="+")
    parser.add_argument("--jump", type=float, default=60.0, help="report own position jumps larger than this many units beyond the movement speed")
    parser.add_argument("--offset", type=float, default=100.0, help="report stretches where the estimated server position was more than this many units from you")
    parser.add_argument("--csv", help="write CSV files for each recording into this folder")
    args = parser.parse_args()
    for path in args.recordings:
        recording = Recording(path)
        print_summary(recording, args.jump, args.offset)
        if args.csv:
            write_csvs(recording, pathlib.Path(args.csv) / recording.path.stem)
        print()
    return 0


if __name__ == "__main__":
    sys.exit(main())

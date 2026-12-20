"""Summarise AgentSnapshot .jsonl files: which agent ids each snapshot knew, the holes between them, and what later filled them.

    python read_snapshots.py <file.jsonl or folder> ...
"""
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path

# The chamber's three models showed up 50 above the ids GWCA names (capture of 2026-12-20), so both are known here.
NIGHTMARES = (2318, 2368)
MODEL_NAMES = {2318: "Dying Nightmare", 2338: "Grasping Darkness", 2339: "Bladed Aatxe", 2368: "Dying Nightmare", 2388: "Grasping Darkness",
               2389: "Bladed Aatxe", 2392: "Skeleton of Dhuum", 2393: "Skeleton of Dhuum"}
MODEL_CODES = {2318: "N", 2338: "G", 2339: "A", 2368: "N", 2388: "G", 2389: "A", 2392: "S", 2393: "S"}
NPC_KIND = 0x20000000
PLAYER_KIND = 0x30000000
KIND_MASK = 0xF0000000
ROW = 100
CHAMBER = [(-2249, 4303), (-3970, 5941), (-1774, 12200), (400, 12900), (2000, 12900), (2699, 12446), (2092, 5843)]


def in_chamber(x, y):
    inside = False
    for (ax, ay), (bx, by) in zip(CHAMBER, CHAMBER[-1:] + CHAMBER[:-1]):
        if (ay > y) != (by > y) and x < (bx - ax) * (y - ay) / (by - ay) + ax:
            inside = not inside
    return inside


def code_for_type(agent_type):
    kind = agent_type & KIND_MASK
    if kind == NPC_KIND:
        return MODEL_CODES.get(agent_type & ~KIND_MASK, "n")
    if kind == PLAYER_KIND:
        return "P"
    return "o"


def code_for_agent(agent):
    if agent.get("kind") == "living":
        return "P" if agent["login_number"] else MODEL_CODES.get(agent["model"], "n")
    return {"gadget": "g", "item": "i"}.get(agent.get("kind"), "o")


def model_name(agent_type):
    kind = agent_type & KIND_MASK
    if kind == NPC_KIND:
        model = agent_type & ~KIND_MASK
        return MODEL_NAMES.get(model, f"npc {model}")
    return "player" if kind == PLAYER_KIND else f"type 0x{agent_type:X}"


def runs(ids):
    start = previous = None
    for agent_id in sorted(ids):
        if previous is not None and agent_id == previous + 1:
            previous = agent_id
            continue
        if start is not None:
            yield start, previous
        start = previous = agent_id
    if start is not None:
        yield start, previous


def strip(title, codes, last_id):
    print(f"  {title}")
    for row_start in range(0, last_id + 1, ROW):
        cells = "".join(codes.get(agent_id, ".") for agent_id in range(row_start, min(row_start + ROW, last_id + 1)))
        print(f"    {row_start:5} {' '.join(cells[i:i + 10] for i in range(0, len(cells), 10))}")


def read(path):
    records = []
    with open(path, encoding="utf-8") as lines:
        for line in lines:
            line = line.strip()
            if line:
                records.append(json.loads(line))
    return records


def overview(path):
    """One line per file: what had been seen by the decision snapshot above the first block of ids, and where the nightmares turned out to be."""
    records = read(path)
    first_add = {}
    for record in records:
        if record["type"] == "add":
            first_add.setdefault(record["id"], record)
    headers = [record for record in records if record["type"] == "snapshot"]
    decisions = [header for header in headers if header["label"].startswith("decision")] or [header for header in headers if header["trigger"] == "auto_settled"]
    if not decisions:
        return f"{path.name}: no decision snapshot"
    decision = decisions[-1]
    known = {agent_id: code_for_type(add["agent_type"]) for agent_id, add in first_add.items() if add["ms"] <= decision["ms"]}
    known.update({record["id"]: code_for_agent(record) for record in records if record["type"] == "agent" and record["snap"] == decision["snap"]})
    first_block_end = max((agent_id for agent_id in known if agent_id < 100 and all(other in known for other in range(agent_id - 3, agent_id))), default=0)
    upper = " ".join(f"{start}-{end}:{''.join(known[agent_id] for agent_id in range(start, end + 1))}" for start, end in runs(agent_id for agent_id in known if agent_id >= 100))
    nightmares = sorted(agent_id for agent_id, add in first_add.items() if add["agent_type"] ^ NPC_KIND in NIGHTMARES)
    counted = [agent_id for agent_id in nightmares if in_chamber(first_add[agent_id]["x"], first_add[agent_id]["y"])]
    elsewhere = [agent_id for agent_id in nightmares if agent_id not in counted]
    created = min((add["time"] for add in first_add.values() if add["time"]), default=0)
    with_map = [agent_id for agent_id in counted if first_add[agent_id]["time"] == created]
    counted_later = [agent_id for agent_id in counted if agent_id not in with_map]
    return (f"{path.name}  \"{decision['label']}\" at {decision['t'] / 1000:.0f}s  first block ends {first_block_end}  known above: {upper}"
            f"  ->  {len(counted)} chamber nightmares: created with the map {with_map}, spawned later {counted_later}; elsewhere {elsewhere}\n"
            f"    {guess(first_add, decision)}")


def guess(first_add, decision):
    """The rule for the nightmares created with the map: the id hole between the east group and the south skeletons, plus 1 or 2 hidden ones below."""
    seen = {agent_id: add for agent_id, add in first_add.items() if add["ms"] <= decision["ms"] and add["agent_type"] & KIND_MASK == NPC_KIND}
    created = min((add["time"] for add in seen.values() if add["time"]), default=0)
    skeletons = [agent_id for agent_id, add in seen.items() if add["agent_type"] ^ NPC_KIND == 2393 and add["time"] == created]
    if not skeletons:
        return "guess: the south skeletons had not been seen yet"
    below = [agent_id for agent_id, add in seen.items() if agent_id < min(skeletons) and add["time"] == created]
    hole = min(skeletons) - max(below) - 1
    known_at = max(first_add[agent_id]["t"] for agent_id in (max(below), min(skeletons))) / 1000
    return f"guess {hole + 1} or {hole + 2} created with the map: hole {max(below) + 1}-{min(skeletons) - 1} of {hole}, readable {known_at:.1f}s after load"


def report(path):
    records = read(path)
    print(f"=== {path.name}: {len(records)} records")

    adds = [record for record in records if record["type"] == "add"]
    first_add = {}
    for add in adds:
        first_add.setdefault(add["id"], add)
    final_code = {agent_id: code_for_type(add["agent_type"]) for agent_id, add in first_add.items()}
    for agent_id, add in first_add.items():
        if add["agent_type"] ^ NPC_KIND in NIGHTMARES and not in_chamber(add["x"], add["y"]):
            final_code[agent_id] = "x"

    snapshots = defaultdict(lambda: {"header": None, "agents": {}, "arrays": {}, "movement": defaultdict(dict), "summary": {}, "map_agent": {}, "agent_info": {}, "npc": {}})
    for record in records:
        if "snap" not in record:
            continue
        snapshot = snapshots[record["snap"]]
        kind = record["type"]
        if kind == "snapshot":
            snapshot["header"] = record
        elif kind == "array":
            snapshot["arrays"][record["name"]] = record
        elif kind == "agent":
            snapshot["agents"][record["id"]] = record
            final_code.setdefault(record["id"], code_for_agent(record))
        elif kind == "movement":
            snapshot["movement"][record["array"]][record["id"]] = record
        elif kind in ("summary", "map_agent", "agent_info", "npc"):
            snapshot[kind][record["id"]] = record

    by_model = Counter(model_name(add["agent_type"]) for add in first_add.values())
    print(f"  agents added over the instance: {len(first_add)} ids in {len(adds)} adds")
    for name, count in by_model.most_common():
        print(f"    {count:4}  {name}")
    nightmares = [add for add in first_add.values() if add["agent_type"] ^ NPC_KIND in NIGHTMARES]
    counted = [add for add in nightmares if in_chamber(add["x"], add["y"])]
    print(f"  Dying Nightmares in the chamber: {len(counted)}, elsewhere (not counted): {len(nightmares) - len(counted)}")
    for add in sorted(nightmares, key=lambda add: add["id"]):
        where = "chamber" if add in counted else "elsewhere"
        print(f"    id {add['id']:4}  first added at {add['t'] / 1000:7.1f}s  ({add['x']}, {add['y']})  {where}")
    print("  legend: A aatxe, G grasping, N nightmare in the chamber, x nightmare elsewhere, S skeleton, n other npc, P player, g gadget, i item, o other, . unknown")

    for number in sorted(snapshots):
        snapshot = snapshots[number]
        header = snapshot["header"]
        if not header:
            continue
        agents = snapshot["agents"]
        print()
        print(f"--- snapshot {number} {header['trigger']} \"{header['label']}\" at {header['t'] / 1000:.1f}s, player {header['player_id']} at ({header['x']}, {header['y']})")
        print("  arrays: " + ", ".join(f"{name} {array['size']}/{array['capacity']}" for name, array in snapshot["arrays"].items()))
        if not agents:
            continue
        last_id = max(agents)
        strip("known then:", {agent_id: code_for_agent(agent) for agent_id, agent in agents.items()}, last_id)
        strip("known by the end of the file:", final_code, max(last_id, max(final_code, default=0)))

        holes = [agent_id for agent_id in range(1, last_id) if agent_id not in agents]
        print(f"  holes below the highest known id {last_id}: {len(holes)} ids in {sum(1 for _ in runs(holes))} runs")
        for start, end in runs(holes):
            later = "".join(final_code.get(agent_id, ".") for agent_id in range(start, end + 1))
            print(f"    {start:4}-{end:<4} length {end - start + 1:3}  later: {later}")

        for name, known in [("movement", snapshot["movement"]["movement"]), ("movement_drawn", snapshot["movement"]["movement_drawn"]), ("summary", snapshot["summary"]),
                            ("map_agents", snapshot["map_agent"]), ("agent_infos", snapshot["agent_info"])]:
            extra = sorted(set(known) - set(agents))
            missing = sorted(set(agents) - set(known))
            print(f"  {name}: {len(known)} entries, {len(extra)} for ids without an agent {extra[:40]}, {len(missing)} agents without an entry {missing[:40]}")
        for name in ("async_movement",):
            array = snapshot["arrays"].get(name)
            if array:
                extra = sorted(set(array["non_null"]) - set(agents))
                print(f"  {name}: {len(array['non_null'])} entries, {len(extra)} for ids without an agent {extra[:40]}")
        named = [npc_id for npc_id in snapshot["npc"] if npc_id in MODEL_NAMES]
        print(f"  npc table: {len(snapshot['npc'])} entries, of the chamber's models: {[MODEL_NAMES[npc_id] for npc_id in sorted(named)]}")
    print()


def main():
    paths = []
    for argument in sys.argv[1:]:
        path = Path(argument)
        paths += sorted(path.glob("*.jsonl")) if path.is_dir() else [path]
    if not paths:
        print(__doc__)
        return
    for path in paths:
        report(path)
    print("=== overview")
    for path in paths:
        print(overview(path))


if __name__ == "__main__":
    main()

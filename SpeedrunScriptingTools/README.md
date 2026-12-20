# SpeedrunScriptingTools: the Omega jump action

Viper's Defense and Heart of Shadow step you a short distance away from your target. Under one exact condition the server moves you much further instead: in a straight line until the next wall, up to several thousand units. That is the "omega jump". The **Omega jump** action (Add action → Movement) sets that condition up on purpose.

## What the action does

Settings:

* **From**: roughly where you want to cast. A new action takes your current position.
* **Towards**: any point in the direction you want to go. Only the bearing from the cast spot matters. A new action aims 1000 units ahead of where your character faces.
* **Minipet item model ID** and **Minipet agent model ID**: the minipet in your inventory and the model of the agent it spawns, as in "Safely repop minipet".

When it runs:

1. It picks the exact cast spot (see below) and walks to a spot 100 units behind it, on the side away from the aim point. It waits there until you have stood still for 0.2 s.
2. It pops the minipet. If a minipet of that model is already next to you, it uses the item twice to put it away and pop it again. The minipet appears exactly where you stand and stays there for a few seconds.
3. It computes the cast spot for where the minipet actually stands, walks there and again waits for 0.2 s of standing still.
4. It checks that the minipet has not moved, targets it, and casts Viper's Defense or Heart of Shadow, whichever is on your bar and recharged.

The cast spot is usually not exactly the one you entered. The action moves it by up to 150 units, along the bearing or, for bearings close to east-west, sideways, to the nearest spot from which the jump works.

The action stops with a chat message instead of casting when neither skill is ready, the minipet item is missing, the spot for the minipet is not walkable, the minipet moved, no spot near the cast position gives a long jump, or 4 seconds have passed.

## How the glitch works

* **The normal jump.** The server computes a destination, your position plus 312 units in the direction away from your target, asks its pathfinder for a path to it, and moves you to the end of that path.
* **The fallback.** When the pathfinder's search does not reach the destination, it walks in a straight line towards it instead. That walk uses the pathfinder's whole search range as its length, not the distance to the destination, so it continues until a wall or a closed gate stops it. You are moved to where it ends.
* **The trigger.** Walkable ground is stored as trapezoids with horizontal top and bottom edges, grouped into planes: the ground, and separate planes for bridges, stairs and gates. The search fails in this way when you stand on one plane, the destination lies on another one, more than 50 units from yours, and the destination's y coordinate equals the y of a seam between two trapezoids exactly, to the last bit. A point on a seam touches both trapezoids but counts as inside only the lower one. If the search reaches the upper one first, it takes that as its best match, finds the point is not inside it, and gives up.
* **Why it is rare by accident.** One float step beside the seam is a normal jump. With ordinary positions the destination hits a seam exactly about once in tens of thousands of jumps off a bridge or gate. Jumps that stay on one plane never trigger it.
* **Why it can be forced.** The server computes the destination in single precision, and a character sent to a coordinate stands on it exactly, as does a freshly popped minipet. So a cast spot can be calculated whose destination falls exactly on a chosen seam. The action does that calculation and asks the game's own pathfinder, the function the ShadowstepPredictor plugin also uses, whether the result is the long walk before it moves you.

## Limits

* The jump has to cross from one plane to another: off a bridge, stairs, a gate or a platform, or from the ground onto one. On open ground with no plane boundary within reach there is nothing to trigger.
* Not every spot has a usable seam nearby. Where the ground is made of large trapezoids, the cast spot can end up around 100 units from the one you entered, or the action reports that no spot works.
* You land at the first wall or closed gate on the line. Jumps of more than 5000 units have worked; where the search range ends is not known. A jump longer than the range would end on open ground at exactly the range.
* The minipet must stay where it appeared. If it starts to follow you before the cast, the action stops.


## Technical details

The server's code is not available. Everything below was read from the game client, which contains the same engine code (`Engine\Map\Path\PathFind.cpp`, `PathDir.cpp` and `Engine\Map\Map.cpp`, named by their assertion strings), and then checked against recordings: landings predicted from the client's code matched the recorded ones to a tenth of a unit. Addresses are for client build 39167 at its preferred base 0x400000 and will move with game updates.

### Pathing data

- A map's walkable area is a set of planes. Plane 0 is the ground; every other plane belongs to a map prop such as a bridge, a staircase or a gate. GWCA exposes them as `GW::PathingMap`, indexed by the plane number that `GW::GamePos::zplane` holds.
- A plane is a list of trapezoids with horizontal top and bottom edges (`YT`, `YB`, `XTL`, `XTR`, `XBL`, `XBR`), each with up to four adjacent trapezoids in its plane and optional portals on its left and right edge. Portals come in pairs and connect two planes. Each plane also has a tree of X and Y nodes for point location.
- The server can block a plane (closed gates). Both the search and the straight walk respect that.
- A path point is 16 bytes: `float x, y; uint32_t plane; trapezoid pointer`.

### The functions involved

| Function | Address | Role |
|---|---|---|
| `MapFindPath(start, goal, range, maxCount, count*, path*)` | 0x7080c0 | Entry point. Returns `[goal]` if start and goal coincide. Otherwise tries a straight walk of the distance plus 0.5 and accepts it only if it gets that far, ends on the goal's plane and the goal is a valid point. Otherwise calls `PathFind`. |
| `PathFind` | 0x729310 | A* over trapezoids, with the fallback at 0x7297a1. |
| point lookup | 0x729a70 | Exact lookup through the node tree (0x7298a0, no containment test at the leaf); failing that, the nearest trapezoid of that plane within 50 units (0x729070), with the point snapped onto it. |
| point in trapezoid | 0x72a4a0 | `YB < y <= YT`, and inside or on the two side edges. The bottom edge is excluded. |
| squared distance to a trapezoid | 0x728230 | 0 when the point-in-trapezoid test passes, otherwise the distance to the nearest of the four edges. |
| `PathDir(path, start, dir*, distance, straight, ...)` | 0x725370 | Walks from a point in a direction for a distance, trapezoid by trapezoid, through portals unless the neighbour plane is blocked. A direction component below 0.001 in size is set to 0.001. |

### What happens in `PathFind`

1. The start trapezoid is the nearest one of the start's plane within 50 units. With none, the path is empty.
2. The goal trapezoid is looked up on the plane the goal point carries. For a shadow step the goal carries the caster's plane.
3. A* expands adjacent trapezoids and portals. A node is only added while its path cost is below `range`. The search ends when it takes the goal trapezoid off the open list.
4. While it runs, it remembers the expanded trapezoid with the smallest squared distance to the goal, replacing it only on a strictly smaller distance. The first trapezoid with distance 0 therefore stays.
5. If the open list runs empty first: when the goal point is inside the remembered trapezoid, a path to the goal is built through it. This is how an ordinary jump off a bridge lands on the ground. Otherwise the fallback runs: `PathDir(start, normalize(goal - start), range, straight)`.

The glitch is step 5 with a goal on a seam. The trapezoid above the seam has the goal on its bottom edge: distance 0, but not inside. The one below has it on its top edge: distance 0 and inside. Whichever A* expands first is remembered. If that is the upper one, the inside test fails and the walk runs with `range` as its length.

Three consequences:

- `MapFindPath`'s own straight walk does not prevent this. It reaches the destination, but ends on the other plane while the goal carries the caster's plane, so it is rejected and `PathFind` runs.
- A destination within 50 units of the caster's plane is snapped back onto that plane's edge and gives a short, normal jump to the edge. This is from the code only; it has not been recorded.
- Because of the 0.001 nudge, an exactly east or west walk drifts north by one unit per thousand. A recorded 2173-unit jump due east landed 2.2 units north of its start line.

The length of the walk is the smaller of `range` and the distance to the first blocking edge. The range the server passes is not known; jumps of more than 5000 units have worked.

### The destination

`destination = caster + 312 * (caster - target) / |caster - target|`, in two dimensions and single precision. A cast from (13567, 1015) with the target at (13583, 985) landed on (13420.1767578125, 1290.294189453125), which this formula gives bit for bit; in double precision the y would be 1290.2940673828125. The four orderings of the single-precision arithmetic, `(d / n) * 312`, `d * (312 / n)`, `(d * (1 / n)) * 312` and `d * ((1 / n) * 312)`, all give that result, so the action only accepts a cast spot on which all four agree.

Two more recorded facts make the input exact: a character moved to a coordinate through the game's move function stands on precisely that coordinate, and a minipet appears on precisely the position of its owner.

### How the action finds the cast spot

The code is in `Scripting/ActionImpls.cpp`.

- `chooseCastSpot`, before the minipet exists. Seams are the `YT` and `YB` of every trapezoid whose x extent comes within 60 units of the nominal destination and whose y is within 150 units of it, nearest first. For each seam the cast spot is shifted so that the destination's y equals the seam: along the bearing when the bearing's y component is at least 0.5, otherwise at right angles to it. The spot must lie on a plane, the spot 100 units behind it must be walkable, and the game's `MapFindPath` from the spot to the destination, both given the spot's plane, must end more than 352 units away.
- `planOmegaJump`, once the minipet stands. It recomputes the spot on the line through the minipet for the nearest seam, then tries neighbouring floats, up to 100 steps in x and 40 in y, until `landsOnSeam` finds one where all four orderings put the destination's y exactly on the seam. That arithmetic uses SSE scalar intrinsics so that every operation is rounded to single precision. `MapFindPath` is asked once more before the character moves.
- Planes are found by testing the point against the trapezoids of `GW::Map::GetPathingMap()`, preferring the plane the character is on.
- `MapFindPath` and the game's move function are located by byte patterns in `Common/GamePatterns.h` (`FindPathFunction`, `FindMoveTo`). The action calls the move function itself, with `{x, y, plane, 0}`, because `GW::Agents::Move` converts the plane to a float while the game reads it as an integer. Only plane 0 survives that, and a move with any other plane gets the client disconnected.

### Recorded jumps

| Where | Cast from | Target | Landed | Length | Predicted landing |
|---|---|---|---|---|---|
| Underworld, stairs | (-1292.0, 13244.0), plane 27 | a second character further west on the same east-west wall | (881.1, 13246.2) | 2173 | (881.1, 13246.2) |
| Underworld, Pits bridge | (13567, 1024.71), plane 44 | (13583, 994.712) | (11394.948, 5097.039) | 4615 | (11394.9, 5097.0) |
| Underworld, Pits bridge, destination off the seam | (13567, 1015), plane 44 | (13583, 985) | (13420.177, 1290.294) | 312 | (13420.2, 1290.3) |

### How often it happens by accident

The destination's y has to be the same float as the seam's. Near a coordinate of 16000 neighbouring floats are 0.002 apart, and seams are some tens of units apart, so an arbitrary jump across a plane boundary hits one about once in 30,000 tries, and less often at smaller coordinates, where floats are denser. This is an estimate, not a measured rate. Two earlier accidental jumps that were marked on the map from video, one at a gate in Urgoz's Warren and one at the Pits bridge, fit the mechanism: a straight walk from the marked cast spot in the direction away from the target ends at the marked landing, after 3684 and 1528 units. The marks are only good to about 100 units.

### What does not trigger it

Checked by running the client's pathing code on the map files, with all gates open unless noted:

- 1.8 million direction walks of 360 units starting near plane boundaries in Urgoz's Warren: none goes further than asked. The walk's own distance bookkeeping is sound.
- 100,000 `PathFind` queries from random points to a goal 360 units away: the fallback runs in about 19 percent of them, every time the goal is off the walkable area, and always ends at a wall within the jump distance. Another 223,000 queries starting near plane boundaries: no long walk.
- A caster held against a closed gate when it opens, and every combination of blocked gate planes: the fallback can run, but the walk stops at the blocked plane.
- A goal one float step above or below a seam: normal jump.
- A goal on a seam of the caster's own plane: normal jump. The goal trapezoid is then found directly and the search ends on it.

### How this was worked out

- The client's path code was located through the function the ShadowstepPredictor plugin calls, and decompiled with Ghidra. The assertion strings in the binary give the source file and line of many functions.
- The code was then run outside the game: an x86 emulator maps the client image, hooks its allocator, assertion and context functions, and calls the client's own loader (0x7231d0) on the pathing chunk of a map file extracted from `Gw.dat`. After that `PathFind`, `PathDir` and `MapFindPath` can be called on any map with any input, thousands of times per second. That is how the searches above were run and how landings were predicted before each cast.
- The server's side was pinned down with recordings of position before and after a cast, written with five decimals by the RouteRecorder plugin. One ordinary jump gave the destination formula; the predicted long jumps then confirmed the rest.

### The pathing chunk of a map file

For anyone who wants to read the terrain without the game: a map file is an `ffna` file of type 3, a sequence of chunks of `uint32 id, uint32 size, data`. The pathing chunk has id 0x20000008. After a 12-byte header it is a stream of tags, each `uint8 tag, uint32 size`:

- 7: start points. 8: the planes. 12: the prop index of each plane. 13: obstacle circles in a grid of 1024-unit tiles. 14 and 255 close the chunk.
- Tag 8 holds a plane count and then, per plane, tags 0 (eight counts), 11 (polygons, 8 bytes each, sized by the count and not by the tag), 1 (vectors), 2 (trapezoids), 3 (type of the root node), 4 (X nodes), 5 (Y nodes), 6 (sink nodes), 10 (portal trapezoid indices) and 9 (portals).
- A trapezoid is 44 bytes: four neighbour indices (0xFFFFFFFF for none), two 16-bit portal indices, then `YT, YB, XTL, XTR, XBL, XBR` as floats.
- A portal is 9 bytes: trapezoid count, first index into the portal trapezoid list, neighbour plane, shared id, flags. The portal of plane A towards B and the portal of plane B towards A with the same shared id are a pair.

GWToolbox's `Windows/Pathfinding/PathingMapDataLoader.h` parses the same chunk. A gate is usually two planes of one prop: thin strips on both sides and the middle part between them.

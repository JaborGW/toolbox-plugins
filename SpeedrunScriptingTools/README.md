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


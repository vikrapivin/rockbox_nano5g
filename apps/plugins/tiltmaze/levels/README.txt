Tilt Maze levels
================

Every file named *.tmj in this directory is a level (128 at most). Levels are
played in file-name order with numbers compared by value, so level9.tmj comes
before level10.tmj and level99.tmj before level100.tmj. To add a level put a new
file here, for example level101.tmj. A level is read when it is first shown in
the level select screen or played; one that does not parse is listed as
"(invalid)" and the error text (with line and column for syntax errors) is shown
when you try to open it.

The files are Tiled maps (https://www.mapeditor.org/, JSON format, map version
1.10). Open them in Tiled with tiltmaze.tsj as the tileset.

Map
---
* Orthogonal, finite, uncompressed JSON maps; tile layer data is a plain array
  of numbers (Tiled: Map > Properties, "Tile Layer Format: CSV" or JSON
  array; the JSON export writes an array).
* Tiles are square and the whole map must fit 240 x 336 pixels, for example
  12 px tiles up to 20 x 28. At most 32 x 32 tiles. The file is limited to
  16 KB and at most 4 layers.
* The first tile layer named "maze" (or else the first tile layer) holds the
  tiles. A tile id of 0 (empty) counts as floor. Everything outside the map is
  wall.

Tiles (tiltmaze.tsj, ids relative to the tileset's firstgid, usually 1)
  id 0  floor
  id 1  wall
  id 2  hole       the ball falls when its centre is closer than the hole
                   capture radius (6 px unless the map sets hole_capture) to the
                   hole's centre, and the level restarts. The hole is drawn as a
                   disc of that radius (6.5 px at least)
  id 4  slope right   one-way slopes: a steady push along the arrow
  id 5  slope down
  id 6  slope left
  id 7  slope up
  (id 3 is reserved; any other id is an error.)

Objects (an object layer, any name)
  class "start"   point (or rectangle: its centre is used): where the ball starts
  class "goal"    point: the cup; the level is won when the ball centre is within
                  5 px of it
  Objects are found by "class" (Tiled 1.9 and later), by "type" (older files) or by
  "name". Coordinates are pixels, as Tiled shows them. Both must be on a tile
  that is not a wall. At most 12 objects per layer.

Map properties (Map > Custom Properties, all optional)
  title       string   shown in the level list and the HUD
  friction    float    velocity kept per 1/120 s step, 0.85 .. 1.0 (default 0.97)
  gravity     int      pixels per second squared at 1 g of tilt, 100 .. 2000 (default 700)
  time_limit  int      seconds, 0 = no limit (default 0)
  hole_capture float   hole capture radius in pixels, 3 .. 12 and at most the
                       tile size (default 6)

Ball
  The ball is 10 px wide (radius 5). Corridors of 2 tiles (24 px) leave room to
  steer; a hole in a 2-tile corridor leaves a lane about 7 px wide for the
  ball centre. Keep holes at least one tile apart: neighbouring holes leave no way between them.

Walls of holes, bridges and hairlines (hole_capture)
  The capture radius decides how much floor a hole takes, so it sets the width
  of every path between holes. With 12 px tiles:
  * Two holes side by side are 12 px apart. At the default 6 px their capture
    circles only touch; from 7 px on they overlap, so a row of holes is a
    closed wall: touching it means falling in.
  * A one-tile floor strip between two rows of holes (a bridge or rail) leaves
    the ball centre a band of 24 - 2 * capture pixels where the strip passes
    between two holes, and a little more between those points:
       capture  6     7     8     9    10   10.5   11   11.5   (12)
       band    12    10     8     6     4    3      2    1      0
    So hole_capture 11.5 makes a one-tile rail a 1 px hairline; a two-tile wide
    path between hole rows keeps 36 - 2 * capture (13 px at 11.5). 12 leaves
    only the exact centre line and should not be used for a path.
  * The capture also reaches diagonally: two floor tiles that touch only at a
    corner, with holes on the other two tiles, are connected only while the
    capture is 8.4 px or less (the corner is 8.49 px from both hole centres).
  Levels 51-100 use this: walls of holes from level 51, one-tile bridges from
  level 56, 3 px hairlines from 81, 2 px from 86 and 1 px from 93.

Records
-------
Best times are kept in ../tiltmaze.cfg, one "best <file>: <milliseconds>" line
per level; delete the line (or the file) to reset a record.

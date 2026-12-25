Tilt Maze (nano 5G)
===================

Roll a steel ball through a wooden labyrinth by tilting the iPod. Avoid the
dark holes, reach the green cup.

100 levels:
  1-22    mazes from easy to hard
  23-50   the same mazes harder: more holes, more slopes, larger holes, ice
          (low friction), a heavier ball (strong gravity), tighter time limits
  51-80   walls made of holes (touching a side means falling in) and narrow
          bridges between the holes; zig-zag bridges, slopes towards the holes
  81-100  hairlines: one-tile bridges whose safe band for the ball centre is
          3 px (81-85), 2 px (86-92) and 1 px (93-100); 100 is the hardest
Holes are drawn at their capture size: the light floor left between two dark
holes is exactly where the ball centre can go.

Install: extract rockbox.zip at the iPod root (the plugin is
.rockbox/rocks/games/tiltmaze.rock, levels are in
.rockbox/rocks/games/tiltmaze/levels/). Start it from Plugins > Games >
Tilt Maze.

Controls
  tilt the iPod       steer (needs the accelerometer)
  wheel               tilt left/right (also works without the sensor)
  MENU / PLAY button  tilt up / down (hold)
  LEFT / RIGHT        tilt left / right (hold)
  centre button       menu: resume, restart level, level select, calibrate tilt,
                      set neutral position, wheel-only control, quit

Calibrate tilt: the screen shows the live x, y, z readings. Hold the iPod
level and press the centre button; tilt the right edge down and press;
tilt the top edge down and press. The axis mapping and the neutral reading
are saved in .rockbox/rocks/games/tiltmaze/tiltmaze.cfg.

Best times per level are in the same file. Levels are Tiled maps; see
levels/README.txt to add or edit levels. Level files are listed in number
order (level9 before level10, level99 before level100) and read when they are
first shown or played, so start-up does not open them.
The plugin parameter, when given, names the level file to start with.

Files
  tiltmaze.c            game, drawing, menus
  tiltmaze/tm_json.*    JSON subset parser (no allocation)
  tiltmaze/tm_level.*   Tiled map loader
  tiltmaze/tm_phys.*    fixed-point physics, 120 steps per second
  tiltmaze/tm_calib.*   axis mapping table and calibration
  tiltmaze/levels/      the levels and tileset (shipped in rockbox.zip)

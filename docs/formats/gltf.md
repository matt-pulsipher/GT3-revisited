# glTF models and courses

The game writes models as binary glTF 2.0 (`.glb`) and reads them back: car bodies, wheels and
courses (`src/formats/model/gltf_export.h`, `gltf.h`, `src/formats/course/course_glb.h`). An
exported model read back with `load_glb_model` is the model it was written from, field for
field, its moving parts and color animations included; the test `gltf_course_round_trip_disc` checks
this on every course file of the disc. A
3D program opens the file with glTF's own fields; everything else is in plainly named
`extras`, which Blender shows as custom properties on the object or material.

**In Blender**, the custom properties come back into the file only with **Include > Custom
Properties** ticked in the glTF export dialog. Without it the file keeps what glTF itself holds
(geometry, UVs, vertex colors, textures, alpha mode and cutoff, double-sided, unlit), and the
rest of the draw state falls back to glTF's meaning (see "Files without the extras").

### Through Blender

The export settings a course (or any model going back into the game's data) needs, in Blender's
glTF export dialog:

| Setting | What it keeps |
|---|---|
| **Format: glTF Binary (.glb)** (the default) | the game reads `.glb` only |
| **Include > Custom Properties** | the extras: draw state, native data, the course's other sections, the layout's numbers |
| **Data > Mesh > Attributes** | the attributes of our own: the moving parts' second key frames (`_KEY1_*`), the exact vertex values (`_RGB`, `_ALPHA`, `_TEXCOORD`, `_NORMAL`, `_NEGATIVE_ZERO`, `_VERTEX`), the road's and layout's numbers (`_GT3R_*`) |
| **Data > Mesh > Use Vertex Color: Active** | the vertex colors (the default, Material, writes white or drops the alpha for many surfaces) |
| **Data > Mesh > Loose Edges** | the layout's walls, checkpoint lines and AI lines (glTF lines, which Blender keeps as edges and leaves out of the file without it) |

`tools/blender_course_round_trip.py` opens a course .glb in Blender, makes any of a few edits
(retype faces, raise an object, move one) and exports it with these settings; the test
`blender_course_round_trip_disc` (with `GT3R_BLENDER` naming the Blender program) runs it on disc
courses. Opened in Blender 5.3 and exported again so, a course reads back as `course-import` of
the exported file itself, byte for byte, every section (checked on Trial Mountain, Laguna Seca,
Route 5, a licence test of Trial Mountain with its course line, Tahiti dirt and Seattle).

What Blender changes, and what reading back undoes:

- It merges the primitives of one material and reorders and splits vertices. A primitive drawing
  a material an earlier primitive of its mesh draws gets a material of its own (named `..._2`,
  the same fields), so the passes drawn over others keep their order.
- It stores vertex colors as 8-bit sRGB (up to 2 / 255 off when written back), keeps texture
  coordinates as 1 − v (small ones come back a little off), keeps each corner's normal a little
  apart (splitting the vertex), and drops the sign of a zero in attributes. A course's meshes
  carry the exact values as attributes of their own (`GlbExportOptions::exact_colors`):
  `_RGB` and `_ALPHA` (floats, 1.0 for 0xFF), `_TEXCOORD`, `_NORMAL` (when the mesh has normals),
  `_NEGATIVE_ZERO` (when one of those is −0: bits 0–2 the normal's x, y, z, 3–4 u and v) and
  `_VERTEX` (the vertex's number). Reading back takes each where Blender's value is within its
  rounding of it (3 / 255, 1e-5, 0.02 for normals), so an edit beyond that wins; a mesh with
  `_VERTEX` and no `_NORMAL` had no normals (Blender's own are dropped); and the vertices of one
  number alike in every value are one vertex again.
- A custom property holds no list mixing kinds (numbers, texts, true/false, objects, lists), no
  null in a list, no whole number outside 32 bits and no name over 63 bytes: Blender keeps an
  object's whole `gt3r` as text then. The exporters write none of those (`glb_extras_problems`
  lists them; `gltf_course_round_trip_disc` checks every course of the disc), and every reader
  refuses a file whose `gt3r` is text, naming the object.
- Without Loose Edges the layout's lines are gone: `course-import` refuses a layout layer with
  none of its lines when the course has some (deleting some of them is an edit), and a file
  missing a layer whose model the carried sections name (the scenery, for its visibility lists).

## Axes and geometry

- glTF's axes: +Y up, the model facing +Z, meters. GT3's frame turned half a turn about Y:
  a position (x, y, z) is written (−x, y, −z), and a node matrix M as R M R with
  R = diag(−1, 1, −1). Reading back turns them again (exactly: only signs change).
- Each mesh is a node, named as the mesh, with its transform as the node's matrix. Node
  extras `gt3r`: `lod` (when not 0), `node` (the GTM1 node a course's visibility lists name,
  when it has one) and `carWheel` (true on a car's wheel and tyre meshes, `wheel_*`: a mod
  car's body leaves those nodes out, as the car draws its own wheels). With every level of detail exported, each level's nodes sit under a node
  "LOD n".
- POSITION, TEXCOORD_0 and COLOR_0 for every vertex of the mesh; NORMAL as the model holds
  them (a vertex without a normal is (0, 0, 0); a mesh with none has no NORMAL). Every
  primitive is a triangle list of its own indices into the mesh's vertices.
- COLOR_0 holds the vertex color bytes as they are, alpha included. A primitive flagged
  `vertexColor2x` (below) counts 0x80 as 1.0 (the GS's texel × color >> 7); every other one
  counts 0xFF as 1.0.

## Textures

- Every texture of the model is written, in the model's order, as an embedded PNG named as the
  texture (texture i of a model is the file's texture i, or the layer's first texture + i). An
  empty texture is a 1 × 1 PNG with image extras `gt3r.empty`. Image names are unique and
  without dots (a dot becomes `_`; a 3D program takes what follows a dot for a file extension
  and drops it); a second image of one name gets " (2)", " (3)" and so on.
- The sampler holds the texture's flags: wrapS / wrapT CLAMP_TO_EDGE for `clamp_u` / `clamp_v`,
  REPEAT otherwise; magFilter NEAREST for `nearest` (LINEAR otherwise); minFilter without
  mipmaps (NEAREST or LINEAR) for `no_mips`, LINEAR_MIPMAP_LINEAR (NEAREST_MIPMAP_LINEAR when
  nearest) otherwise.
- **As seen.** A texture drawn by `vertexColor2x` primitives whose texels are all 0x80 or below
  in R, G and B gets a second copy with R, G and B times 255 / 128, rounded: the colors drawn
  with a vertex color of 0x80. Those primitives use the copy, so a 3D program shows the
  texture as the game draws it. The copy's texture extras `gt3r`: `texture` (the model texture
  it copies) and `texelScale` (255 / 128); its material's extras also carry `texelScale`. Its
  image is named as the texture's with " seen".
  Reading back divides by the scale and rounds, which gives every texel exactly (the scale is
  over 1). Gran Turismo 4's course textures are stored this way (up to 0x7F, drawn with vertex
  colors past 0x80); Trial Mountain's GT3 textures are not (texels past 0x80): those stay as
  they are, and their primitives draw darker in a 3D program than in the game.

## Materials: the draw state

One material per distinct draw state (a primitive's flags, alpha reference, lighting,
environment pass, fog...). Its name is the role load_glb recognizes, then the texture and mode:
`paint_tex3_blend`, `mat_tex12_cutout_2s`, `sheen_tex40`. Passes are named for what they do:
`sheen`, `env`, `framealpha`, `depthpass`, `multiply`.

glTF's own fields:

| glTF | Meaning |
|---|---|
| `pbrMetallicRoughness.baseColorTexture` | the texture (the as-seen copy for `vertexColor2x`) |
| `alphaMode` BLEND | blended or added (flag `alphaBlend` or `add`) |
| `alphaMode` MASK, `alphaCutoff` | alpha test, not blended; texels at or below the cutoff are dropped (no cutoff: the renderer's default) |
| `alphaMode` OPAQUE | neither |
| `doubleSided` | no back-face culling |
| `KHR_materials_unlit` | vertex colors only (pre-lit scenery) |
| `roughnessFactor` | lit materials: from the specular exponent s, (2 / (s + 2))^¼ (the GGX roughness whose lobe matches s = 2 / α² − 2, α = roughness²); exponent 0 and unlit materials: 1 |
| `metallicFactor` | 0 |
| `KHR_materials_specular.specularColorFactor` | the specular color Ms (lit materials) |
| `emissiveFactor` | the emission, clamped to 1 (lit materials) |

The material's extras, `gt3r`:

| Key | Meaning |
|---|---|
| `flags` | every flag the primitive has, by name (table below) |
| `alphaRef` | the alpha test's reference, 0..1 (−1: the renderer's default); with alphaMode BLEND and the `alphaTest` flag, a blended cut-out: texels above it are drawn and write depth, the rest are dropped |
| `lighting` | a lit material: `ambient`, `diffuse`, `specular`, `emission`, `lampEmission` (RGB, the brake lamps' emission scaled by the lamp factor), `shininess` (the exponent), `scale` (255/128 for packets lit at the 255 scale), `localViewer` (the road sheen's lighting: docs/formats/course.md "Lighting") |
| `environment` | an environment pass: `kind` (0 a car's reflection map, 2 a sphere map, 3 the panoramic map), `rows` (the weight rows apply), `c0`, `c1` (RGB weight = c0 + c1 min(V.N, 0)), `alpha` (their alpha lanes), `point` (kind 3's op 0x31 point, glTF axes) and `pointSet` |
| `under` | car reflection passes over a cut-out: `ref` (that pass's alpha reference) and `alpha` (the frame alpha before it) |
| `uvRegion` | the part of its texture the primitive shows: min u, min v, max u, max v |
| `fog` | the fog color its node program set (RGB 0..1) |
| `texelScale` | the texture is the as-seen copy (above) |

Flags (`scene::PrimitiveFlags`): `alphaBlend`, `add`, `alphaTest`, `doubleSided`,
`environmentMap`, `unlit`, `noDepthWrite`, `paint` (takes the car's color), `blendBelowCutoff`
(fragments failing the alpha test still blend, without depth writes), `multiplyBehind` (the
frame times the fragment alpha), `frameAlphaOnly` (writes the frame alpha only: masks),
`keepFrameAlpha`, `addByFrameAlpha` (added weighted by the frame alpha: the road sheen),
`vertexColor2x`, `depthOnly`, `belowFrameAlpha` (drawn where the frame alpha is below 0x80),
`glass`, `overlay` (lies on an earlier surface: drawn with a depth bias), `clampU`, `clampV`
(UVs inside the texture: sampled clamped).

Reading back, glTF's fields win over the extras for what they hold, so an edit in a 3D program
takes effect: alphaMode OPAQUE drops the blend and test flags, MASK sets the test and drops the
blend flags, BLEND keeps the extras' blend flag (or sets `alphaBlend`); `alphaCutoff` with MASK
is the reference; `doubleSided` and `KHR_materials_unlit` set or clear their flags. Everything
else comes from the extras as they are.

### Files without the extras

A material without `gt3r` extras (a model made in a 3D program, or saved without custom
properties) loads with glTF's meaning: BLEND blended without depth writes, MASK cut out at
`alphaCutoff` (0.5 when absent), `doubleSided`, `KHR_materials_unlit`. load_glb (mod cars,
wheels, course scenery) also gives car materials their lighting by name, as docs/MODDING.md
"Car models" lists (the values the disc's own cars most often have for each kind of surface:
formats/model/gltf.h GlbRoleLooks), and makes reflection passes for paint, glass and metal unless
the file has environment passes of its own. As GT3's, a pass reflects as much as the surface under
it is opaque: it binds the surface's texture and keeps its vertex alpha, and over a MASK material
it leaves out the texels under the cutoff. The colours of such a material (base colour factor,
COLOR_0, emissive factor) are glTF's linear ones and load sRGB-encoded, the colours a 3D program
shows; a file the game exported keeps its colours' bytes as they are.

## Courses

`gt3tool course-obj <iso> <course> <outdir> glb` (`course::export_course_glb`) writes the whole
course: `<course>.glb`, and `<course>.ini` with its road reflection's settings when it has one.

- A root node per model, its **layer** (node extras `gt3r`: `layer`, `model` (the model's
  name), `firstTexture` (its first texture in the file's list) and `textures`, below):

  | Layer | Course slot | What the race draws it as |
  |---|---|---|
  | `scenery` | 1 | the scenery |
  | `scenery2` | 5 | the scenery of the cars' reflection map |
  | `course_line` | 27 | a licence test's driving line |
  | `backdrop` | 22 | the distant scenery |
  | `sky` | 21 | the sky dome |
  | `sky_low` | 24 | the rear-view mirror's sky dome |
  | `sky_object` | 23 | the reflection map's sky dome |
  | `road_reflection` | 9 | the scenery mirrored below the road |
  | `road_reflection_mask` | 13 | where the reflection shows: texel alpha × vertex alpha |
  | `road` | 28 | nothing: the road surface's triangles, to retype (see "Road") |
  | `layout` | 28, 31 | nothing: the walls, start grid, checkpoints and AI lines (see "Layout") |

- Every primitive is kept, the passes drawn over other surfaces included: the road sheen
  (`sheen_` materials, `addByFrameAlpha`, lighting with `localViewer`), the environment passes,
  the frame-alpha masks and the color-only passes. Each sits in its mesh in the order it is
  drawn.
- A layer's `textures` list its model's textures in order, each with `name`, `image` (its
  image's name), `seen` and `texelScale` (its as-seen copy's image, when it has one), its flags
  (`clampU`, `clampV`, `nearest`, `noMips`, each when set), `empty`, and `png` (the picture,
  base64) when no material draws the texture or its copy (a 3D program drops those images).
  Reading back finds each texture's image by name (a 3D program reorders and merges the
  file's textures), its copy when the image itself is gone, else `png`; the flags come from the
  list (Blender does not keep the samplers' wrap modes).
- Every other section of the course file goes into the file as it is, in the extras of a root
  node "course data" (`gt3r.blobs`: `name` "slot <n>", `data` (base64)): the environment block
  (slot 32), the visibility lists, the road surface, the AI lines, the replay cameras, the map.
- load_glb, by default, reads the nodes outside any layer and the `scenery` layer
  (`GlbOptions::layer` picks another); load_glb_model reads one layer back exactly.
- **A model of your own**: a layer whose root carries no native data (made in a 3D program,
  not exported) is made into a model block as a whole (`course::plain_source`): a node per mesh
  in the file's order, then one more per mesh with blended faces (so they are drawn after
  everything solid). Each primitive is drawn pre-lit: its base color picture times its vertices'
  colors, or the colors alone (COLOR_0 times the base color, glTF's linear values sRGB-encoded);
  both faces when the material is double-sided; OPAQUE without its alpha, MASK cut out at
  `alphaCutoff` (the GS's test: alpha > cutoff x 128 - 1), BLEND without depth writes. The
  picture's `texCoord` and `KHR_texture_transform` are worked into the vertices' texture
  coordinates. Passes copied from an exported model that work over its other draws (environment,
  sheen, masks) are left out.
  - **Textures**: T8 (T4 with 16 colors or fewer) with a CT32 palette made from the picture, no
    mipmaps, bilinear, as the disc's scenery textures mostly are; each side the power of two at or
    below the picture's, at most 1024; REGION_CLAMP where the sampler clamps. They are put into
    sets no larger in GS memory than the base scenery's largest; a picture that is larger has a set
    of its own, which a PS2 may not load (1024 x 1024 takes 4,096 blocks; the disc's largest set
    takes 1,217). A JPEG is refused, naming it.
  - The packet settings and the block's material records are those of a pre-lit draw of the course
    it goes on. Textured and untextured draws differ in the GIF tag's PRIM.TME, the chunk flag
    0x100 (the colors' scale) and the packet's texture number, blended ones in PRIM.ABE, so any
    course with a pre-lit draw serves.

  As the settings come from the course it goes on, such a layer is read in a course recipe only. The sections that
  name the replaced model's nodes are left out: for `scenery` the visibility lists (slots 2, 3,
  4, 7) and the lamp glows (29); for `scenery2` slot 6; for `road_reflection` 10; for
  `road_reflection_mask` 14. Without its lists the race draws a model whole (every node, in
  order), as it does on a course file without them.

- A layer's **moving parts** and **color animations** (below) are under its root as well: the
  nodes "moving parts" and "color animations".

### Road

The `road` layer (`course::road_glb_layer`, `src/formats/course/road_glb.h`) holds the road
surface's triangles (docs/formats/course.md "GTRW: road surface"): a mesh per road segment,
"segment <n>", its triangles in the order the section holds them, a primitive per surface.

- **Materials**: one per (material, flags) combination, named `surface <material>` and a word
  per flag bit set, unlit, a flat base color per material (flags shift it):

  | Word | Value |
  |---|---|
  | `tarmac`, `curb` (or `kerb`), `grass`, `gravel`, `sand`, `dirt`, `paved` | material 0, 1, 2, 3, 4, 5, 7 |
  | a number (`surface 8`) | any other material |
  | `pit`, `wet`, `covered`, `stripes` | flag 0x01, 0x02, 0x08, 0x10 |
  | `0x<bit>` (`0x4`) | any other flag bit |

  For example `surface tarmac`, `surface grass wet`, `surface tarmac pit stripes`,
  `surface 8 0x4`. The material's extras `gt3r` → `surface` hold the numbers (`material`,
  `flags`).
- **Vertex attributes** (floats): `_GT3R_VERTEX`, the vertex's index in the road (every
  segment's vertices in order), and `_GT3R_LIGHT`, its two light values (attribute A and B,
  0 to 65535).

Reading back (`course::gtrw_from_glb`, which `gt3tool course-import` runs on the carried road
section):

- A primitive's surface comes from its material's name when the name reads as one (case aside,
  words apart by spaces or underscores, a `.001`-style suffix ignored), else from the extras;
  a material with neither is refused. A material copied and renamed therefore takes its new
  name's surface.
- Each triangle is found again by its corners (`_GT3R_VERTEX`; without the attribute, by their
  positions to the millimeter), whichever corner it starts from and however the meshes are
  split, joined or reordered. Its material and flag words (+0x08, +0x0C) take the surface; each
  vertex its light values. When the file holds the road's triangles and no others, every other
  byte of the section stays as it was, the unknown bits of the flags with it.
- Triangles on the same three corners (504 on the US disc's 320 course files) may come back as
  one: those the file lacks take the surface the file changed one of them to, else keep theirs.
- When every triangle is the road's own, the section is written in place as above.

**Reshaping.** When the file moves a corner (by more than 5 mm), adds a triangle or leaves one
out, the road section is made again around the file's road (`course::gtrw_build`,
`src/formats/course/road_build.h`). The walls, checkpoints, start grid, markers, placements,
lamps, the wall grid and the header's values stay as they were (docs/formats/course.md "GTRW:
road surface").

- **Vertices.** A vertex with `_GT3R_VERTEX` (or, in a mesh without the attribute, at a road
  vertex's position to the millimeter) is that road vertex: where the file puts it first (a copy
  elsewhere is a new vertex). Any other is new; new vertices at the same place (to the
  millimeter) are one. A new vertex takes its `_GT3R_LIGHT` values, else the light values of the
  road's nearest vertex (on a lamp-lit course its lamp index, on a day course its sun and sky
  masks).
- **Triangles** keep their order; new ones follow in file order. A new triangle with a corner
  twice is dropped. Triangles on the same three corners that a 3D program merged come back as
  before.
- **Segments.** A triangle goes into the segment its mesh is named for: `segment <n>` (case
  aside, a `.001`-style suffix ignored). A number past the road's last segment makes a new
  segment, numbered on from the last in the order of the names (`segment 500` and `segment 900`
  on a 114-segment road are segments 114 and 115). A triangle in a mesh of another name stays in
  its own segment if it is the road's, else goes into the segment of the road vertex nearest its
  center. Segments keep their numbers (the AI lines name them); one whose triangles are all gone
  stays, empty.
- **Neighbor lists.** Between two segments that keep their shape (the same vertex positions and
  triangle corners), the road's own lists. Otherwise two segments are neighbors if they were, or
  if they share a vertex position (to the millimeter). The ground query only takes triangles of
  the car's segment and its neighbors, so a stretch that joins another must share its edge
  vertices with it (exactly where they meet), and a bridge must not touch the road below it.
- **Checkpoint lists** (the checkpoints the race progress tries in a segment): the road's own
  for a segment that keeps its shape; otherwise its own list (if it had one) and every
  checkpoint whose stretch to the next checkpoint the segment's triangles overlap seen from
  above, with the stretch before and after it. A segment past the checkpoints has none (the
  progress then comes from its neighbors').
- **Triangle grid**: the road's own breakpoints, widened in 8 m steps where a reshaped segment
  reaches past them; each triangle is listed in every cell its bounds overlap.

Rebuilding every disc course from its own road this way gives its section byte for byte (US 320
files, PAL 319, NTSC-J 80); rebuilt with every segment taken as reshaped, the ground query finds
the same height, surface and segment at 1,571,184 points over each disc's courses (with and
without the segment hint).

### Layout

The `layout` layer (`course::layout_glb_layer`, `src/formats/course/road_layout.h`) holds what
the race reads of a course besides its road surface: the walls, the start grid and the
checkpoints of the road block (slot 28), and the AI lines (slot 31). Each is an object a 3D
program shows and edits (Blender keeps glTF lines as edges, and empties as empties; it writes
the edges back only with **Data > Mesh > Loose Edges**); unlit colors only (walls red,
checkpoints blue, AI lines green). Reading back refuses a layout layer that has none of its
lines when the course has some (`layout_require_lines`): every line gone, the places kept, is a
file exported without loose edges; deleting some lines is an edit.

| Object | glTF | Per point (float attributes) |
|---|---|---|
| `wall <n>` | a mesh of lines: one loop through the wall's points, in order | `_GT3R_WALL_POINT` (its index in the wall table), `_GT3R_WALL_FLAGS` (the tag's upper 16 bits) |
| `grid <n>` | an empty per start grid place, 1 the pole: its place and heading the car's (it faces the empty's -z, Blender's +y); extras `gt3r` `x`, `y`, `z`, `yaw` exactly | |
| `checkpoints` | a mesh of lines: one line across the road per checkpoint, its ends at the road's height | `_GT3R_CHECKPOINT` (its index), `_GT3R_END` (0 the record's first end, 1 its second), `_GT3R_DISTANCE` (its track distance) |
| `ai line <n>` | a mesh of lines through line n's control points (n = 0 to 6; course.md "AI lines"), at the road's height | `_GT3R_AI_POINT` (its index), `_GT3R_AI_RADIUS` (the radius of the arc starting there in metres, > 0 turning left; 0 a straight) |

Reading back (`course::layout_from_glb`, run by `gt3tool course-import` and course recipes after
the road layer):

- An object as it was exported gives its data back byte for byte. Points, lines and places keep
  their records where they are (to the float's value) and carry their numbers; untouched
  objects leave their section's bytes as they were (every course file of the US, PAL and NTSC-J
  discs reads back identical).
- **Walls.** Each mesh named `wall ...` (numbered ones in number order, then the rest by name)
  gives a wall per chain or loop of its lines; a chain is closed into a loop (the game's walls
  are loops). It starts at its lowest numbered point and runs toward the next number; without
  numbers it starts at its first vertex in the file and runs with the road on its left (on the
  side where more of its lines have road 1 m beside them; a wall with road on both sides, an
  island, keeps the file's order). A point joining more than two lines is refused. Tags: the
  first point's low 16 bits the count, the last's -count, the flags above. The wall grid is made
  again on the triangle grid's breakpoints: each point in the cell holding it (clamped into the
  grid), under its road segment: a point where it was keeps its own; any other the segment of
  the road triangle nearest it (3D).
- **Start grid.** The empties named `grid <n>` in number order make the grid's places: where an
  empty is within a millimeter of its extras' place it takes them exactly, and its heading
  within 1e-4 rad of the extras' yaw takes that. More places than the table has room for grow
  it (16 bytes at a time) before the segment table. The race reads places 1 to 8 from the table
  whatever its count, so a place taken away leaves the old one's bytes to a ninth car's reader.
- **Checkpoints.** Each line of the mesh `checkpoints` is a checkpoint. Order: by
  `_GT3R_CHECKPOINT`; lines without one go after the checkpoint whose stretch to the next passes
  nearest their middle; with no line numbered, by `_GT3R_DISTANCE` when every line has one, else
  a chain of nearest line middles from the line nearest the pole place ahead of it (the start
  line), the first step the way the pole faces. A line where it was (by number, to the value of
  its ends) keeps its record; any other gets the measured record: its ends turned so its normal
  points against the direction of travel, the normal (-(z1 − z0), x1 − x0) / length and the
  plane offset −(normal · first end). When any checkpoint changed, every distance is measured
  again along the line middles (seen from above) from the first checkpoint that is where it
  was with its distance (else the first with a distance, else the first at 0), around the ring
  (a lap course) with the lap length its sum; every segment's checkpoint list is then made by
  the rule of "Road" (the stretches over it with the one before and after), and the markers
  (sector splits, data logger marks) keep their share of the lap at the new length.
- **AI lines.** Mesh `ai line <n>` replaces line n (a missing mesh leaves the line present and
  empty; the main racing line is line 5). Its points run as one chain or loop from the lowest
  numbered point (else the first vertex in the file). A point where it was keeps its record; a
  moved one its words but its place (1/4096 m), its road segment (the highest road triangle
  under it, else the nearest) and the headings it changes; a new one: flags 0 or 1 (arc), its
  radius from `_GT3R_AI_RADIUS`, its segment. Headings (the direction the line arrives at the
  point, 4096 a turn): from a straight its direction; from an arc of a radius the file gives,
  the shorter arc's end; from an arc whose radius the file leaves as it was, the start tangent
  mirrored about the chord, and the radius made again so the arc leaves the point before along
  its heading. A point's heading word keeps the 4096-step value nearest its old one.
- **A new road.** A road layer keeping none of the course's own triangles is a new road (Road
  above, `gtrw_build`): its segments, lists and triangle grid come from it alone, and walls the
  file does not give keep their points with segments by the nearest-triangle rule.

The rules made again from the objects alone (`LayoutFromGlbOptions::always_rebuilt`: numbers and
extras ignored), on the US disc's 320 course files: walls identical on 296 files (the others
have islands, whose direction the road does not show); wall points' segments 87.2% the disc's;
the walls the collision step looks at for a box at every wall point and every 7th triangle
centre the same at 97.6% of 1,271,648 probes; checkpoint normals bitwise 81.2% (the rest within
a float's rounding), plane offsets within 1e-3 100%; distances within 10.6 m of the disc's (the
rule's step is the middles' distance: 0.018 m from the disc's on average, 0.64 m at most);
AI points' segments 90.4%, headings within 2 steps 93.9% (the same word 36.9%), arcs 94.9%;
grid places within 3e-5 rad.

### Moving parts

The scenery and the distant scenery have parts the animators move (docs/formats/course.md,
`+0x3C`): flags and banners that wave, wheels that spin, crowds and screens that flip through
pictures. A layer exports them apart from its other meshes, under its node **moving parts**, as
glTF animations a 3D program plays, with the exact data in extras
(`gtm1::MovingParts`; load_glb_model's `moving` reads them back).

The layer root's extras list the **animators** (`animators`, in order):

| Key | Meaning |
|---|---|
| `kind` | `spinX`, `spinY`, `spinZ` (a turn about the part's own X, Y or Z axis in Gran Turismo 3's axes, in degrees), `flipbook` (a chunk number), `wave` (a phase, 0 to 1), `other` |
| `type` | the animator's type number (2, 3, 4 spins; 5 flip-book; 7 wave) |
| `speed` | per second (degrees, chunks or phase) |
| `start` | the value at the start of a run |
| `first`, `end` | a flip-book's chunk numbers, `first` to `end` − 1 |

Under "moving parts", a node per moving node (extras `gt3r`: `node`, the GTM1 node, and `lod`),
and under it a node per draw, in the order drawn, named "node<N> draw <k>". Its extras `gt3r`
→ `draw`: `animator` (−1: a draw no animator moves), `placed` (the vertices are placed by the
node's matrix, their normals made unit length), `morph` (a fixed draw's weight of its second key
frame), `base` (a flip-book's chunk number of piece 0) and `pieces`. Each piece is a mesh in the
chunk's own space, its second key frame in attributes of their own, `_KEY1_POSITION`,
`_KEY1_NORMAL`, `_KEY1_TEXCOORD_0`, `_KEY1_RGB` and `_KEY1_ALPHA` (the color as floats, 1.0
for 0xFF), when it differs from the first.

- **Spin**: the draw node's matrix is the part's place before the turn; its child "turn" holds
  the piece and turns about the axis from the start angle, a key every eighth of a turn.
- **Flip-book**: a child per chunk number ("chunk <j>", extras `piece`), shown one at a time
  (scale 1, the others scale 0) by STEP keys, `first` to `end` − 1 and round again. A draw
  also carries any chunk another flip-book of the node draws with the same state (the game's
  flip-book reaches them when one step passes `end` by more than one chunk).
- **Wave**: a child per chunk of the range, shown one at a time, each with a morph target (its
  second key frame minus its first) whose weight goes from 0 to 1 while it is shown: the phase
  times the chunk count picks the chunk and the weight.
- **Fixed**: the piece on the draw node itself.

The file has one glTF animation, "moving parts", for every layer's parts (Blender plays one
animation at a time): as long as the longest cycle among the animators (a full turn, a run
through the chunks, the phase from 0 to 1), at most 60 seconds, each part's keys repeating its
own cycle until the end. In Blender, set the scene's end frame to the animation's length to see
it all. Reading back, the extras give every value; an animation made longer or shorter as a
whole (beyond half a frame at 24 frames a second) scales every animator's speed to match, and
an animator's `speed` in the layer's custom properties sets one alone. load_glb (a mod's
scenery) and load_glb_model without `moving` read the moving parts as they stand at the start.

### Color animations

A texture set's color (CLUT) animations rewrite palette entries over time: flashing lights,
signs, the start lights (docs/FORMATS.md "Tex1"). The layer's model textures show them at the
start of a run; the layer root's extras hold them (`colorSets`, one per texture set with
animations; load_glb_model's `clut_sets` reads them back):

| Key | Meaning |
|---|---|
| `firstTexture` | the model texture of the set's texture 0 |
| `animations` | per animation: `group` (0 runs from the course's load, 1 the start signal), `mode` (0 loop, 1 ping-pong, 2 once), `words` (colors per frame), `target` (where in the set's palette memory it writes), `seconds` (per frame; negative holds the animation there), `sources` (each frame's own field, kept as it is) |
| `records` | per texture it recolors: `texture` (in the set), `width`, `height`, `tcc` (the palette's alpha used), `cpsm` (how the palette's colors read), `texels` (a palette index per texel), `palette` (RGBA, 256), `source` (per palette entry, animation << 16 \| color, or −1) — the last three in base64 |

Each animation's **colors** are a picture: a column per color, a row per frame, the bytes as
stored (alpha 0x80 is opaque). It is the texture of a flat quad, 0.05 m a color, under the
layer's node "color animations" (below the course, extras `gt3r` → `colors`: `set`,
`animation`). Painting the picture changes the colors; they come back from it as it is.

### Road reflection

The road reflection (docs/dev/RACE.md "Wet-road reflection") takes two models and the course's
settings. A course `.glb` gets them (`course::glb_road_reflection`):

- from its `road_reflection` and `road_reflection_mask` layers when it has both (an exported
  course);
- else from its scenery's **roughness**: a surface reflects with strength
  clamp((0.5 − roughness) / 0.5, 0, 1): fully at 0 (smooth), not at 0.5 (Blender's default)
  and above. The mask is every reflecting surface, alpha-only, its vertex alpha that strength;
  with a `metallicRoughnessTexture` (roughness in green, times roughnessFactor), a texture of
  its own whose alpha is each texel's strength. The mirror is every other surface mirrored about
  the height of the reflecting surface under it (the nearest one where none is under it, on a
  grid of at least 2 m), triangles wholly below it left out. The passes over the scenery are
  in neither.

Both models are the kinds slots 9 and 13 hold, so they convert into those slots.
`WetRoad::load` takes them with the settings.

The settings, `[road_reflection]` in the course's settings file (Env0's fields in brackets):

| Key | Meaning |
|---|---|
| `blend` | `mix` ((picture − frame) × alpha + frame, 0x54) or `add` (picture × alpha + frame, 0x58), or the GS ALPHA byte (+0xC20) |
| `size` | the picture's width and height in pixels, 8 to 1024 (+0xC24, +0xC28) |
| `blur` | blur passes, 0 to 16 (+0xC2C) |
| `color`, `gain` | the composite's color (RGB) and gain, multiplied (+0xC10..+0xC18, +0xC1C; Gran Turismo 3's pass reads neither) |
| `fog`, `fog_distance`, `fog_visibility` | the picture's fog: RGB, distance A, minimum visibility b (1: none) (+0xC40 block) |
| `mirrored_cars` | the cars mirrored into the picture (+0x10 bit 16) |
| `lamp_streaks` | the cars' lamps' streaks (+0x10 bit 17) |
| `streak_color`, `streak_gain`, `streak_width`, `streak_cap`, `streak_length` | the streaks' RGB, gain, half width head-on and side-on, cap above the lamp's image and length below (+0xE60..+0xE7C) |

Keys left out keep their default: mix, 64 × 128, 1 blur pass, color 1 and gain 1, no fog, no
cars or streaks. An exported course's file holds every key, each value as it reads back exactly.

### Native data

An exported course carries what it takes to make each layer's GTM1 block again
(`course::native_json`, `course::native_source`): each material the packet it was built from, and
each layer what is not geometry.

A material's extras `gt3r` → `native` (one material per scene primitive, a primitive per draw of a
packet):

| Key | Meaning |
|---|---|
| `chunk` | the chunk's flags (its kind) |
| `mat` | the packet's material and texture field (low 9 bits: texture + 1; above: material + 1) |
| `gif` | the packet's GIF tag words |
| `attributes` | the vertex data it has besides positions: `key1Position`, `normal`, `key1Normal`, `color`, `key1Color`, `uv`, `key1Uv`, `envNormal` |
| `set` | the texture set number its node program selects (an index into the LOD 0 set table) |
| `alpha` | the GS ALPHA mode and FIX byte |
| `fbMask` | the frame buffer mask (8 hex digits) |
| `alphaTest` | on, method, reference, fail action |
| `destAlphaTest`, `depthWrite`, `depthTest`, `cull` | 1 or 0 |
| `fog` | the fog color, when the program sets one |
| `envC0`, `envC1` | the environment pass colors (RGBA) |
| `point` | the panorama point, when set |

A layer root's extras `gt3r` → `native`: `nodes` (the node count), `materials` (the 0x50-byte
lighting material records, base64), `texsets` (the texture sets as stored, base64), `texsetTable`
and `lodTables` (the set tables), and for the moving parts `moving`: `nodes` (per moving node its
`node`, bounding `sphere` and `program`, each op an object `code`, `operands` (base64) and
`skipTo`; a file of an older form has `[code, operands, skip]`, read the same) and
`animators` (per animator its `targets`, `[node, op]` pairs).

Reading a layer back (load_glb_model with `native`), every mesh becomes the program of its node:
a box cull around the mesh, then per primitive the ops that set its state and a draw of a chunk of
its own, its triangles in strips of at most 64 vertices a packet (32 with a second key frame). A
moving node keeps its program; the chunks it draws are made from its parts and numbered after
the others, its draw ops and its flip-books' chunk numbers (first, end and start) moved with
them. The block draws the same triangles in the same states as the course it came from.

The texture sets come back as they were, except where a texture's picture changed
(`course::edit_texture_set`): a model texture named for a set's record ("set<blob>_<record>")
whose picture is not what the record decodes to is made again from the picture, at the
picture's size (the power of two at or below each side, at most 1024), in the record's format,
its mip levels from the picture as well (each texel the mean of the picture's texels it covers,
color weighted by alpha). A REGION_CLAMP or REGION_REPEAT region is scaled with the texture
(texture coordinates are fractions of its size). An indexed texture gets palettes of its own,
quantized from the picture (16 or 256 colors), so the textures that shared its old ones keep
them; palettes no texture reads any longer are dropped with their color animations. A set with a
changed texture is laid out afresh.

### PS2 limits

A converted course is then measured against what the game loads (`course::check_ps2_limits`),
the limits taken from the disc's own courses (`course::Ps2Limits`):

- a texture set taking more GS memory than the disc's largest set;
- the sets of a layer (a course slot) together taking more than that slot's most on the disc;
- the sets of the whole course together taking more than the disc's most;
- the file larger than the disc's largest course file.

Each limit passed is reported, and the course is written as it is: the limits are soft, since
an emulator may load more than the PS2 does. Every texture smaller in the file than its picture
(a picture larger than 1024 or with a side that is not a power of two) keeps the picture as a
texture pack picture (docs/MODDING.md "Texture packs") under the key of the texture as written,
so this engine shows it at its full size.

# Motion blur

The Full lighting passes (`CinemaPass`, tier 2) blur what moves across the
picture by its screen-space velocity, the way a camera's shutter does. It runs
after the temporal anti-aliasing or the temporal upscaling and the depth of
field, at the picture's own size, before the bloom. It is off in Original and
Enhanced lighting.

## Settings

| `config.ini [video]` | Default | Effect |
|---|---|---|
| `motion_blur` | `light` | `off`: none. `light`: 0.4 of the full amount (shutter, longest blur and the cap on cars all scaled by 0.4). `full`: the whole amount. |

The amount scales three things (`CinemaPass::encode`, `mblur_*`):

- the shutter: `amount × clamp((1/120 s) / frame time, 0.25, 1.8)`, × 0.65 on
  on-board cameras;
- the longest blur: `amount × 0.028` of the picture's width (0.017 on board);
- the longest blur on cars: `amount × 0.0045` (0.0032 on board), so the car
  the camera follows stays readable while the road and the scenery stream past.

## Passes

```
half_prep        half_vel_      scene's half size, RG16F: the largest of each
                                2x2 velocities, scaled by the shutter and capped
mblur_tile  (0)  mblur_tile_    one texel per 16 x 16 scene pixels: the largest
                                velocity of the 8 x 8 half_vel_ texels under it
mblur_tile  (2)  mblur_neigh_   the largest among each tile and its 8 neighbors
mblur (MBLUR_HALF) mblur_half_  half the picture's size, RGBA16F: the gather,
                                rgb the blur, a its share
mblur_comp       picture        the blur laid over the full-size picture
```

**Tiles.** One pass reads the half-size velocities straight into the 16 x 16
tiles; the neighbor pass then spreads each tile's largest velocity one tile
around, so a fast object's blur reaches past its own outline. The tiles are
built at the scene's size, so with temporal upscaling they stay at the reduced
size.

**Gather** (`cinema_mblur.frag` with `MBLUR_HALF`). One fragment per 2 x 2
pixels of the picture takes 8 to 16 taps, one for every 1.5 pixels of blur,
along the tile's dominant velocity. The tile lookup and the taps are jittered
by interleaved gradient noise, so tile edges leave no seams and the steps
between taps melt into grain that the next passes soften. Each tap is weighted
by depth: what is in front blurs over what is behind, not the other way. Car
pixels (material class ≥ 0.65 in `aux_vm_`) use their own velocity rather than
the tile's, so the scenery behind them does not smear over them. The output's
alpha is the blur's share, `smoothstep(0.9, 3.0, blur in pixels)`: under about
one pixel of blur nothing changes.

**Composite** (`cinema_mblur_comp.frag`). Each pixel of the picture takes the
four half-size blur texels around it, weighted by their nearness (bilinear) and
by how close their depth is to the pixel's own (a Gaussian over
`max(0.12 × depth, 0.15)` units). That keeps the blur of what lies behind a sharp
edge, a car's outline or a post, from spreading over it.

The composite is alpha-blended onto the picture in place (`SRC_ALPHA`,
`ONE_MINUS_SRC_ALPHA`, the picture's alpha kept), like the depth of field's,
rather than written into the other HDR target. At 4K this pass is bound by
memory, so what it does not touch matters:

- none of the four blurs (share under 1/512): the fragment is discarded, and
  the picture is neither read nor written there;
- none of the four lies at the pixel's depth (weights under 0.05, a part
  thinner than a half-size texel, such as an antenna or a post): discarded too,
  so the pixel stays sharp;
- no full-size copy of the picture is made.

### Why half size

The blur itself is soft: a quarter of the pixels can compute it. The full-size
gather this replaced spent 6 to 12 taps per pixel; the half-size gather spends
8 to 16 taps per texel, a quarter as many texels, so it can afford more taps
and finer steps along long blurs. The full-size composite keeps what must stay
sharp, sharp.

## Measured

RTX 2000 Ada (70 W), Windows, Vulkan; Route 5 at night, chase camera at speed,
6 cars, Full lighting without ray tracing, `render_scale = 3.0` on a 1280 x 720
window (3840 x 2160), `msaa = 1`, `motion_blur = light`. The machine was
shared with other builds: the figures are indicative. Each pass was repeated
20 times in one frame (`MESURE_*` below, removed since) and the per-pass cost
taken from the slope against a frame without repeats.

| Motion blur at 3840 x 2160 | Cost per frame |
|---|---|
| Previous: full-size gather into a copy of the picture | about 1.10 ms |
| Now: tiles, half-size gather and blended composite | about 0.82 ms |
| of which the tiles and the gather | about 0.45 ms |
| of which the composite | about 0.40 ms |

With temporal upscaling the blur runs at the picture's size as well, after the
reconstruction; only its tiles are built at the scene's reduced size, so the
saving is the same there.

Pictures, against the previous version at 1920 x 1080 (`render_scale = 1.5`),
over consecutive frames: mean difference 0.45 of 255 with `light` and 0.68 with
`full` (Route 5, chase camera, night), 1.45 with `full` (Tsukuba, TV camera,
day), 0.60 with `light` and `upscaling = quality` (Tsukuba wet). The
differences lie along the blur only: long blurs on the road, the kerbs and the
grass show fewer steps between taps, and the followed car is unchanged.

## Diagnosis

There is no diagnostic variable for the blur. To see it alone, set
`motion_blur = full` and compare against `off` on a replay at speed. The costs
above were measured by drawing the blur's passes 60 times in one frame, in a
build made for the measurement only.

## Known limits

- The share fades the blur in between 0.9 and 3 pixels: a very slow pan stays
  sharp rather than half-blurred.
- A part thinner than a half-size texel next to a large blur stays sharp
  rather than blurring with what lies behind it.
- The blur follows one velocity per tile neighborhood: two objects crossing in
  different directions inside 48 x 48 scene pixels blur along the faster one.
- Where the whole picture moves (the scenery at speed), the composite still
  reads and writes most of the picture once. Folding it into the final
  composite pass (`cinema_composite.frag`) would remove that, at the price of
  the bloom seeing the unblurred picture.

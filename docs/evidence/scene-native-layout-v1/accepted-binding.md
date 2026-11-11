# Accepted scene binding (native-layout v1)

Status correction: the user confirmed that this capture came from a simulator, and
that v53 also fails to launch on the real PSV with no device log. The final switched
configuration was accepted visually in the simulator, **not on hardware**. It remains
frozen in `aot diagnostic-v54`; this is not a new measurement or a device acceptance.
See `../vita-launch-v54-v1/README.md`. The original capture and accepted-state.json are
preserved unchanged; earlier on-device descriptions were a provenance error.

Evidence:

- `docs/evidence/scene-native-layout-v1/accepted-v53-capture-v1/aot.log`
  (30207 bytes, sha256 `eaab462cf95d9032a839a815e6d97c32c716932b4c907c28ee55d65c2b243b4a`)
- `docs/evidence/scene-native-layout-v1/accepted-v53-capture-v1/accepted-state.json`
- User confirmation: "最后的切换完全与龙身体拟合，以最后切换为准，其余切换可删掉；所有纹理包括龙目测不匹配"
  (the accepted-state record summarises this as: final switched configuration fits the
  dragon body; all textures visually mismatched; no texture acceptance).

## Exact accepted state (from the saved log)

```
[gxm-scene] weights: source=ASSET f32 (direct node rows), effective coverage 10512/10512; SELECT switches to derived
[gxm-scene] pivots: source=own-vertices variant=7 signs=(---) bbox x=[5.608,118.978] y=[1.575,40.401] z=[12.196,114.482] edges drawn=55 measured_only=yes
[gxm-scene] skin bound: 10363 of 10512 vertices moved, max |delta|=2.632 raw, weights=asset f32, animation=on (procedural)
```

- Weights: the original asset `f32` table, direct node rows, coverage 10512/10512.
- Pivots: `own-vertices` (the dominant-vertex centroid per node), measured-only bone edges
  (55 drawn).  The logged `variant=7 signs=(---)` is **inert** for own-vertices: own-vertices
  does not use the axis variant and this is **not** the chain fit, not `chain-fit7`, and not
  a proof of the original pivot positions.
- Animation: procedural (`on (procedural)`).  This is not the asset's own motion.

## Why these numbers are usable

- The f32 weights were parsed from the complete FVF: 4 x f32 per mesh0 vertex, direct node
  row numbers, and the f32 output bit pattern was guaranteed (the u8 weight bytes are a
  legacy bridge and are not an input to asset skinning).
- The pivot table is the dominant-vertex centroid computed from those corrected full-asset
  weights.  It is not comparable to the earlier v43 wrong-index centroid.  The pack records
  56 direct rows for the accepted capture.
- The user validated the **deformation alignment** of the final switched configuration, not
  mathematical equivalence with the original game joints.  No claim of joint equivalence
  is made here.

## Not accepted / still open

- Textures: all textures, including the dragon, were visually mismatched.  No texture pass.
- UVs and scene layout: not accepted and not fixed by this binding.
- The original pivot positions, the chain fit, and any axis-sign variant remain unproven.

## v54 code consequence

The scene starts in this state; the user no longer switches anything.  R1/L1 (axis variant),
SQUARE (pivot source), TRIANGLE (measured filter) and SELECT (asset/derived weights) are
removed.  CROSS still freezes/resumes the procedural motion for the still comparison, the
right stick still orbits, and L+R+START still exits.  The derived nearest-bone table is kept
only as recorded, non-selectable history; a missing or incomplete asset f32 table refuses the
scene instead of falling back to it.

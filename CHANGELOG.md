# Changelog

## 0.1.0
- L2 spherical-harmonics probe field in a toroidal clipmap (CPU resolved), engine-agnostic core.
- Per-probe distance maps for leak-resistant lookups, confidence fallback between clipmap levels.
- Sky, emissive and directional/point light contribution; optional importance sampling and temporal accumulation.
- `GISettings`: quality presets (Low/Medium/High/Ultra), reflected field table, ini round-trip, cost estimate.
- CPU GTAO reference (toggleable, indirect-only) with GLSL passes for raylib.
- `TriScene`: tinybvh-backed scene queries.
- Atlas packing + GLSL sampling include; headless tests and benchmark; raylib example.

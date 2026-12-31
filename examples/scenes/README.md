# Broken scene corpus

21 small `.scene` files, each deliberately broken for one expected rule
(named in the first comment line). Every file is detected by
`sang scene check` (non-zero exit and the expected rule in `--json`), while
`examples/street/street.scene` stays clean.

| File | Rule |
|---|---|
| `01_missing_model.scene` | `model_missing` |
| `02_invalid_model.scene` | `model_invalid` |
| `03_missing_clip.scene` | `clip_missing` |
| `04_unknown_reference.scene` | `unknown_reference` |
| `05_duplicate_id.scene` | `duplicate_id` |
| `06_invalid_property.scene` | `invalid_property` |
| `07_bad_type.scene` | `invalid_property` |
| `08_bad_exception.scene` | `invalid_exception` |
| `09_orphan_override.scene` | `prefab_override_orphan` |
| `10_floating.scene` | `floating_object` |
| `11_sunk.scene` | `sunk_object` |
| `12_overlap.scene` | `overlap` |
| `13_halo_no_light.scene` | `halo_without_light` |
| `14_light_no_fixture.scene` | `light_without_fixture` |
| `15_water_above_rim.scene` | `water_unretained` |
| `16_suspicious_scale.scene` | `suspicious_scale` |
| `17_outside_world.scene` | `outside_world` |
| `18_triangle_budget.scene` | `triangle_budget` |
| `19_light_budget.scene` | `light_budget` |
| `20_row_bad_spacing.scene` | `invalid_property` |
| `21_halo_no_source.scene` | `halo_without_source` |

Paths inside these files are relative to `examples/scenes/broken/`. Run
`./scripts/verify-scenes` to check the whole corpus through the CLI.

Through `sang-mcp` the `../../../` asset paths are refused by design. The MCP
contract test (`scripts/mcp_contracts.py`, see `docs/api/mcp.md`) checks each
file in a copy whose asset paths are rewritten into a fresh root.
# SANG API Reference

Package sang, namespace sang, library with no entry point.
All items below are pub in sang/*.blood.

### Simulation - Fixed Timestep - engine.blood

| Item | Kind | Signature |
|---|---|---|
| TICKS_PER_SECOND | const | pub const TICKS_PER_SECOND: u64 = 60u64 |
| FRAME_NS | const | pub const FRAME_NS: u64 = 16_666_667u64 |
| FIXED_DT | const | pub const FIXED_DT: f32 = 0.016_666_667f32 |
| Input | enum | pub enum Input |
| EngineState | struct | pub struct EngineState |
| apply_input | fn | pub fn apply_input(mut s: EngineState, input: Input) -> EngineState |
| tick | fn | pub fn tick(mut s: EngineState) -> EngineState |
| toggle_pause | fn | pub fn toggle_pause(mut s: EngineState) -> EngineState |
| same_state | fn | pub fn same_state(a: EngineState, b: EngineState) -> bool |

### Simulation - Fixed Clock - fixed_clock.blood

| Item | Kind | Signature |
|---|---|---|
| FixedClock | struct | pub struct FixedClock |
| FixedAdvance | struct | pub struct FixedAdvance |
| fixed_clock | fn | pub fn fixed_clock(now_ns: u64, max_steps: u64) -> FixedClock |
| fixed_reset | fn | pub fn fixed_reset(clock: FixedClock, now_ns: u64) -> FixedClock |
| advance_fixed | fn | pub fn advance_fixed(mut clock: FixedClock, now_ns: u64) -> (FixedClock, ... |

### Simulation - 2D Collisions (XZ plane) - collision.blood

| Item | Kind | Signature |
|---|---|---|
| COLLISION_GRID_CELLS | const | pub const COLLISION_GRID_CELLS: u64 = 128u64 |
| COLLISION_GRID_MAX_CELLS | const | pub const COLLISION_GRID_MAX_CELLS: u64 = 256u64 |
| COLLISION_RESOLVE_ITERATIONS | const | pub const COLLISION_RESOLVE_ITERATIONS: u64 = 8u64 |
| COLLISION_MOVE_ITERATIONS | const | pub const COLLISION_MOVE_ITERATIONS: u64 = 8u64 |
| COLLISION_TOUCH_EPS | const | pub const COLLISION_TOUCH_EPS: f32 = 0.00001f32 |
| CollisionCircle | struct | pub struct CollisionCircle |
| CollisionAabb | struct | pub struct CollisionAabb |
| CollisionHit | struct | pub struct CollisionHit |
| CollisionShape | enum | pub enum CollisionShape |
| CollisionWorld | struct | pub struct CollisionWorld |
| collision_circle | fn | pub fn collision_circle(x: f32, z: f32, radius: f32) -> CollisionCircle |
| collision_aabb | fn | pub fn collision_aabb(min_x: f32, min_z: f32, max_x: f32, max_z: f32) -> ... |
| collision_aabb_normalize | fn | pub fn collision_aabb_normalize(box: CollisionAabb) -> CollisionAabb |
| circles_overlap | fn | pub fn circles_overlap(a: CollisionCircle, b: CollisionCircle) -> bool |
| closest_point_aabb | fn | pub fn closest_point_aabb(x: f32, z: f32, box_in: CollisionAabb) -> (f32, f32) |
| circle_aabb_overlap | fn | pub fn circle_aabb_overlap(circle: CollisionCircle, box_in: CollisionAabb) -> ... |
| aabb_overlap | fn | pub fn aabb_overlap(a_in: CollisionAabb, b_in: CollisionAabb) -> bool |
| circle_contains_point | fn | pub fn circle_contains_point(circle: CollisionCircle, x: f32, z: f32) -> bool |
| circle_contains_circle | fn | pub fn circle_contains_circle(outer: CollisionCircle, inner: CollisionCircle) ... |
| aabb_contains_point | fn | pub fn aabb_contains_point(box_in: CollisionAabb, x: f32, z: f32) -> bool |
| aabb_contains_aabb | fn | pub fn aabb_contains_aabb(outer_in: CollisionAabb, inner_in: CollisionAabb) -> ... |
| aabb_contains_circle | fn | pub fn aabb_contains_circle(box_in: CollisionAabb, circle: CollisionCircle) -> ... |
| circle_circle_normal | fn | pub fn circle_circle_normal(moving: CollisionCircle, obstacle: CollisionCircle) ... |
| circle_aabb_normal | fn | pub fn circle_aabb_normal(circle: CollisionCircle, box_in: CollisionAabb) -> ... |
| sweep_circle_circle | fn | pub fn sweep_circle_circle(from_x: f32, from_z: f32, dx: f32, dz: f32, radius: ... |
| sweep_circle_aabb | fn | pub fn sweep_circle_aabb(from_x: f32, from_z: f32, dx: f32, dz: f32, radius: ... |
| ray_circle | fn | pub fn ray_circle(origin_x: f32, origin_z: f32, dx: f32, dz: f32, circle: ... |
| ray_aabb | fn | pub fn ray_aabb(origin_x: f32, origin_z: f32, dx: f32, dz: f32, box_in: ... |
| segment_aabb | fn | pub fn segment_aabb(ax: f32, az: f32, bx: f32, bz: f32, box: CollisionAabb) -> ... |
| resolve_circle_circle | fn | pub fn resolve_circle_circle(x: f32, z: f32, radius: f32, obstacle: ... |
| resolve_circle_aabb | fn | pub fn resolve_circle_aabb(x: f32, z: f32, radius: f32, box_in: CollisionAabb) ... |
| clamp_circle_to_aabb | fn | pub fn clamp_circle_to_aabb(x: f32, z: f32, radius: f32, bounds_in: ... |
| collision_world_new | fn | pub fn collision_world_new(cell_size: f32) -> CollisionWorld |
| collision_world_new_bounds | fn | pub fn collision_world_new_bounds(cell_size: f32, origin_x: f32, origin_z: f32, ... |
| add_circle | fn | pub fn add_circle(mut world: CollisionWorld, circle: CollisionCircle) -> u64 |
| add_box | fn | pub fn add_box(mut world: CollisionWorld, box: CollisionAabb) -> u64 |
| world_clear | fn | pub fn world_clear(mut world: CollisionWorld) -> () |
| world_count | fn | pub fn world_count(world: CollisionWorld) -> u64 |
| collision_world_count | fn | pub fn collision_world_count(world: CollisionWorld) -> u64 |
| world_collider | fn | pub fn world_collider(world: CollisionWorld, index: u64) -> ... |
| world_set_bounds | fn | pub fn world_set_bounds(mut world: CollisionWorld, bounds: CollisionAabb) -> () |
| world_clear_bounds | fn | pub fn world_clear_bounds(mut world: CollisionWorld) -> () |
| query_circle | fn | pub fn query_circle(world: CollisionWorld, x: f32, z: f32, radius: f32) -> ... |
| sweep_circle | fn | pub fn sweep_circle(world: CollisionWorld, from_x: f32, from_z: f32, dx: f32, ... |
| sweep_circle_world | fn | pub fn sweep_circle_world(world: CollisionWorld, from_x: f32, from_z: f32, dx: ... |
| raycast | fn | pub fn raycast(world: CollisionWorld, origin_x: f32, origin_z: f32, dx: f32, ... |
| resolve_circle_world | fn | pub fn resolve_circle_world(world: CollisionWorld, x: f32, z: f32, radius: f32) ... |
| move_circle | fn | pub fn move_circle(world: CollisionWorld, x: f32, z: f32, dx: f32, dz: f32, ... |

### Simulation - Procedural Terrain - procgen.blood

| Item | Kind | Signature |
|---|---|---|
| PROC_TERRAIN_MAX_CELLS | const | pub const PROC_TERRAIN_MAX_CELLS: u64 = 160u64 |
| ProcTerrainConfig | struct | pub struct ProcTerrainConfig |
| ProcGenError | enum | pub enum ProcGenError |
| procgen_error_message | fn | pub fn procgen_error_message(err: ProcGenError) -> str |
| proc_terrain_validate | fn | pub fn proc_terrain_validate(cfg: ProcTerrainConfig) -> () fails |
| proc_terrain_vertex_count | fn | pub fn proc_terrain_vertex_count(cfg: ProcTerrainConfig) -> u64 |
| proc_terrain_triangle_count | fn | pub fn proc_terrain_triangle_count(cfg: ProcTerrainConfig) -> u64 |
| proc_hash_u64 | fn | pub fn proc_hash_u64(x: u64) -> u64 |
| proc_hash_u32 | fn | pub fn proc_hash_u32(x: u32) -> u32 |
| proc_value_noise2 | fn | pub fn proc_value_noise2(seed: u64, x: f32, z: f32) -> f32 |
| proc_fbm2 | fn | pub fn proc_fbm2(seed: u64, x: f32, z: f32, octaves: u64) -> f32 |
| proc_terrain_height | fn | pub fn proc_terrain_height(cfg: ProcTerrainConfig, x: f32, z: f32) -> f32 |
| proc_terrain_material | fn | pub fn proc_terrain_material() -> GlbMaterial |
| proc_terrain_scene | fn | pub fn proc_terrain_scene(cfg: ProcTerrainConfig) -> GlbStaticScene fails |

### Camera - Perspective - camera.blood

| Item | Kind | Signature |
|---|---|---|
| Camera | struct | pub struct Camera |
| Projected | struct | pub struct Projected |
| default_camera | fn | pub fn default_camera() -> Camera |
| invalid_projected | fn | pub fn invalid_projected() -> Projected |
| view_projection | fn | pub fn view_projection(camera: Camera, width: f32, height: f32) -> math.Mat4 |
| project_point | fn | pub fn project_point(vp: math.Mat4, point: math.Vec3, width: f32, height: f32) ... |

### Camera - Isometric Orthographic - ortho_camera.blood

| Item | Kind | Signature |
|---|---|---|
| OrthoCamera | struct | pub struct OrthoCamera |
| GroundBase | struct | pub struct GroundBase |
| iso_camera | fn | pub fn iso_camera(target: math.Vec3, distance: f32, half_height: f32) -> ... |
| ortho_camera | fn | pub fn ortho_camera(eye: math.Vec3, target: math.Vec3, up: math.Vec3, ... |
| ortho_view_projection | fn | pub fn ortho_view_projection(cam: OrthoCamera, width: f32, height: f32) -> ... |
| ground_base | fn | pub fn ground_base(cam: OrthoCamera) -> GroundBase |
| ground_move | fn | pub fn ground_move(base: GroundBase, right: f32, forward: f32) -> math.Vec3 |
| ground_input_vector | fn | pub fn ground_input_vector(cam: OrthoCamera, right: f32, forward: f32) -> ... |
| ortho_follow | fn | pub fn ortho_follow(cam: OrthoCamera, new_target: math.Vec3) -> OrthoCamera |

### Camera - Dynamic Orbit - orbit_camera.blood

| Item | Kind | Signature |
|---|---|---|
| ORBIT_PITCH_GUARD_MIN_RAD | const | pub const ORBIT_PITCH_GUARD_MIN_RAD: f32 = 0.017453292f32 |
| ORBIT_PITCH_GUARD_MAX_RAD | const | pub const ORBIT_PITCH_GUARD_MAX_RAD: f32 = 1.5533430f32 |
| ORBIT_SNAP_EPS | const | pub const ORBIT_SNAP_EPS: f32 = 0.0001f32 |
| OrbitError | enum | pub enum OrbitError |
| OrbitLimits | struct | pub struct OrbitLimits |
| OrbitCamera | struct | pub struct OrbitCamera |
| orbit_dir | fn | pub fn orbit_dir(yaw_rad: f32, pitch_rad: f32) -> math.Vec3 |
| orbit_yaw_delta_shortest | fn | pub fn orbit_yaw_delta_shortest(from: f32, to: f32) -> f32 |
| orbit_wrap_yaw | fn | pub fn orbit_wrap_yaw(yaw_rad: f32) -> f32 |
| orbit_camera | fn | pub fn orbit_camera(target: math.Vec3, yaw_rad: f32, pitch_rad: f32, distance: ... |
| orbit_to_ortho | fn | pub fn orbit_to_ortho(cam: OrbitCamera) -> OrthoCamera |
| orbit_set_target | fn | pub fn orbit_set_target(mut cam: OrbitCamera, target: math.Vec3) -> OrbitCamera ... |
| orbit_request_yaw | fn | pub fn orbit_request_yaw(mut cam: OrbitCamera, yaw_rad: f32) -> OrbitCamera ... |
| orbit_request_pitch | fn | pub fn orbit_request_pitch(mut cam: OrbitCamera, pitch_rad: f32) -> OrbitCamera ... |
| orbit_request_zoom | fn | pub fn orbit_request_zoom(mut cam: OrbitCamera, zoom: f32) -> OrbitCamera fails |
| orbit_set_distance | fn | pub fn orbit_set_distance(mut cam: OrbitCamera, distance: f32) -> OrbitCamera ... |
| orbit_set_half_height | fn | pub fn orbit_set_half_height(mut cam: OrbitCamera, half_height: f32) -> ... |
| orbit_clamp_to_limits | fn | pub fn orbit_clamp_to_limits(mut cam: OrbitCamera, limits: OrbitLimits) -> ... |
| orbit_step | fn | pub fn orbit_step(mut cam: OrbitCamera, dt: f32, speed: f32) -> OrbitCamera |

### Input - Native Mouse and Picking - mouse.blood

| Item | Kind | Signature |
|---|---|---|
| MouseButton | enum | pub enum MouseButton |
| MouseState | struct | pub struct MouseState |
| mouse_state_init | fn | pub fn mouse_state_init() -> MouseState |
| mouse_handle_event | fn | pub fn mouse_handle_event(state: MouseState, ev: ui.engine.HostEvent) -> ... |
| mouse_handle_events | fn | pub fn mouse_handle_events(state: MouseState, events: [ui.engine.HostEvent], ... |
| PollMouseResult | struct | pub struct PollMouseResult |
| poll_window_mouse | fn | pub fn poll_window_mouse<Msg>( |
| mouse_event_move | fn | pub fn mouse_event_move(x: f32, y: f32, t_ns: u64) -> ui.engine.HostEvent |
| mouse_event_down | fn | pub fn mouse_event_down(x: f32, y: f32, button: MouseButton, t_ns: u64) -> ... |
| mouse_event_up | fn | pub fn mouse_event_up(x: f32, y: f32, button: MouseButton, t_ns: u64) -> ... |
| pick_ray_ortho | fn | pub fn pick_ray_ortho(cam: OrthoCamera, sx: f32, sy: f32, width: f32, height: ... |
| pick_xz | fn | pub fn pick_xz(cam: OrthoCamera, sx: f32, sy: f32, width: f32, height: f32) -> ... |
| pick_dash_direction | fn | pub fn pick_dash_direction(cam: OrthoCamera, sx: f32, sy: f32, width: f32, ... |

### Input - Interaction Helpers - interaction.blood

| Item | Kind | Signature |
|---|---|---|
| UiRect | struct | pub struct UiRect |
| ui_rect_contains | fn | pub fn ui_rect_contains(r: UiRect, x: f32, y: f32) -> bool |
| PointerEdges | struct | pub struct PointerEdges |
| pointer_edges | fn | pub fn pointer_edges(prev: MouseState, next: MouseState) -> PointerEdges |
| hotbar_slot_at | fn | pub fn hotbar_slot_at(x: f32, y: f32, width: f32, height: f32, count: u64, ... |
| list_index_at | fn | pub fn list_index_at(x: f32, y: f32, w: f32, item_h: f32, gap: f32, count: u64, ... |
| ListNav | struct | pub struct ListNav |
| list_nav_new | fn | pub fn list_nav_new(count: u64) -> ListNav |
| list_nav_clamp | fn | pub fn list_nav_clamp(nav: ListNav, index: u64) -> ListNav |
| list_nav_move | fn | pub fn list_nav_move(nav: ListNav, delta: i64) -> ListNav |
| EV_KEY | const | pub const EV_KEY: u32 = 7u32 |
| EV_TEXT | const | pub const EV_TEXT: u32 = 8u32 |
| EV_KEY_UP | const | pub const EV_KEY_UP: u32 = 18u32 |
| KEY_TAB | const | pub const KEY_TAB: i32 = 9i32 |
| KEY_ENTER | const | pub const KEY_ENTER: i32 = 13i32 |
| KEY_ESCAPE | const | pub const KEY_ESCAPE: i32 = 27i32 |
| KEY_UP | const | pub const KEY_UP: i32 = 63232i32 |
| KEY_DOWN | const | pub const KEY_DOWN: i32 = 63233i32 |
| KEY_LEFT | const | pub const KEY_LEFT: i32 = 63234i32 |
| KEY_RIGHT | const | pub const KEY_RIGHT: i32 = 63235i32 |
| KEY_F12 | const | pub const KEY_F12: i32 = 63247i32 |
| key_event_named | fn | pub fn key_event_named(code: i32, mods: u32, t_ns: u64) -> ui.engine.HostEvent |
| key_event_text | fn | pub fn key_event_text(code: i32, mods: u32, t_ns: u64) -> ui.engine.HostEvent |
| key_event_up | fn | pub fn key_event_up(code: i32, t_ns: u64) -> ui.engine.HostEvent |

### Debug - Metrics - debug.blood

| Item | Kind | Signature |
|---|---|---|
| DEBUG_RING_CAP | const | pub const DEBUG_RING_CAP: u64 = 128u64 |
| DEBUG_SAMPLE_NS | const | pub const DEBUG_SAMPLE_NS: u64 = 500_000_000u64 |
| DEBUG_GPU_SAMPLE_NS | const | pub const DEBUG_GPU_SAMPLE_NS: u64 = 2_000_000_000u64 |
| DebugState | struct | pub struct DebugState |
| decimal_1 | fn | pub fn decimal_1(value_times_10: u64) -> str |
| refresh_fps | fn | pub fn refresh_fps(mut d: DebugState, now_ns: u64) -> DebugState |
| record_present | fn | pub fn record_present(mut d: DebugState, now_ns: u64, submit_us: u64, ... |
| sample_process | fn | pub fn sample_process(mut d: DebugState, now_ns: u64, tick: u64) -> DebugState ... |
| sample_gpu | fn | pub fn sample_gpu(mut d: DebugState, now_ns: u64) -> DebugState needs |

### Assets - glTF 2.0 Loader - glb.blood

| Item | Kind | Signature |
|---|---|---|
| GLB_MAGIC | const | pub const GLB_MAGIC: u32 = 0x46546C67u32 |
| GLB_CHUNK_JSON | const | pub const GLB_CHUNK_JSON: u32 = 0x4E4F534Au32 |
| GLB_CHUNK_BIN | const | pub const GLB_CHUNK_BIN: u32 = 0x004E4942u32 |
| GLB_TEXTURE_NONE | const | pub const GLB_TEXTURE_NONE: u64 = 0xFFFFFFFFFFFFFFFFu64 |
| GlbError | enum | pub enum GlbError |
| glb_error_message | fn | pub fn glb_error_message(err: GlbError) -> str |
| GlbComponent | enum | pub enum GlbComponent |
| GlbAccessorView | struct | pub struct GlbAccessorView |
| GlbFile | struct | pub struct GlbFile |
| GlbInfo | struct | pub struct GlbInfo |
| GlbNode | struct | pub struct GlbNode |
| GlbAnimPath | enum | pub enum GlbAnimPath |
| GlbChannel | struct | pub struct GlbChannel |
| GlbAnimation | struct | pub struct GlbAnimation |
| GlbClipInfo | struct | pub struct GlbClipInfo |
| GlbMeshData | struct | pub struct GlbMeshData |
| GlbModel | struct | pub struct GlbModel |
| GlbPose | struct | pub struct GlbPose |
| GlbSkinned | struct | pub struct GlbSkinned |
| glb_parse | fn | pub fn glb_parse(move bytes: Vec<u8>) -> GlbFile fails |
| glb_load_file | fn | pub fn glb_load_file(path: str) -> GlbFile needs |
| glb_accessor_view | fn | pub fn glb_accessor_view(file: GlbFile, index: u64) -> GlbAccessorView fails |
| glb_info | fn | pub fn glb_info(file: GlbFile) -> GlbInfo fails |
| glb_clip_infos | fn | pub fn glb_clip_infos(file: GlbFile) -> Vec<GlbClipInfo> fails |
| glb_load_model | fn | pub fn glb_load_model(file: GlbFile) -> GlbModel fails |
| glb_load_model_textured | fn | pub fn glb_load_model_textured(file: GlbFile) -> GlbModel fails |
| glb_load_model_file | fn | pub fn glb_load_model_file(path: str) -> GlbModel needs |
| glb_load_model_file_textured | fn | pub fn glb_load_model_file_textured(path: str) -> GlbModel needs |
| GlbMaterial | struct | pub struct GlbMaterial |
| GlbScenePrimitive | struct | pub struct GlbScenePrimitive |
| GlbStaticScene | struct | pub struct GlbStaticScene |
| glb_load_scene | fn | pub fn glb_load_scene(file: GlbFile) -> GlbStaticScene fails |
| glb_load_scene_file | fn | pub fn glb_load_scene_file(path: str) -> GlbStaticScene needs |
| glb_scene_bounds | fn | pub fn glb_scene_bounds(scene: GlbStaticScene) -> (math.Vec3, math.Vec3) fails |
| GlbRiggedPrimitive | struct | pub struct GlbRiggedPrimitive |
| GlbRiggedScene | struct | pub struct GlbRiggedScene |
| GlbSkinnedRiggedPrimitive | struct | pub struct GlbSkinnedRiggedPrimitive |
| GlbSkinnedRiggedScene | struct | pub struct GlbSkinnedRiggedScene |
| glb_load_rigged_scene | fn | pub fn glb_load_rigged_scene(file: GlbFile) -> GlbRiggedScene fails |
| glb_load_rigged_scene_textured | fn | pub fn glb_load_rigged_scene_textured(file: GlbFile) -> GlbRiggedScene fails |
| glb_load_rigged_scene_file | fn | pub fn glb_load_rigged_scene_file(path: str) -> GlbRiggedScene needs |
| glb_load_rigged_scene_file_textured | fn | pub fn glb_load_rigged_scene_file_textured(path: str) -> GlbRiggedScene needs |
| glb_rigged_scene_clips | fn | pub fn glb_rigged_scene_clips(scene: GlbRiggedScene) -> Vec<GlbClipInfo> |
| glb_rigged_scene_find_clip | fn | pub fn glb_rigged_scene_find_clip(scene: GlbRiggedScene, name: str) -> u64 fails |
| glb_rigged_scene_bind_pose | fn | pub fn glb_rigged_scene_bind_pose(scene: GlbRiggedScene) -> GlbPose fails |
| glb_rigged_scene_pose_clip_at | fn | pub fn glb_rigged_scene_pose_clip_at(scene: GlbRiggedScene, clip: u64, ... |
| glb_rigged_scene_pose_blend_clips | fn | pub fn glb_rigged_scene_pose_blend_clips(scene: GlbRiggedScene, clip_a: u64, ... |
| glb_rigged_scene_pose_retarget | fn | pub fn glb_rigged_scene_pose_retarget(source: GlbRiggedScene, clip: u64, ... |
| glb_rigged_scene_pose_upper_body | fn | pub fn glb_rigged_scene_pose_upper_body(scene: GlbRiggedScene, lower_clip: u64, ... |
| glb_rigged_scene_pose_mask | fn | pub fn glb_rigged_scene_pose_mask(scene: GlbRiggedScene, base_clip: u64, ... |
| glb_rigged_scene_pose_clip_named_at | fn | pub fn glb_rigged_scene_pose_clip_named_at(scene: GlbRiggedScene, name: str, ... |
| glb_rigged_scene_skin | fn | pub fn glb_rigged_scene_skin(scene: GlbRiggedScene, pose: GlbPose) -> ... |
| glb_skinned_rigged_scene_bounds | fn | pub fn glb_skinned_rigged_scene_bounds(skinned: GlbSkinnedRiggedScene) -> ... |
| glb_clips | fn | pub fn glb_clips(model: GlbModel) -> Vec<GlbClipInfo> |
| glb_clip_count | fn | pub fn glb_clip_count(model: GlbModel) -> u64 |
| glb_selected_clip | fn | pub fn glb_selected_clip(model: GlbModel) -> u64 |
| glb_find_clip | fn | pub fn glb_find_clip(model: GlbModel, name: str) -> u64 fails |
| glb_select_clip | fn | pub fn glb_select_clip(move model: GlbModel, clip: u64) -> GlbModel fails |
| glb_bind_pose | fn | pub fn glb_bind_pose(model: GlbModel) -> GlbPose fails |
| glb_pose_at | fn | pub fn glb_pose_at(model: GlbModel, time_seconds: f32) -> GlbPose fails |
| glb_pose_clip_at | fn | pub fn glb_pose_clip_at(model: GlbModel, clip: u64, time_seconds: f32) -> ... |
| glb_pose_clip_named_at | fn | pub fn glb_pose_clip_named_at(model: GlbModel, name: str, time_seconds: f32) -> ... |
| glb_skin | fn | pub fn glb_skin(model: GlbModel, pose: GlbPose) -> GlbSkinned fails |

### Assets - Triangle Submission - glb_render.blood

| Item | Kind | Signature |
|---|---|---|
| load_model_result | fn | pub fn load_model_result(path: str) -> Result<GlbModel, str> needs |
| load_model_result_textured | fn | pub fn load_model_result_textured(path: str) -> Result<GlbModel, str> needs |
| model_camera | fn | pub fn model_camera() -> Camera |
| glb_triangles_vp | fn | pub fn glb_triangles_vp(skinned: GlbSkinned, vp: math.Mat4, eye: math.Vec3, ... |
| glb_triangles | fn | pub fn glb_triangles(skinned: GlbSkinned, camera: Camera, width: f32, height: ... |
| glb_triangles_transformed | fn | pub fn glb_triangles_transformed(skinned: GlbSkinned, camera: Camera, width: ... |
| glb_triangles_ortho | fn | pub fn glb_triangles_ortho(skinned: GlbSkinned, camera: OrthoCamera, width: ... |
| glb_scene_triangles | fn | pub fn glb_scene_triangles(scene: GlbStaticScene, camera: Camera, width: f32, ... |
| glb_scene_triangles_ortho | fn | pub fn glb_scene_triangles_ortho(scene: GlbStaticScene, camera: OrthoCamera, ... |
| glb_rigged_scene_triangles | fn | pub fn glb_rigged_scene_triangles(skinned: GlbSkinnedRiggedScene, camera: ... |
| glb_rigged_scene_triangles_ortho | fn | pub fn glb_rigged_scene_triangles_ortho(skinned: GlbSkinnedRiggedScene, camera: ... |
| encode_png_rgb | fn | pub fn encode_png_rgb(width: u64, height: u64, pixels: [u8]) -> Vec<u8> |
| rasterize_triangles_rgb | fn | pub fn rasterize_triangles_rgb(tris: Vec<ui.engine.TriInst>, width: u64, ... |
| render_rigged_scene_png | fn | pub fn render_rigged_scene_png(scene: GlbRiggedScene, clip_index: u64, ... |

### Assets - Texture Loading - glb_texture.blood

| Item | Kind | Signature |
|---|---|---|
| GLB_MIME_PNG | const | pub const GLB_MIME_PNG: str = "image/png" |
| GLB_MIME_JPEG | const | pub const GLB_MIME_JPEG: str = "image/jpeg" |
| GLB_FILTER_NEAREST | const | pub const GLB_FILTER_NEAREST: u64 = 9728u64 |
| GLB_FILTER_LINEAR | const | pub const GLB_FILTER_LINEAR: u64 = 9729u64 |
| GLB_FILTER_NEAREST_MIPMAP_NEAREST | const | pub const GLB_FILTER_NEAREST_MIPMAP_NEAREST: u64 = 9984u64 |
| GLB_FILTER_LINEAR_MIPMAP_NEAREST | const | pub const GLB_FILTER_LINEAR_MIPMAP_NEAREST: u64 = 9985u64 |
| GLB_FILTER_NEAREST_MIPMAP_LINEAR | const | pub const GLB_FILTER_NEAREST_MIPMAP_LINEAR: u64 = 9986u64 |
| GLB_FILTER_LINEAR_MIPMAP_LINEAR | const | pub const GLB_FILTER_LINEAR_MIPMAP_LINEAR: u64 = 9987u64 |
| GLB_WRAP_CLAMP_TO_EDGE | const | pub const GLB_WRAP_CLAMP_TO_EDGE: u64 = 33071u64 |
| GLB_WRAP_MIRRORED_REPEAT | const | pub const GLB_WRAP_MIRRORED_REPEAT: u64 = 33648u64 |
| GLB_WRAP_REPEAT | const | pub const GLB_WRAP_REPEAT: u64 = 10497u64 |
| GlbImageInfo | struct | pub struct GlbImageInfo |
| GlbSamplerInfo | struct | pub struct GlbSamplerInfo |
| GlbTextureInfo | struct | pub struct GlbTextureInfo |
| GlbResolvedBaseColor | struct | pub struct GlbResolvedBaseColor |
| glb_sampler_default | fn | pub fn glb_sampler_default() -> GlbSamplerInfo |
| glb_images | fn | pub fn glb_images(file: GlbFile) -> Vec<GlbImageInfo> fails |
| glb_image_bytes | fn | pub fn glb_image_bytes(file: GlbFile, index: u64) -> Vec<u8> fails |
| glb_textures | fn | pub fn glb_textures(file: GlbFile) -> Vec<GlbTextureInfo> fails |
| glb_sampler | fn | pub fn glb_sampler(file: GlbFile, index: u64) -> GlbSamplerInfo fails |
| glb_resolve_base_color | fn | pub fn glb_resolve_base_color(file: GlbFile, material_index: u64) -> ... |

### Assets - Instance Transforms - model_transform.blood

| Item | Kind | Signature |
|---|---|---|
| ModelTransform | struct | pub struct ModelTransform |
| model_matrix | fn | pub fn model_matrix(t: ModelTransform) -> math.Mat4 |
| transform_point | fn | pub fn transform_point(t: ModelTransform, p: math.Vec3) -> math.Vec3 |
| transform_normal | fn | pub fn transform_normal(t: ModelTransform, n: math.Vec3) -> math.Vec3 |

### Assets - Reference Mesh - mesh.blood

| Item | Kind | Signature |
|---|---|---|
| CubeTri | struct | pub struct CubeTri |
| CUBE_VERTICES | const | pub const CUBE_VERTICES: [math.Vec3; 8] = [ |
| CUBE_TRIANGLES | const | pub const CUBE_TRIANGLES: [CubeTri; 12] = [ |
| cube_mesh | fn | pub fn cube_mesh(yaw: f32, pitch: f32, camera: Camera, width: f32, height: f32) ... |

### GPU - 3D Pass (Forward) - gpu.blood

| Item | Kind | Signature |
|---|---|---|
| GpuVertex | struct | pub struct GpuVertex |
| GpuMaterial | struct | pub struct GpuMaterial |
| GPU_KEEP_MATERIAL | const | pub const GPU_KEEP_MATERIAL: u32 = 0xFFFFFFFFu32 |
| GpuFrameStats | struct | pub struct GpuFrameStats |
| gpu_attach | fn | pub fn gpu_attach(host: u64) -> bool needs |
| gpu_detach | fn | pub fn gpu_detach() needs |
| gpu_attached | fn | pub fn gpu_attached() -> bool needs |
| gpu_reset | fn | pub fn gpu_reset() needs |
| gpu_begin_frame | fn | pub fn gpu_begin_frame() needs |
| gpu_set_view_proj | fn | pub fn gpu_set_view_proj(m: math.Mat4) needs |
| gpu_set_eye | fn | pub fn gpu_set_eye(v: math.Vec3) needs |
| gpu_set_light_dir | fn | pub fn gpu_set_light_dir(v: math.Vec3) needs |
| gpu_set_render_scale | fn | pub fn gpu_set_render_scale(v: f32) needs |
| gpu_last_render_scale | fn | pub fn gpu_last_render_scale() -> f32 needs |
| gpu_get_render_scale | fn | pub fn gpu_get_render_scale() -> f32 needs |
| gpu_set_clear_color | fn | pub fn gpu_set_clear_color(r: f32, g: f32, b: f32, a: f32) needs |
| gpu_set_ambient | fn | pub fn gpu_set_ambient(a: f32) needs |
| gpu_set_camera | fn | pub fn gpu_set_camera(cam: Camera, width: f32, height: f32) needs |
| gpu_set_camera_ortho | fn | pub fn gpu_set_camera_ortho(cam: OrthoCamera, width: f32, height: f32) needs |
| gpu_set_materials | fn | pub fn gpu_set_materials(mats: [GpuMaterial]) -> u64 needs |
| gpu_submit_mesh | fn | pub fn gpu_submit_mesh(verts: [GpuVertex], indices: [u32], material_index: u32) ... |
| gpu_last_error | fn | pub fn gpu_last_error() -> u64 needs |
| gpu_frame_stats | fn | pub fn gpu_frame_stats() -> GpuFrameStats needs |
| gpu_material_from_glb | fn | pub fn gpu_material_from_glb(m: GlbMaterial, tint: ui.Color) -> GpuMaterial |
| gpu_vertices_from_skinned | fn | pub fn gpu_vertices_from_skinned(prim: GlbSkinnedRiggedPrimitive, ... |
| gpu_submit_rigged_scene | fn | pub fn gpu_submit_rigged_scene(skinned: GlbSkinnedRiggedScene, transform: ... |
| gpu_submit_static_scene | fn | pub fn gpu_submit_static_scene(scene: GlbStaticScene, transform: ... |
| gpu_submit_skinned | fn | pub fn gpu_submit_skinned(skinned: GlbSkinned, material: GpuMaterial, ... |
| gpu_debug_read_vertex | fn | pub fn gpu_debug_read_vertex(i: u64) -> Vec<u64> needs |
| gpu_debug_read_material | fn | pub fn gpu_debug_read_material(i: u64) -> Vec<u64> needs |
| gpu_debug_read_index | fn | pub fn gpu_debug_read_index(i: u64) -> u64 needs |
| gpu_debug_read_frame | fn | pub fn gpu_debug_read_frame() -> Vec<u64> needs |
| gpu_offscreen_capture | fn | pub fn gpu_offscreen_capture(w: u64, h: u64) -> Option<Vec<u8>> needs |

### GPU - Clipping - gpu_clip.blood

| Item | Kind | Signature |
|---|---|---|
| clip_triangle_near_far | fn | pub fn clip_triangle_near_far(a: math.Vec4, b: math.Vec4, c: math.Vec4) -> ... |
| clip_inside_near_far | fn | pub fn clip_inside_near_far(v: math.Vec4, eps: f32) -> bool |
| clip_to_screen | fn | pub fn clip_to_screen(v: math.Vec4, width: f32, height: f32) -> math.Vec2 |

### GPU - Skinning and Instancing - gpu_skin.blood

| Item | Kind | Signature |
|---|---|---|
| GpuU32x4 | struct | pub struct GpuU32x4 |
| GpuSkinVertex | struct | pub struct GpuSkinVertex |
| GpuModelMaterial | struct | pub struct GpuModelMaterial |
| GPU_MAT_DOUBLE_SIDED | const | pub const GPU_MAT_DOUBLE_SIDED: u32 = 1u32 |
| GPU_GLOW_STEADY | const | pub const GPU_GLOW_STEADY: u32 = 0u32 |
| GPU_GLOW_BREATHE | const | pub const GPU_GLOW_BREATHE: u32 = 1u32 |
| GPU_GLOW_FLOW | const | pub const GPU_GLOW_FLOW: u32 = 2u32 |
| GPU_GLOW_OVERDRIVE | const | pub const GPU_GLOW_OVERDRIVE: u32 = 3u32 |
| GpuModelData | struct | pub struct GpuModelData |
| GPU_TEX_SLOT_NONE | const | pub const GPU_TEX_SLOT_NONE: u32 = 0xFFFFFFFFu32 |
| GPU_TEX_MAX_SLOTS | const | pub const GPU_TEX_MAX_SLOTS: u64 = 8u64 |
| GpuDrawStats | struct | pub struct GpuDrawStats |
| GpuSkinnedReadback | struct | pub struct GpuSkinnedReadback |
| gpu_model_material_from_glb | fn | pub fn gpu_model_material_from_glb(m: GlbMaterial) -> GpuModelMaterial |
| gpu_model_build | fn | pub fn gpu_model_build(scene: GlbRiggedScene) -> GpuModelData fails |
| gpu_model_build_textured | fn | pub fn gpu_model_build_textured(scene: GlbRiggedScene) -> GpuModelData fails |
| gpu_legacy_default_material | fn | pub fn gpu_legacy_default_material() -> GpuModelMaterial |
| gpu_legacy_material_for | fn | pub fn gpu_legacy_material_for(model: GlbModel) -> GpuModelMaterial |
| gpu_model_build_legacy | fn | pub fn gpu_model_build_legacy(model: GlbModel) -> GpuModelData fails |
| gpu_model_build_legacy_with | fn | pub fn gpu_model_build_legacy_with(model: GlbModel, material: GpuModelMaterial) ... |
| gpu_legacy_material_textured | fn | pub fn gpu_legacy_material_textured(model: GlbModel) -> GpuModelMaterial |
| gpu_model_build_legacy_textured | fn | pub fn gpu_model_build_legacy_textured(model: GlbModel) -> GpuModelData fails |
| gpu_model_bind_textures | fn | pub fn gpu_model_bind_textures(move data: GpuModelData, tex_ids: [u64]) -> ... |
| gpu_model_build_static | fn | pub fn gpu_model_build_static(scene: GlbStaticScene) -> GpuModelData fails |
| gpu_upload_static_model | fn | pub fn gpu_upload_static_model(data: GpuModelData) -> u64 needs |
| gpu_submit_static_instance | fn | pub fn gpu_submit_static_instance(model_id: u64, model: math.Mat4, tint: ... |
| gpu_submit_static_instance_fx | fn | pub fn gpu_submit_static_instance_fx(model_id: u64, model: math.Mat4, tint: ... |
| gpu_upload_model | fn | pub fn gpu_upload_model(data: GpuModelData) -> u64 needs |
| gpu_free_model | fn | pub fn gpu_free_model(model_id: u64) -> bool needs |
| gpu_submit_instance | fn | pub fn gpu_submit_instance(model_id: u64, model: math.Mat4, tint: ui.Color, ... |
| gpu_submit_instance_fx | fn | pub fn gpu_submit_instance_fx(model_id: u64, model: math.Mat4, tint: ui.Color, ... |
| gpu_xray_fx | fn | pub fn gpu_xray_fx(opacity: f32, density: f32) -> Vec<f32> |
| gpu_fx_xray_set | fn | pub fn gpu_fx_xray_set(on: bool) needs |
| gpu_xray_set_enabled | fn | pub fn gpu_xray_set_enabled(on: bool) needs |
| gpu_xray_set_params | fn | pub fn gpu_xray_set_params(color: math.Vec3, grid_pitch_px: f32, scan_speed: ... |
| gpu_draw_stats | fn | pub fn gpu_draw_stats() -> GpuDrawStats needs |
| gpu_pipelines_created | fn | pub fn gpu_pipelines_created() -> u64 needs |
| gpu_prewarm | fn | pub fn gpu_prewarm() -> u64 needs |
| gpu_model_set_material_glow | fn | pub fn gpu_model_set_material_glow(model_id: u64, material_index: u64, ... |
| gpu_set_visual_time | fn | pub fn gpu_set_visual_time(t: f32) needs |
| gpu_model_info | fn | pub fn gpu_model_info(model_id: u64) -> Option<(u64, u64, u64, u64, u64, u64)> ... |
| gpu_debug_read_skin_vertex | fn | pub fn gpu_debug_read_skin_vertex(model_id: u64, i: u64) -> Vec<u64> needs |
| gpu_debug_read_model_material | fn | pub fn gpu_debug_read_model_material(model_id: u64, i: u64) -> Vec<u64> needs |
| gpu_debug_read_model_index | fn | pub fn gpu_debug_read_model_index(model_id: u64, i: u64) -> u64 needs |
| gpu_debug_skinned | fn | pub fn gpu_debug_skinned(model_id: u64, instance_ix: u64, vertex_count: u64) -> ... |

### GPU - HDR Deferred Pipeline - gpu_hdr.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_LIGHT_POINT | const | pub const GPU_LIGHT_POINT: u32 = 0u32 |
| GPU_LIGHT_DIRECTIONAL | const | pub const GPU_LIGHT_DIRECTIONAL: u32 = 1u32 |
| GPU_LIGHT_SPOT | const | pub const GPU_LIGHT_SPOT: u32 = 2u32 |
| GPU_DEBUG_FINAL | const | pub const GPU_DEBUG_FINAL: u64 = 0u64 |
| GPU_DEBUG_NORMAL | const | pub const GPU_DEBUG_NORMAL: u64 = 1u64 |
| GPU_DEBUG_ALBEDO | const | pub const GPU_DEBUG_ALBEDO: u64 = 2u64 |
| GPU_DEBUG_DEPTH | const | pub const GPU_DEBUG_DEPTH: u64 = 3u64 |
| GPU_DEBUG_EMISSIVE | const | pub const GPU_DEBUG_EMISSIVE: u64 = 4u64 |
| GPU_DEBUG_METALLIC | const | pub const GPU_DEBUG_METALLIC: u64 = 5u64 |
| GPU_DEBUG_ROUGHNESS | const | pub const GPU_DEBUG_ROUGHNESS: u64 = 6u64 |
| GPU_DEBUG_DEPTH_ORTHO | const | pub const GPU_DEBUG_DEPTH_ORTHO: u64 = 7u64 |
| GpuLight | struct | pub struct GpuLight |
| GpuHdrInfo | struct | pub struct GpuHdrInfo |
| gpu_light_directional | fn | pub fn gpu_light_directional(dir: math.Vec3, color: math.Vec3, intensity: f32) ... |
| gpu_light_point | fn | pub fn gpu_light_point(pos: math.Vec3, color: math.Vec3, intensity: f32, range: ... |
| gpu_light_spot | fn | pub fn gpu_light_spot(pos: math.Vec3, dir: math.Vec3, color: math.Vec3, ... |
| gpu_hdr_set_enabled | fn | pub fn gpu_hdr_set_enabled(on: bool) needs |
| gpu_hdr_set_lights | fn | pub fn gpu_hdr_set_lights(lights: [GpuLight]) -> bool needs |
| gpu_hdr_set_inv_view_proj | fn | pub fn gpu_hdr_set_inv_view_proj(m: math.Mat4) needs |
| gpu_hdr_set_exposure | fn | pub fn gpu_hdr_set_exposure(e: f32) needs |
| gpu_hdr_set_clip_planes | fn | pub fn gpu_hdr_set_clip_planes(near: f32, far: f32) needs |
| gpu_hdr_set_ambient | fn | pub fn gpu_hdr_set_ambient(color: math.Vec3, intensity: f32) needs |
| gpu_hdr_set_debug_view | fn | pub fn gpu_hdr_set_debug_view(v: u64) needs |
| gpu_hdr_set_tonemap | fn | pub fn gpu_hdr_set_tonemap(mode: u64) needs |
| gpu_hdr_info | fn | pub fn gpu_hdr_info() -> GpuHdrInfo needs |
| gpu_hdr_debug_read_light | fn | pub fn gpu_hdr_debug_read_light(i: u64) -> Vec<u64> needs |
| gpu_hdr_debug_read_hdr_color | fn | pub fn gpu_hdr_debug_read_hdr_color(x: u64, y: u64) -> (f32, f32, f32, f32) ... |

### GPU - HDR Math - hdr_math.blood

| Item | Kind | Signature |
|---|---|---|
| HDR_PI | const | pub const HDR_PI: f32 = 3.14159265f32 |
| hdr_aces_fit | fn | pub fn hdr_aces_fit(x: f32) -> f32 |
| hdr_tonemap | fn | pub fn hdr_tonemap(c: math.Vec3, exposure: f32) -> math.Vec3 |
| hdr_attenuation | fn | pub fn hdr_attenuation(d: f32, range: f32) -> f32 |
| hdr_spot_cone | fn | pub fn hdr_spot_cone(cos_angle: f32, cos_inner: f32, cos_outer: f32) -> f32 |
| hdr_ggx_d | fn | pub fn hdr_ggx_d(n_dot_h: f32, alpha: f32) -> f32 |
| hdr_depth_view | fn | pub fn hdr_depth_view(z: f32, near: f32, far: f32, orthographic: bool) -> f32 |
| hdr_alpha | fn | pub fn hdr_alpha(roughness: f32) -> f32 |
| hdr_smith_g | fn | pub fn hdr_smith_g(n_dot_v: f32, n_dot_l: f32, alpha: f32) -> f32 |
| hdr_fresnel_schlick | fn | pub fn hdr_fresnel_schlick(f0: math.Vec3, v_dot_h: f32) -> math.Vec3 |
| hdr_brdf_direct | fn | pub fn hdr_brdf_direct(n_in: math.Vec3, v_in: math.Vec3, l_in: math.Vec3, ... |

### GPU - Shadow Maps - gpu_shadow.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_DEBUG_SHADOW_MAP | const | pub const GPU_DEBUG_SHADOW_MAP: u64 = 8u64 |
| GPU_DEBUG_SHADOW_VIS | const | pub const GPU_DEBUG_SHADOW_VIS: u64 = 9u64 |
| GPU_SHADOW_SIZE_DEFAULT | const | pub const GPU_SHADOW_SIZE_DEFAULT: u64 = 1024u64 |
| GPU_SHADOW_SIZE_MIN | const | pub const GPU_SHADOW_SIZE_MIN: u64 = 256u64 |
| GPU_SHADOW_SIZE_MAX | const | pub const GPU_SHADOW_SIZE_MAX: u64 = 4096u64 |
| gpu_shadow_light_vp | fn | pub fn gpu_shadow_light_vp(target: math.Vec3, dir_toward_light: math.Vec3, ... |
| gpu_shadow_coord | fn | pub fn gpu_shadow_coord(light_vp: math.Mat4, wp: math.Vec3) -> Option<(f32, ... |
| gpu_shadow_pcf3x3 | fn | pub fn gpu_shadow_pcf3x3(taps: [f32], z_ref: f32) -> f32 |
| gpu_shadow_pcf3x3_uv | fn | pub fn gpu_shadow_pcf3x3_uv(taps: [f32], z_ref: f32, u: f32, v: f32, texel: ... |
| gpu_shadow_set_enabled | fn | pub fn gpu_shadow_set_enabled(on: bool) needs |
| gpu_shadow_set_caster | fn | pub fn gpu_shadow_set_caster(index: u64) needs |
| gpu_shadow_set_light_vp | fn | pub fn gpu_shadow_set_light_vp(m: math.Mat4) needs |
| gpu_shadow_set_params | fn | pub fn gpu_shadow_set_params(bias: f32, normal_offset: f32, z_near: f32, z_far: ... |
| gpu_shadow_set_size | fn | pub fn gpu_shadow_set_size(size: u64) needs |
| GpuShadowStats | struct | pub struct GpuShadowStats |
| GPU_ERR_SHADOW | const | pub const GPU_ERR_SHADOW: u64 = 10u64 |
| gpu_shadow_stats | fn | pub fn gpu_shadow_stats() -> GpuShadowStats needs |
| gpu_shadow_debug_read | fn | pub fn gpu_shadow_debug_read() -> Vec<u64> needs |

### GPU - PCSS Soft Shadows - gpu_pcss.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_SHADOW_MODE_PCF | const | pub const GPU_SHADOW_MODE_PCF: u64 = 0u64 |
| GPU_SHADOW_MODE_PCSS | const | pub const GPU_SHADOW_MODE_PCSS: u64 = 1u64 |
| GPU_PCSS_MIN_RADIUS_TEXELS | const | pub const GPU_PCSS_MIN_RADIUS_TEXELS: f32 = 1.0f32 |
| GPU_PCSS_DISK_COUNT | const | pub const GPU_PCSS_DISK_COUNT: u64 = 8u64 |
| GPU_PCSS_SEARCH_GRID | const | pub const GPU_PCSS_SEARCH_GRID: u64 = 4u64 |
| gpu_pcss_disk | fn | pub fn gpu_pcss_disk(i: u64) -> (f32, f32) |
| gpu_shadow_pcss_radius_texels | fn | pub fn gpu_shadow_pcss_radius_texels(z_ref: f32, avg_blocker_z: f32, z_near: ... |
| gpu_shadow_pcss_blocker_search | fn | pub fn gpu_shadow_pcss_blocker_search(depths: [f32], z_ref: f32) -> (f32, u64) |
| gpu_shadow_pcss_filter | fn | pub fn gpu_shadow_pcss_filter(map: [f32], map_size: u64, u: f32, v: f32, z_ref: ... |
| gpu_shadow_pcss_visibility | fn | pub fn gpu_shadow_pcss_visibility(map: [f32], map_size: u64, u: f32, v: f32, ... |
| gpu_shadow_set_mode | fn | pub fn gpu_shadow_set_mode(mode: u64) needs |
| gpu_shadow_set_pcss | fn | pub fn gpu_shadow_set_pcss(softness: f32, monde_par_texel: f32, ... |

### GPU - Bloom - gpu_bloom.blood

| Item | Kind | Signature |
|---|---|---|
| BLOOM_W0 | const | pub const BLOOM_W0: f32 = 0.2270270270f32 |
| BLOOM_W1 | const | pub const BLOOM_W1: f32 = 0.1945945946f32 |
| BLOOM_W2 | const | pub const BLOOM_W2: f32 = 0.1216216216f32 |
| BLOOM_W3 | const | pub const BLOOM_W3: f32 = 0.0540540541f32 |
| BLOOM_W4 | const | pub const BLOOM_W4: f32 = 0.0162162162f32 |
| BLOOM_RADIUS_MIN | const | pub const BLOOM_RADIUS_MIN: f32 = 1.0f32 |
| BLOOM_RADIUS_MAX | const | pub const BLOOM_RADIUS_MAX: f32 = 8.0f32 |
| BLOOM_QUALITY_CLASSIC | const | pub const BLOOM_QUALITY_CLASSIC: u64 = 0u64 |
| BLOOM_QUALITY_PYRAMID | const | pub const BLOOM_QUALITY_PYRAMID: u64 = 1u64 |
| BLOOM_PYR_RADIUS_MIN | const | pub const BLOOM_PYR_RADIUS_MIN: f32 = 0.25f32 |
| BLOOM_PYR_RADIUS_MAX | const | pub const BLOOM_PYR_RADIUS_MAX: f32 = 4.0f32 |
| gpu_bloom_soft_knee | fn | pub fn gpu_bloom_soft_knee(b_in: f32, threshold: f32, knee_in: f32) -> f32 |
| gpu_bloom_bright | fn | pub fn gpu_bloom_bright(c: math.Vec3, threshold: f32, knee: f32) -> math.Vec3 |
| gpu_bloom_convolve9 | fn | pub fn gpu_bloom_convolve9(taps: [f32]) -> f32 |
| gpu_bloom_combine | fn | pub fn gpu_bloom_combine(hdr: math.Vec3, glow_half: math.Vec3, glow_quarter: ... |
| gpu_bloom_scale_dims | fn | pub fn gpu_bloom_scale_dims(w: u64, h: u64) -> (u64, u64, u64, u64) |
| GpuBloomInfo | struct | pub struct GpuBloomInfo |
| gpu_bloom_set_enabled | fn | pub fn gpu_bloom_set_enabled(on: bool) needs |
| gpu_bloom_set_params | fn | pub fn gpu_bloom_set_params(threshold: f32, knee: f32, intensity: f32) needs |
| gpu_bloom_set_shape | fn | pub fn gpu_bloom_set_shape(weight_half: f32, weight_quarter: f32, radius_half: ... |
| gpu_bloom_info | fn | pub fn gpu_bloom_info() -> GpuBloomInfo needs |
| gpu_bloom_set_quality | fn | pub fn gpu_bloom_set_quality(mode: u64) needs |
| gpu_bloom_set_pyramid_radius | fn | pub fn gpu_bloom_set_pyramid_radius(radius: f32) needs |

### GPU - Environment Lighting - gpu_env.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_ENV_FLAG_ENV | const | pub const GPU_ENV_FLAG_ENV: u64 = 1u64 |
| GPU_ENV_FLAG_DETAIL | const | pub const GPU_ENV_FLAG_DETAIL: u64 = 2u64 |
| GPU_ENV_FLAG_WET | const | pub const GPU_ENV_FLAG_WET: u64 = 4u64 |
| GPU_ENV_FLAG_FOG | const | pub const GPU_ENV_FLAG_FOG: u64 = 8u64 |
| GPU_ENV_FLAG_VIEWDIR | const | pub const GPU_ENV_FLAG_VIEWDIR: u64 = 16u64 |
| GPU_ENV_FLAG_SSAO | const | pub const GPU_ENV_FLAG_SSAO: u64 = 32u64 |
| GPU_ENV_FLAG_NEON | const | pub const GPU_ENV_FLAG_NEON: u64 = 64u64 |
| GpuEnvInfo | struct | pub struct GpuEnvInfo |
| gpu_env_smoothstep | fn | pub fn gpu_env_smoothstep(e0: f32, e1: f32, x: f32) -> f32 |
| gpu_env_gradient | fn | pub fn gpu_env_gradient(sky: math.Vec3, horizon: math.Vec3, ground: math.Vec3, ... |
| gpu_env_neon_az | fn | pub fn gpu_env_neon_az(dir_x: f32, dir_z: f32, neon_dx: f32, neon_dz: f32, ... |
| gpu_env_neon_radiance | fn | pub fn gpu_env_neon_radiance(neon_color: math.Vec3, dir_x: f32, dir_y: f32, ... |
| gpu_env_radiance | fn | pub fn gpu_env_radiance(sky: math.Vec3, horizon: math.Vec3, ground: math.Vec3, ... |
| gpu_env_irradiance | fn | pub fn gpu_env_irradiance(sky: math.Vec3, horizon: math.Vec3, ground: ... |
| gpu_env_brdf_approx | fn | pub fn gpu_env_brdf_approx(f0: math.Vec3, roughness: f32, n_dot_v: f32) -> ... |
| gpu_env_fog_factor | fn | pub fn gpu_env_fog_factor(ortho: bool, eye: math.Vec3, focus: math.Vec3, wp: ... |
| gpu_env_detail_albedo_factor | fn | pub fn gpu_env_detail_albedo_factor(noise: f32, amount: f32) -> f32 |
| gpu_env_detail_roughness | fn | pub fn gpu_env_detail_roughness(rough: f32, noise: f32, amount: f32) -> f32 |
| gpu_env_puddle_mask | fn | pub fn gpu_env_puddle_mask(n_y: f32, noise: f32, wetness: f32) -> f32 |
| gpu_env_puddle_roughness | fn | pub fn gpu_env_puddle_roughness(rough: f32, puddle: f32) -> f32 |
| gpu_env_puddle_albedo_scale | fn | pub fn gpu_env_puddle_albedo_scale(puddle: f32) -> f32 |
| gpu_env_set_enabled | fn | pub fn gpu_env_set_enabled(on: bool) needs |
| gpu_env_set_neon_enabled | fn | pub fn gpu_env_set_neon_enabled(on: bool) needs |
| gpu_env_set_detail_enabled | fn | pub fn gpu_env_set_detail_enabled(on: bool) needs |
| gpu_env_set_wet_enabled | fn | pub fn gpu_env_set_wet_enabled(on: bool) needs |
| gpu_env_set_fog_enabled | fn | pub fn gpu_env_set_fog_enabled(on: bool) needs |
| gpu_env_set_view_directional | fn | pub fn gpu_env_set_view_directional(on: bool) needs |
| gpu_env_set_colors | fn | pub fn gpu_env_set_colors(sky: math.Vec3, horizon: math.Vec3, ground: ... |
| gpu_env_set_neon | fn | pub fn gpu_env_set_neon(color: math.Vec3, dir_xz: math.Vec2, intensity: f32, ... |
| gpu_env_set_view_dir | fn | pub fn gpu_env_set_view_dir(dir: math.Vec3) needs |
| gpu_env_set_detail | fn | pub fn gpu_env_set_detail(albedo: f32, roughness: f32, normal: f32, scale: f32) ... |
| gpu_env_set_wetness | fn | pub fn gpu_env_set_wetness(w: f32) needs |
| gpu_env_set_fog_color | fn | pub fn gpu_env_set_fog_color(color: math.Vec3, density: f32) needs |
| gpu_env_set_fog_span | fn | pub fn gpu_env_set_fog_span(start: f32, end: f32) needs |
| gpu_env_set_fog_height | fn | pub fn gpu_env_set_fog_height(base: f32, falloff: f32) needs |
| gpu_env_set_fog_focus | fn | pub fn gpu_env_set_fog_focus(focus: math.Vec3) needs |
| gpu_env_set_fog_ortho | fn | pub fn gpu_env_set_fog_ortho(on: bool) needs |
| gpu_env_info | fn | pub fn gpu_env_info() -> GpuEnvInfo needs |
| gpu_env_debug_read | fn | pub fn gpu_env_debug_read() -> Vec<u64> needs |

### GPU - Post-Processing - gpu_post.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_POST_FLAG_SSAO | const | pub const GPU_POST_FLAG_SSAO: u64 = 1u64 |
| GPU_POST_FLAG_FXAA | const | pub const GPU_POST_FLAG_FXAA: u64 = 2u64 |
| GPU_POST_FLAG_GRADE | const | pub const GPU_POST_FLAG_GRADE: u64 = 4u64 |
| GPU_POST_FLAG_DITHER | const | pub const GPU_POST_FLAG_DITHER: u64 = 8u64 |
| GPU_SSAO_SAMPLES | const | pub const GPU_SSAO_SAMPLES: u32 = 8u32 |
| GpuPostInfo | struct | pub struct GpuPostInfo |
| gpu_post_hash12 | fn | pub fn gpu_post_hash12(px: f32, py: f32) -> f32 |
| gpu_post_ssao_spiral | fn | pub fn gpu_post_ssao_spiral(i: u32) -> math.Vec2 |
| gpu_post_ssao_depth_linear | fn | pub fn gpu_post_ssao_depth_linear(z: f32, near: f32, far: f32, ortho: bool) -> ... |
| gpu_post_fxaa_luma | fn | pub fn gpu_post_fxaa_luma(r: f32, g: f32, b: f32) -> f32 |
| gpu_post_lin_to_srgb | fn | pub fn gpu_post_lin_to_srgb(c: f32) -> f32 |
| gpu_post_srgb_to_lin | fn | pub fn gpu_post_srgb_to_lin(c: f32) -> f32 |
| gpu_post_dither | fn | pub fn gpu_post_dither(c: math.Vec3, px: f32, py: f32, strength: f32) -> ... |
| gpu_post_grade | fn | pub fn gpu_post_grade(c: math.Vec3, contrast: f32, saturation: f32, vignette: ... |
| gpu_post_set_ssao_enabled | fn | pub fn gpu_post_set_ssao_enabled(on: bool) needs |
| gpu_post_set_ssao | fn | pub fn gpu_post_set_ssao(radius: f32, intensity: f32, bias: f32) needs |
| gpu_post_set_ssao_ortho | fn | pub fn gpu_post_set_ssao_ortho(on: bool) needs |
| gpu_post_set_fxaa_enabled | fn | pub fn gpu_post_set_fxaa_enabled(on: bool) needs |
| gpu_post_set_fxaa | fn | pub fn gpu_post_set_fxaa(threshold: f32, subpix: f32) needs |
| gpu_post_set_grade_enabled | fn | pub fn gpu_post_set_grade_enabled(on: bool) needs |
| gpu_post_set_grade | fn | pub fn gpu_post_set_grade(contrast: f32, saturation: f32, vignette: f32) needs |
| gpu_post_set_grade_tints | fn | pub fn gpu_post_set_grade_tints(shadows: math.Vec3, highlights: math.Vec3) needs |
| gpu_post_set_dither_enabled | fn | pub fn gpu_post_set_dither_enabled(on: bool) needs |
| gpu_post_set_dither | fn | pub fn gpu_post_set_dither(strength: f32) needs |
| gpu_post_info | fn | pub fn gpu_post_info() -> GpuPostInfo needs |
| gpu_post_debug_read | fn | pub fn gpu_post_debug_read() -> Vec<u64> needs |

### GPU - Transparent Effects - gpu_fx.blood

| Item | Kind | Signature |
|---|---|---|
| FX_SHAPE_HALO | const | pub const FX_SHAPE_HALO: u32 = 0u32 |
| FX_SHAPE_SPARK | const | pub const FX_SHAPE_SPARK: u32 = 1u32 |
| FX_SHAPE_RING | const | pub const FX_SHAPE_RING: u32 = 2u32 |
| FX_SHAPE_SMOKE | const | pub const FX_SHAPE_SMOKE: u32 = 3u32 |
| FX_SHAPE_FLAME | const | pub const FX_SHAPE_FLAME: u32 = 4u32 |
| FX_SHAPE_LIGHTNING | const | pub const FX_SHAPE_LIGHTNING: u32 = 5u32 |
| FX_SHAPE_GLINT | const | pub const FX_SHAPE_GLINT: u32 = 6u32 |
| FX_ORIENT_BILLBOARD | const | pub const FX_ORIENT_BILLBOARD: u32 = 0u32 |
| FX_ORIENT_GROUND | const | pub const FX_ORIENT_GROUND: u32 = 1u32 |
| FX_ORIENT_DIRECTIONAL | const | pub const FX_ORIENT_DIRECTIONAL: u32 = 2u32 |
| FX_DECAL_DISK | const | pub const FX_DECAL_DISK: u32 = 0u32 |
| FX_DECAL_RING | const | pub const FX_DECAL_RING: u32 = 1u32 |
| FX_DECAL_CONE | const | pub const FX_DECAL_CONE: u32 = 2u32 |
| FX_DECAL_LINE | const | pub const FX_DECAL_LINE: u32 = 3u32 |
| FX_DECAL_BURN | const | pub const FX_DECAL_BURN: u32 = 4u32 |
| FX_MAX_SPRITES | const | pub const FX_MAX_SPRITES: u64 = 4096u64 |
| FX_MAX_RIBBON_SEGMENTS | const | pub const FX_MAX_RIBBON_SEGMENTS: u64 = 4096u64 |
| FX_MAX_DECALS | const | pub const FX_MAX_DECALS: u64 = 1024u64 |
| FX_MAX_CUTOUT_MATERIALS | const | pub const FX_MAX_CUTOUT_MATERIALS: u64 = 1024u64 |
| GPU_ERR_FX | const | pub const GPU_ERR_FX: u64 = 18u64 |
| GPU_ERR_FX_CAPACITY | const | pub const GPU_ERR_FX_CAPACITY: u64 = 19u64 |
| FxSprite | struct | pub struct FxSprite |
| FxRibbonPoint | struct | pub struct FxRibbonPoint |
| FxDecal | struct | pub struct FxDecal |
| GpuFxInfo | struct | pub struct GpuFxInfo |
| GpuFxStats | struct | pub struct GpuFxStats |
| fx_hash2 | fn | pub fn fx_hash2(px: f32, py: f32) -> f32 |
| fx_noise2 | fn | pub fn fx_noise2(px: f32, py: f32) -> f32 |
| fx_noise1 | fn | pub fn fx_noise1(px: f32, salt: f32) -> f32 |
| fx_fbm2 | fn | pub fn fx_fbm2(px: f32, py: f32) -> f32 |
| fx_shape_alpha | fn | pub fn fx_shape_alpha(shape: u32, u: f32, v: f32, seed: f32) -> f32 |
| fx_decal_alpha | fn | pub fn fx_decal_alpha(shape: u32, u: f32, v: f32, fill: f32, seed: f32) -> f32 |
| fx_silhouette_alpha | fn | pub fn fx_silhouette_alpha(u: f32, v: f32) -> f32 |
| fx_bayer_threshold | fn | pub fn fx_bayer_threshold(x: u32, y: u32) -> f32 |
| fx_cutout_threshold | fn | pub fn fx_cutout_threshold(x: u32, y: u32) -> f32 |
| fx_cutout_coverage | fn | pub fn fx_cutout_coverage(dist_px: f32, radius_px: f32, softness_px: f32) -> f32 |
| fx_cutout_discard | fn | pub fn fx_cutout_discard(x: u32, y: u32, dist_px: f32, radius_px: f32, ... |
| gpu_fx_submit_sprites | fn | pub fn gpu_fx_submit_sprites(sprites: [FxSprite], additive: bool) -> bool needs |
| gpu_fx_submit_ribbon | fn | pub fn gpu_fx_submit_ribbon(points: [FxRibbonPoint], color: math.Vec3, ... |
| gpu_fx_submit_decals | fn | pub fn gpu_fx_submit_decals(decals: [FxDecal], additive: bool) -> bool needs |
| gpu_fx_set_camera | fn | pub fn gpu_fx_set_camera(view_dir: math.Vec3, near_plane: f32, far_plane: f32) ... |
| gpu_fx_set_orthographic | fn | pub fn gpu_fx_set_orthographic(on: bool) needs |
| gpu_fx_set_soft_distance | fn | pub fn gpu_fx_set_soft_distance(d: f32) needs |
| gpu_fx_set_decal_offset | fn | pub fn gpu_fx_set_decal_offset(y: f32) needs |
| gpu_fx_set_cutout_enabled | fn | pub fn gpu_fx_set_cutout_enabled(on: bool) needs |
| gpu_fx_set_cutout | fn | pub fn gpu_fx_set_cutout(focus: math.Vec3, radius_px: f32, softness_px: f32) ... |
| gpu_fx_set_cutout_material | fn | pub fn gpu_fx_set_cutout_material(index: u64, on: bool) -> bool needs |
| gpu_fx_set_cutout_model | fn | pub fn gpu_fx_set_cutout_model(model_id: u64, on: bool) -> bool needs |
| gpu_fx_set_silhouette_enabled | fn | pub fn gpu_fx_set_silhouette_enabled(on: bool) needs |
| gpu_fx_set_silhouette | fn | pub fn gpu_fx_set_silhouette(center: math.Vec3, half_width: f32, half_height: ... |
| gpu_fx_info | fn | pub fn gpu_fx_info() -> GpuFxInfo needs |
| gpu_fx_stats | fn | pub fn gpu_fx_stats() -> GpuFxStats needs |

### GPU - Textures - gpu_tex.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_TEX_OK | const | pub const GPU_TEX_OK: u64 = 0u64 |
| GPU_TEX_ERR_ARG | const | pub const GPU_TEX_ERR_ARG: u64 = 1u64 |
| GPU_TEX_ERR_FORMAT | const | pub const GPU_TEX_ERR_FORMAT: u64 = 2u64 |
| GPU_TEX_ERR_PNG | const | pub const GPU_TEX_ERR_PNG: u64 = 3u64 |
| GPU_TEX_ERR_JPEG | const | pub const GPU_TEX_ERR_JPEG: u64 = 4u64 |
| GPU_TEX_ERR_CAP | const | pub const GPU_TEX_ERR_CAP: u64 = 5u64 |
| GPU_TEX_ERR_DIM | const | pub const GPU_TEX_ERR_DIM: u64 = 6u64 |
| GPU_TEX_ERR_MEMORY | const | pub const GPU_TEX_ERR_MEMORY: u64 = 7u64 |
| GPU_TEX_ERR_MIME | const | pub const GPU_TEX_ERR_MIME: u64 = 8u64 |
| GPU_TEX_FMT_PNG | const | pub const GPU_TEX_FMT_PNG: u64 = 1u64 |
| GPU_TEX_FMT_JPEG | const | pub const GPU_TEX_FMT_JPEG: u64 = 2u64 |
| GpuTexImage | struct | pub struct GpuTexImage |
| gpu_tex_probe | fn | pub fn gpu_tex_probe(bytes: [u8]) -> Result<(u64, u64, u64), u64> needs |
| gpu_tex_decode | fn | pub fn gpu_tex_decode(bytes: [u8], declared_format: u64) -> Result<GpuTexImage, ... |
| gpu_tex_srgb_to_linear | fn | pub fn gpu_tex_srgb_to_linear(c: f32) -> f32 needs |
| gpu_tex_linear_to_srgb | fn | pub fn gpu_tex_linear_to_srgb(c: f32) -> f32 needs |
| gpu_tex_mip_levels | fn | pub fn gpu_tex_mip_levels(w: u64, h: u64) -> u64 needs |
| gpu_tex_mip_next_dims | fn | pub fn gpu_tex_mip_next_dims(w: u64, h: u64) -> (u64, u64) needs |
| gpu_tex_generate_mip | fn | pub fn gpu_tex_generate_mip(src: [u8], src_w: u64, src_h: u64) -> ... |
| gpu_tex_generate_mip_chain | fn | pub fn gpu_tex_generate_mip_chain(img: GpuTexImage) -> Result<Vec<Vec<u8>>, ... |
| GPU_ERR_TEX | const | pub const GPU_ERR_TEX: u64 = 13u64 |
| GPU_ERR_TEX_SLOTS | const | pub const GPU_ERR_TEX_SLOTS: u64 = 14u64 |
| GPU_ERR_TEX_STATE | const | pub const GPU_ERR_TEX_STATE: u64 = 15u64 |
| gpu_tex_format_of_mime | fn | pub fn gpu_tex_format_of_mime(mime: str) -> u64 |
| GpuTexInfo | struct | pub struct GpuTexInfo |
| gpu_upload_texture | fn | pub fn gpu_upload_texture(bytes: [u8], declared_format: u64, sampler: ... |
| gpu_free_texture | fn | pub fn gpu_free_texture(tex_id: u64) -> bool needs |
| gpu_set_textures_enabled | fn | pub fn gpu_set_textures_enabled(on: bool) needs |
| gpu_set_material_textures | fn | pub fn gpu_set_material_textures(mat_slots: [u32], slot_textures: [u64]) -> ... |
| gpu_tex_count | fn | pub fn gpu_tex_count() -> u64 needs |
| gpu_tex_info | fn | pub fn gpu_tex_info(tex_id: u64) -> Option<GpuTexInfo> needs |
| gpu_tex_read_pixel | fn | pub fn gpu_tex_read_pixel(tex_id: u64, level: u64, x: u64, y: u64) -> ... |
| gpu_model_tex_slots | fn | pub fn gpu_model_tex_slots(model_id: u64) -> (Vec<u32>, Vec<u64>) needs |

### GPU - Timing Queries - gpu_timing.blood

| Item | Kind | Signature |
|---|---|---|
| GPU_ERR_TIMING | const | pub const GPU_ERR_TIMING: u64 = 11u64 |
| gpu_timing_set_enabled | fn | pub fn gpu_timing_set_enabled(on: bool) needs |
| GpuTimingInfo | struct | pub struct GpuTimingInfo |
| gpu_timing_info | fn | pub fn gpu_timing_info() -> GpuTimingInfo needs |
| gpu_timing_read | fn | pub fn gpu_timing_read() -> bool needs |
| GpuTimingPassNs | struct | pub struct GpuTimingPassNs |
| gpu_timing_durations_ns | fn | pub fn gpu_timing_durations_ns(t0: u64, t1: u64, t2: u64, t3: u64, t4: u64, ... |
| gpu_timing_pass_ns | fn | pub fn gpu_timing_pass_ns() -> GpuTimingPassNs needs |
| gpu_timing_percentile | fn | pub fn gpu_timing_percentile(samples: [f32], p: f32) -> f32 |

### GPU - HDR Loop Helpers - hdr_loop.blood

| Item | Kind | Signature |
|---|---|---|
| HDR_LOOP_KEY_ESCAPE | const | pub const HDR_LOOP_KEY_ESCAPE: i32 = 27 |
| HDR_LOOP_KEY_SPACE | const | pub const HDR_LOOP_KEY_SPACE: i32 = 32 |
| HDR_LOOP_KEY_N_LOWER | const | pub const HDR_LOOP_KEY_N_LOWER: i32 = 110 |
| HDR_LOOP_KEY_N_UPPER | const | pub const HDR_LOOP_KEY_N_UPPER: i32 = 78 |
| HDR_LOOP_KEY_P_LOWER | const | pub const HDR_LOOP_KEY_P_LOWER: i32 = 112 |
| HDR_LOOP_KEY_P_UPPER | const | pub const HDR_LOOP_KEY_P_UPPER: i32 = 80 |
| HdrLoopKeys | struct | pub struct HdrLoopKeys |
| hdr_loop_keys_initial | fn | pub fn hdr_loop_keys_initial(clip_index: u64) -> HdrLoopKeys |
| hdr_loop_request_quit | fn | pub fn hdr_loop_request_quit(st: HdrLoopKeys) -> HdrLoopKeys |
| hdr_loop_apply_key | fn | pub fn hdr_loop_apply_key(st: HdrLoopKeys, clip_count: u64, code: i32) -> ... |

### Audio - Procedural Audio and Mixer - audio.blood

| Item | Kind | Signature |
|---|---|---|
| AUDIO_SAMPLE_RATE | const | pub const AUDIO_SAMPLE_RATE: u32 = 48000u32 |
| AUDIO_BLOCK_FRAMES | const | pub const AUDIO_BLOCK_FRAMES: u64 = 512u64 |
| AUDIO_MAX_VOICES | const | pub const AUDIO_MAX_VOICES: u64 = 32u64 |
| AUDIO_BUS_COUNT | const | pub const AUDIO_BUS_COUNT: u64 = 4u64 |
| AUDIO_BUS_EFFECTS | const | pub const AUDIO_BUS_EFFECTS: u8 = 0u8 |
| AUDIO_BUS_MUSIC | const | pub const AUDIO_BUS_MUSIC: u8 = 1u8 |
| AUDIO_BUS_INTERFACE | const | pub const AUDIO_BUS_INTERFACE: u8 = 2u8 |
| AUDIO_BUS_AMBIENCE | const | pub const AUDIO_BUS_AMBIENCE: u8 = 3u8 |
| AUDIO_LIMIT_KNEE | const | pub const AUDIO_LIMIT_KNEE: f32 = 0.66f32 |
| AUDIO_LIMIT_CEIL | const | pub const AUDIO_LIMIT_CEIL: f32 = 0.82f32 |
| AUDIO_THROTTLE_WINDOW_FRAMES | const | pub const AUDIO_THROTTLE_WINDOW_FRAMES: u64 = 2880u64 |
| AUDIO_THROTTLE_MAX | const | pub const AUDIO_THROTTLE_MAX: u32 = 3u32 |
| AUDIO_MAX_VOICES_PER_CLIP | const | pub const AUDIO_MAX_VOICES_PER_CLIP: u64 = 6u64 |
| AUDIO_DUCK_FACTOR | const | pub const AUDIO_DUCK_FACTOR: f32 = 0.35f32 |
| AUDIO_DUCK_RAMP_SECONDS | const | pub const AUDIO_DUCK_RAMP_SECONDS: f32 = 0.12f32 |
| AUDIO_VOICE_RAMP_FRAMES | const | pub const AUDIO_VOICE_RAMP_FRAMES: f32 = 1920.0f32 |
| AUDIO_MASTER_RAMP_FRAMES | const | pub const AUDIO_MASTER_RAMP_FRAMES: f32 = 2400.0f32 |
| AUDIO_RELEASE_FRAMES | const | pub const AUDIO_RELEASE_FRAMES: u32 = 240u32 |
| AUDIO_LOOP_FADE_FRAMES | const | pub const AUDIO_LOOP_FADE_FRAMES: u32 = 480u32 |
| AudioWave | enum | pub enum AudioWave |
| AudioTone | struct | pub struct AudioTone |
| AudioClip | struct | pub struct AudioClip |
| AudioVoice | struct | pub struct AudioVoice |
| AudioThrottle | struct | pub struct AudioThrottle |
| AudioEngine | struct | pub struct AudioEngine |
| audio_engine_new | fn | pub fn audio_engine_new() -> AudioEngine |
| AudioEngine | fn | pub fn AudioEngine.clip_count(e: AudioEngine) -> u64 |
| AudioEngine | fn | pub fn AudioEngine.add_clip(mut e: AudioEngine, move clip: AudioClip) -> u64 |
| audio_engine_set_volumes | fn | pub fn audio_engine_set_volumes(mut e: AudioEngine, master: f32, effects: f32, ... |
| audio_engine_set_duck | fn | pub fn audio_engine_set_duck(mut e: AudioEngine, ducked: bool) |
| audio_engine_duck_active | fn | pub fn audio_engine_duck_active(e: AudioEngine) -> f32 |
| audio_engine_set_listener | fn | pub fn audio_engine_set_listener(mut e: AudioEngine, x: f32, z: f32, right_x: ... |
| audio_render_tone | fn | pub fn audio_render_tone(tone: AudioTone) -> Vec<f32> |
| audio_mix_into | fn | pub fn audio_mix_into(mut dst: Vec<f32>, src: [f32], offset_frames: u64, gain: ... |
| audio_reverb_mono | fn | pub fn audio_reverb_mono(samples: [f32], wet: f32, feedback: f32, delay_ms: ... |
| audio_loop_wrap | fn | pub fn audio_loop_wrap(samples: [f32], fade_frames: u64) -> Vec<f32> |
| audio_limit | fn | pub fn audio_limit(x: f32) -> f32 |
| AudioEngine | fn | pub fn AudioEngine.play_ex(mut e: AudioEngine, clip_id: u64, gain: f32, pan: ... |
| AudioEngine | fn | pub fn AudioEngine.play(mut e: AudioEngine, clip_id: u64, gain: f32, pan: f32, ... |
| AudioEngine | fn | pub fn AudioEngine.play_at_ex(mut e: AudioEngine, clip_id: u64, x: f32, z: f32, ... |
| AudioEngine | fn | pub fn AudioEngine.play_at(mut e: AudioEngine, clip_id: u64, x: f32, z: f32, ... |
| AudioEngine | fn | pub fn AudioEngine.play_cut(mut e: AudioEngine, clip_id: u64, gain: f32, pan: ... |
| AudioEngine | fn | pub fn AudioEngine.start_loop(mut e: AudioEngine, clip_id: u64, gain: f32, pan: ... |
| AudioEngine | fn | pub fn AudioEngine.set_loop(mut e: AudioEngine, handle: u64, gain: f32, pan: ... |
| AudioEngine | fn | pub fn AudioEngine.stop_all(mut e: AudioEngine) |
| AudioEngine | fn | pub fn AudioEngine.active_voices(e: AudioEngine) -> u64 |
| AudioEngine | fn | pub fn AudioEngine.voice_at(e: AudioEngine, handle: u64) -> Option<AudioVoice> |
| AudioEngine | fn | pub fn AudioEngine.render(mut e: AudioEngine, frames: u64, music: [f32]) -> ... |
| audio_wav_bytes | fn | pub fn audio_wav_bytes(left: [f32], right: [f32]) -> Vec<u8> |

### Audio - WAV Decoding - wav.blood

| Item | Kind | Signature |
|---|---|---|
| WAV_ERR_IO | const | pub const WAV_ERR_IO: u32 = 1u32 |
| WAV_ERR_TRUNCATED_HEADER | const | pub const WAV_ERR_TRUNCATED_HEADER: u32 = 2u32 |
| WAV_ERR_BAD_MAGIC | const | pub const WAV_ERR_BAD_MAGIC: u32 = 3u32 |
| WAV_ERR_BAD_WAVE | const | pub const WAV_ERR_BAD_WAVE: u32 = 4u32 |
| WAV_ERR_BAD_RIFF_LENGTH | const | pub const WAV_ERR_BAD_RIFF_LENGTH: u32 = 5u32 |
| WAV_ERR_MISSING_FMT | const | pub const WAV_ERR_MISSING_FMT: u32 = 6u32 |
| WAV_ERR_MISSING_DATA | const | pub const WAV_ERR_MISSING_DATA: u32 = 7u32 |
| WAV_ERR_TRUNCATED_CHUNK | const | pub const WAV_ERR_TRUNCATED_CHUNK: u32 = 8u32 |
| WAV_ERR_FORMAT | const | pub const WAV_ERR_FORMAT: u32 = 9u32 |
| WAV_ERR_CHANNELS | const | pub const WAV_ERR_CHANNELS: u32 = 10u32 |
| WAV_ERR_SAMPLE_RATE | const | pub const WAV_ERR_SAMPLE_RATE: u32 = 11u32 |
| WAV_ERR_BITS | const | pub const WAV_ERR_BITS: u32 = 12u32 |
| WAV_ERR_DATA_LENGTH | const | pub const WAV_ERR_DATA_LENGTH: u32 = 13u32 |
| WAV_ERR_EMPTY_DATA | const | pub const WAV_ERR_EMPTY_DATA: u32 = 14u32 |
| WavError | enum | pub enum WavError |
| wav_error_code | fn | pub fn wav_error_code(err: WavError) -> u32 |
| wav_error_message | fn | pub fn wav_error_message(err: WavError) -> str |
| wav_decode | fn | pub fn wav_decode(move bytes: Vec<u8>) -> AudioClip fails |
| wav_load_file | fn | pub fn wav_load_file(path: str) -> AudioClip needs |

---

Total: 671 public items.

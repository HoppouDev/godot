#[compute]

#version 450

#VERSION_DEFINES

// Accumulates the soft shadows of a few lights over frames, which hides the noise of their filtering.
// MODE_DEPTH stores the linear depth used to detect disocclusions, MODE_MASK evaluates the noisy shadow
// of one light, and MODE_RESOLVE blends that shadow into the light's history.

#define M_PI 3.14159265359
#define MAX_VIEWS 2

#define GROUP_SIZE 8
// The resolve reads a 5x5 neighborhood, so each group also loads a 2 texel border.
#define TILE_BORDER 2
#define TILE_SIZE (GROUP_SIZE + TILE_BORDER * 2)

layout(local_size_x = GROUP_SIZE, local_size_y = GROUP_SIZE, local_size_z = 1) in;

#include "../half_inc.glsl"
#include "../scene_data_inc.glsl"

layout(set = 0, binding = 0, std140) uniform SceneDataBlock {
	SceneData data;
	SceneData prev_data;
}
scene_data_block;

layout(set = 0, binding = 1) uniform sampler nearest_sampler;
layout(set = 0, binding = 2) uniform texture2D depth_buffer;

#define LIGHT_TYPE_DIRECTIONAL 0
#define LIGHT_TYPE_OMNI 1
#define LIGHT_TYPE_SPOT 2
#define LIGHT_TYPE_AREA 3

#define FLAG_RESET (1 << 0)
#define FLAG_LIGHT_MOVED (1 << 1)

// The most slots one tier can have, see TemporalShadows::MAX_SLOTS.
#define MAX_SLOTS 16

layout(push_constant, std430) uniform Params {
	ivec2 rect_offset;
	ivec2 rect_size;
	ivec2 screen_size;
	uint view;
	uint layer;
	uint scale; // Screen pixels per texel along each axis: 1 at full resolution, 2 at half resolution.
	uint write_probe;
	uint pad0;
	uint pad1;

#ifdef MODE_MASK
	uint light_type;
	uint light_index;
	uint frame;
	uint pad;
#endif

#ifdef MODE_RESOLVE
	ivec4 prev_rect; // Offset and size of the rect the history was written to last frame.
	uint flags;
	uint slot;
	uint multiview;
	uint pad;
#endif
}
params;

vec3 reconstruct_view_pos(ivec2 p_pos, float p_depth) {
	vec4 ndc = vec4((vec2(p_pos) + 0.5) / vec2(params.screen_size) * 2.0 - 1.0, p_depth, 1.0);
	vec4 pos = scene_data_block.data.inv_projection_matrix_view[params.view] * ndc;
	return pos.xyz / pos.w;
}

float read_depth(ivec2 p_pos) {
	return texelFetch(sampler2D(depth_buffer, nearest_sampler), clamp(p_pos, ivec2(0), params.screen_size - 1), 0).r;
}

// The texels of the mask, history and linear depth cover params.scale by params.scale screen pixels,
// and are evaluated at the first of them.
ivec2 get_texel_count() {
	return (params.screen_size + int(params.scale) - 1) / int(params.scale);
}

ivec2 texel_to_screen(ivec2 p_texel) {
	return min(p_texel * int(params.scale), params.screen_size - 1);
}

#ifdef MODE_DEPTH

layout(r32f, set = 0, binding = 3) uniform restrict writeonly image2DArray linear_depth_image;

// Visible surfaces sampled on a grid, see TemporalShadows::PROBE_WIDTH.
#define PROBE_SIZE ivec2(64, 36)

layout(set = 0, binding = 4, std430) restrict writeonly buffer Probe {
	vec4 points[];
}
probe;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(pos, get_texel_count()))) {
		return;
	}

	ivec2 screen_pos = texel_to_screen(pos);
	float depth = read_depth(screen_pos);
	// Reverse-Z: a depth of 0 is the far plane, which is the sky. Store 0 so it never matches.
	vec3 view_pos = reconstruct_view_pos(screen_pos, depth);
	float linear_depth = depth > 0.0 ? -view_pos.z : 0.0;
	imageStore(linear_depth_image, ivec3(pos, params.view), vec4(linear_depth));

	if (params.write_probe != 0) {
		// The texel at the center of each cell of the grid writes its point.
		ivec2 cell = pos * PROBE_SIZE / get_texel_count();
		ivec2 center = (cell * 2 + 1) * get_texel_count() / (PROBE_SIZE * 2);
		if (pos == center) {
			probe.points[cell.y * PROBE_SIZE.x + cell.x] = depth > 0.0 ? vec4(view_pos, 1.0) : vec4(0.0);
		}
	}
}

#endif // MODE_DEPTH

#ifdef MODE_MASK

#include "../light_data_inc.glsl"

layout(set = 0, binding = 3) uniform sampler shadow_sampler;
layout(set = 0, binding = 4) uniform sampler linear_sampler;
layout(set = 0, binding = 5) uniform texture2D shadow_atlas;
layout(set = 0, binding = 6) uniform texture2D directional_shadow_atlas;

layout(set = 0, binding = 7, std430) restrict readonly buffer OmniLights {
	LightData data[];
}
omni_lights;

layout(set = 0, binding = 8, std430) restrict readonly buffer SpotLights {
	LightData data[];
}
spot_lights;

layout(set = 0, binding = 9, std430) restrict readonly buffer AreaLights {
	LightData data[];
}
area_lights;

layout(set = 0, binding = 10, std140) uniform DirectionalLights {
	DirectionalLightData data[MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS];
}
directional_lights;

layout(set = 0, binding = 11) uniform texture2D normal_roughness_buffer;
layout(rg16f, set = 0, binding = 12) uniform restrict writeonly image2DArray mask_image;

// The scene shaders place the filter samples on a Vogel disk, sample i at the radius sqrt((i + 0.5) / count),
// which they rotate per pixel. Over many frames, rotating it covers a few rings of the disk, not all of it,
// so the result would depend on the sample count, very much so for one sample. The mask also offsets the
// radius randomly, to sqrt((i + jitter) / count), so that the accumulated shadow converges to the same
// uniform disk filter at any sample count, and tiers can use fewer samples than the scene shaders.
// The loops are unrolled, so the sines and cosines of the golden angle are constants.
float shadow_kernel_jitter;
#define SHADOW_KERNEL_OFFSET(m_index, m_count) vec4(vec2(cos(float(m_index) * 2.4), sin(float(m_index) * 2.4)) * sqrt((float(m_index) + shadow_kernel_jitter) / float(m_count)), 0.0, 0.0)
#define SHADOW_KERNEL_DIRECTIONAL_PENUMBRA(m_index) SHADOW_KERNEL_OFFSET(m_index, sc_directional_penumbra_shadow_samples())
#define SHADOW_KERNEL_DIRECTIONAL_SOFT(m_index) SHADOW_KERNEL_OFFSET(m_index, sc_directional_soft_shadow_samples())
#define SHADOW_KERNEL_PENUMBRA(m_index) SHADOW_KERNEL_OFFSET(m_index, sc_penumbra_shadow_samples())
#define SHADOW_KERNEL_SOFT(m_index) SHADOW_KERNEL_OFFSET(m_index, sc_soft_shadow_samples())

// The shared shadow code reads these as specialization constants in the scene shaders.
#define SPEC_CONSTANT_LOOP_ANNOTATION
#define SAMPLER_LINEAR_CLAMP linear_sampler

bool sc_use_light_soft_shadows() {
	// The scene shaders enable soft shadows for every object lit by a light that has a size.
	return true;
}

// Specialization constants, so the shadow loops can be unrolled like in the scene shaders.
layout(constant_id = 0) const uint use_directional_soft_shadows = 0;
layout(constant_id = 1) const uint soft_shadow_samples = 0;
layout(constant_id = 2) const uint penumbra_shadow_samples = 0;
layout(constant_id = 3) const uint directional_soft_shadow_samples = 0;
layout(constant_id = 4) const uint directional_penumbra_shadow_samples = 0;

bool sc_use_directional_soft_shadows() {
	return use_directional_soft_shadows != 0;
}

uint sc_soft_shadow_samples() {
	return soft_shadow_samples;
}

uint sc_penumbra_shadow_samples() {
	return penumbra_shadow_samples;
}

uint sc_directional_soft_shadow_samples() {
	return directional_soft_shadow_samples;
}

uint sc_directional_penumbra_shadow_samples() {
	return directional_penumbra_shadow_samples;
}

vec2 shadow_noise_pos;
#define SHADOW_NOISE_POS shadow_noise_pos
// The resolve follows moving casters with it.
#define SHADOW_BLOCKER_DISTANCE_USED

#define DIRECTIONAL_SHADOW_PROCESS_USED
#include "../scene_forward_shadows_inc.glsl"

// Directional shadows are biased along the interpolated vertex normal, which isn't stored,
// so rebuild the geometric normal from the depth of the neighbors on the same surface.
vec3 compute_geometric_normal(ivec2 p_pos, float p_depth, vec3 p_view_pos) {
	float depth_left = read_depth(p_pos + ivec2(-1, 0));
	float depth_right = read_depth(p_pos + ivec2(1, 0));
	float depth_up = read_depth(p_pos + ivec2(0, -1));
	float depth_down = read_depth(p_pos + ivec2(0, 1));

	vec3 h_der;
	if (abs(depth_left - p_depth) < abs(depth_right - p_depth)) {
		h_der = p_view_pos - reconstruct_view_pos(p_pos + ivec2(-1, 0), depth_left);
	} else {
		h_der = reconstruct_view_pos(p_pos + ivec2(1, 0), depth_right) - p_view_pos;
	}

	vec3 v_der;
	if (abs(depth_up - p_depth) < abs(depth_down - p_depth)) {
		v_der = p_view_pos - reconstruct_view_pos(p_pos + ivec2(0, -1), depth_up);
	} else {
		v_der = reconstruct_view_pos(p_pos + ivec2(0, 1), depth_down) - p_view_pos;
	}

	vec3 normal = normalize(cross(h_der, v_der));
	// Face the camera, which sits at the origin of view space.
	return dot(normal, p_view_pos) > 0.0 ? -normal : normal;
}

void main() {
	if (any(greaterThanEqual(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
		return;
	}
	ivec2 texel = params.rect_offset + ivec2(gl_GlobalInvocationID.xy);
	ivec3 out_pos = ivec3(texel, params.view);
	ivec2 pos = texel_to_screen(texel);

	float depth = read_depth(pos);
	if (depth == 0.0) {
		imageStore(mask_image, out_pos, vec4(1.0, 0.0, 0.0, 0.0));
		return;
	}

	vec3 vertex = reconstruct_view_pos(pos, depth);
	// Match the noise of the scene shaders, whose gl_FragCoord is at the pixel center.
	shadow_noise_pos = vec2(pos) + 0.5;
	// Independent of the disk's rotation, which uses the same noise at another position.
	shadow_kernel_jitter = quick_hash(shadow_noise_pos.yx + vec2(float(params.frame) * 7.123456 + 37.0));
	float frame = float(params.frame);
	float shadow = 1.0;
	float blocker_distance = 0.0;

	if (params.light_type == LIGHT_TYPE_DIRECTIONAL) {
		vec3 geo_normal = compute_geometric_normal(pos, depth, vertex);
		shadow = light_process_directional_shadow(params.light_index, vertex, geo_normal, frame, blocker_distance);
	} else {
		hvec3 normal = hvec3(normalize(texelFetch(sampler2D(normal_roughness_buffer, nearest_sampler), pos, 0).xyz * 2.0 - 1.0));
		uint idx = params.light_index;

		if (params.light_type == LIGHT_TYPE_OMNI) {
			vec3 light_rel_vec = omni_lights.data[idx].position - vertex;
			// Out of range, the light doesn't reach this pixel.
			if (length(light_rel_vec) * omni_lights.data[idx].inv_radius < 1.0) {
				shadow = float(light_process_omni_shadow(idx, vertex, normal, frame, blocker_distance));
			}
		} else if (params.light_type == LIGHT_TYPE_SPOT) {
			vec3 light_rel_vec = spot_lights.data[idx].position - vertex;
			float light_length = length(light_rel_vec);
			hvec3 light_rel_vec_norm = hvec3(light_rel_vec / light_length);
			// Outside the cone, the shadow projection is meaningless and would pollute the resolve's neighborhood.
			bool in_cone = dot(-vec3(light_rel_vec_norm), spot_lights.data[idx].direction) > spot_lights.data[idx].cone_angle;
			if (light_length * spot_lights.data[idx].inv_radius < 1.0 && in_cone) {
				shadow = float(light_process_spot_shadow(idx, vertex, normal, light_rel_vec, light_length, light_rel_vec_norm, frame, blocker_distance));
			}
		} else {
			// Pixels behind an area light aren't lit by it.
			if (dot(area_lights.data[idx].direction, vertex - area_lights.data[idx].position) > 0.0) {
				shadow = float(light_process_area_shadow(idx, vertex, normal, frame, blocker_distance));
			}
		}
	}

	imageStore(mask_image, out_pos, vec4(shadow, blocker_distance, 0.0, 0.0));
}

#endif // MODE_MASK

#ifdef MODE_RESOLVE

layout(set = 0, binding = 3) uniform texture2DArray mask_texture;
layout(set = 0, binding = 4) uniform texture2DArray linear_depth_texture;
layout(set = 0, binding = 5) uniform texture2DArray prev_linear_depth_texture;
layout(set = 0, binding = 6) uniform texture2D normal_roughness_buffer;
layout(set = 0, binding = 7) uniform texture2D velocity_buffer;
layout(set = 0, binding = 8) uniform texture2DArray prev_history_texture;
layout(rg16f, set = 0, binding = 9) uniform restrict writeonly image2DArray history_image;

layout(set = 0, binding = 10, std140) uniform ResolveData {
	mat4 view_to_prev_view;
	mat4 prev_view_to_view;
	// In the current view space. For directional lights, w is 0 and xyz is the direction to the light.
	vec4 light_position[MAX_SLOTS];
	vec4 prev_light_position[MAX_SLOTS];
	// History length after which a pixel stops converging further: while still, while moving, and while
	// following the motion of a shadow. They're set from a time, so trails last as long at any frame rate.
	float max_history_length;
	float max_history_length_moving;
	float max_history_length_shadow_moved;
	float pad;
}
resolve_data;

shared vec4 tile_normal_depth[TILE_SIZE * TILE_SIZE];
shared vec2 tile_shadow[TILE_SIZE * TILE_SIZE]; // Shadow and blocker distance.
// Range of the shadow over the tile, as the bits of non-negative floats, which sort like the floats.
shared uint tile_shadow_min;
shared uint tile_shadow_max;

// The per-view previous projections are built from the current ones (see RenderSceneDataRD::update_ubo()),
// so without multiview use the main previous projection, like the motion vectors do.
mat4 get_prev_projection() {
	return params.multiview != 0 ? scene_data_block.prev_data.projection_matrix_view[params.view] : scene_data_block.prev_data.projection_matrix;
}

mat4 get_prev_inv_projection() {
	return params.multiview != 0 ? scene_data_block.prev_data.inv_projection_matrix_view[params.view] : scene_data_block.prev_data.inv_projection_matrix;
}

vec3 project(mat4 p_projection, vec3 p_view_pos) {
	vec4 clip = p_projection * vec4(p_view_pos, 1.0);
	return vec3(clip.xy / clip.w * 0.5 + 0.5, clip.z / clip.w);
}

vec3 unproject(mat4 p_inv_projection, vec3 p_screen_pos) {
	vec4 view = p_inv_projection * vec4(p_screen_pos.xy * 2.0 - 1.0, p_screen_pos.z, 1.0);
	return view.xyz / view.w;
}

// A static receiver doesn't move, but the shadow on it does when its caster or the light moves.
// Finds where the shadow at p_vertex was last frame: the caster point is moved back by its own
// motion vector (if it's visible on screen), and the light ray through it is intersected with
// the receiver's plane. Returns false, leaving r_prev_uv and r_prev_vertex unchanged, if neither the caster
// nor the light moved.
bool get_shadow_prev_uv(vec3 p_vertex, vec3 p_normal, float p_blocker_distance, inout vec2 r_prev_uv, inout vec3 r_prev_vertex) {
	vec4 light = resolve_data.light_position[params.slot];
	vec4 prev_light = resolve_data.prev_light_position[params.slot];
	bool directional = light.w == 0.0;

	vec3 to_light = directional ? light.xyz : normalize(light.xyz - p_vertex);
	vec3 blocker = p_vertex + to_light * p_blocker_distance;
	vec3 prev_blocker = blocker;
	bool moved = bool(params.flags & FLAG_LIGHT_MOVED);

	vec3 blocker_screen = project(scene_data_block.data.projection_matrix_view[params.view], blocker);
	if (all(greaterThanEqual(blocker_screen.xy, vec2(0.0))) && all(lessThan(blocker_screen.xy, vec2(1.0)))) {
		ivec2 blocker_pos = ivec2(blocker_screen.xy * vec2(params.screen_size));
		float visible_depth = texelFetch(sampler2DArray(linear_depth_texture, nearest_sampler), ivec3(blocker_pos / int(params.scale), params.view), 0).r;
		bool dynamic_caster = texelFetch(sampler2D(normal_roughness_buffer, nearest_sampler), blocker_pos, 0).w > 0.5;
		// The blocker point is on the side facing the light, which is visible if the camera is near the
		// light, otherwise the visible surface of the same object is close enough to share its motion.
		if (dynamic_caster && abs(visible_depth + blocker.z) < clamp(0.1 * -blocker.z, 0.05, 1.0)) {
			vec2 velocity = texelFetch(sampler2D(velocity_buffer, nearest_sampler), blocker_pos, 0).xy;
			// Where the blocker would be last frame if only the camera had moved, and where it really was.
			vec3 prev_view_blocker = (resolve_data.view_to_prev_view * vec4(blocker, 1.0)).xyz;
			vec3 static_screen = project(get_prev_projection(), prev_view_blocker);
			vec2 object_motion = blocker_screen.xy + velocity - static_screen.xy;
			if (length(object_motion * vec2(params.screen_size)) > 0.25) {
				// Motion vectors don't tell the motion along the view direction, so keep the depth.
				vec3 prev_view_moved = unproject(get_prev_inv_projection(), vec3(static_screen.xy + object_motion, static_screen.z));
				prev_blocker = (resolve_data.prev_view_to_view * vec4(prev_view_moved, 1.0)).xyz;
				moved = true;
			}
		}
	}

	if (!moved) {
		return false;
	}

	vec3 ray = directional ? -prev_light.xyz : normalize(prev_blocker - prev_light.xyz);
	float ray_dot_normal = dot(ray, p_normal);
	if (abs(ray_dot_normal) < 0.05) {
		return false; // Grazing, the intersection is unstable.
	}
	float t = dot(p_vertex - prev_blocker, p_normal) / ray_dot_normal;
	if (t < 0.0) {
		return false;
	}

	r_prev_vertex = prev_blocker + ray * t;
	vec3 prev_view_pos = (resolve_data.view_to_prev_view * vec4(r_prev_vertex, 1.0)).xyz;
	r_prev_uv = project(get_prev_projection(), prev_view_pos).xy;
	return true;
}

ivec2 get_tile_pos(uint p_index) {
	return params.rect_offset + ivec2(gl_WorkGroupID.xy) * GROUP_SIZE - TILE_BORDER + ivec2(p_index % TILE_SIZE, p_index / TILE_SIZE);
}

// The mask is only valid inside the light's rect.
bool is_in_rect(ivec2 p_pos) {
	return all(greaterThanEqual(p_pos, params.rect_offset)) && all(lessThan(p_pos, params.rect_offset + params.rect_size));
}

void load_tile_shadow() {
	uint shadow_min = 0xFFFFFFFF;
	uint shadow_max = 0;
	for (uint i = gl_LocalInvocationIndex; i < TILE_SIZE * TILE_SIZE; i += GROUP_SIZE * GROUP_SIZE) {
		ivec2 pos = get_tile_pos(i);
		if (!is_in_rect(pos)) {
			tile_shadow[i] = vec2(1.0, 0.0);
			continue;
		}
		vec2 shadow = texelFetch(sampler2DArray(mask_texture, nearest_sampler), ivec3(pos, params.view), 0).rg;
		tile_shadow[i] = shadow;
		shadow_min = min(shadow_min, floatBitsToUint(shadow.x));
		shadow_max = max(shadow_max, floatBitsToUint(shadow.x));
	}
	atomicMin(tile_shadow_min, shadow_min);
	atomicMax(tile_shadow_max, shadow_max);
}

void load_tile_normal_depth() {
	for (uint i = gl_LocalInvocationIndex; i < TILE_SIZE * TILE_SIZE; i += GROUP_SIZE * GROUP_SIZE) {
		ivec2 pos = get_tile_pos(i);
		// A depth of 0 excludes a texel from the filter.
		if (!is_in_rect(pos)) {
			tile_normal_depth[i] = vec4(0.0);
			continue;
		}
		vec3 normal = texelFetch(sampler2D(normal_roughness_buffer, nearest_sampler), texel_to_screen(pos), 0).xyz * 2.0 - 1.0;
		float linear_depth = texelFetch(sampler2DArray(linear_depth_texture, nearest_sampler), ivec3(pos, params.view), 0).r;
		tile_normal_depth[i] = vec4(normalize(normal), linear_depth);
	}
}

void main() {
	if (gl_LocalInvocationIndex == 0) {
		tile_shadow_min = 0xFFFFFFFF;
		tile_shadow_max = 0;
	}
	barrier();
	load_tile_shadow();
	barrier();

	// Most tiles are fully lit or fully shadowed. There the filter below would return the same value
	// for every pixel, and the history wouldn't change it, so skip the rest. The condition is the same
	// for the whole group, so the barrier after it is still reached by all invocations or none.
	if (uintBitsToFloat(tile_shadow_max) - uintBitsToFloat(tile_shadow_min) < 0.001) {
		if (all(lessThan(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
			ivec2 pos = params.rect_offset + ivec2(gl_GlobalInvocationID.xy);
			imageStore(history_image, ivec3(pos, params.layer), vec4(uintBitsToFloat(tile_shadow_max), resolve_data.max_history_length, 0.0, 0.0));
		}
		return;
	}

	load_tile_normal_depth();
	barrier();

	if (any(greaterThanEqual(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
		return;
	}
	ivec2 pos = params.rect_offset + ivec2(gl_GlobalInvocationID.xy);
	ivec3 out_pos = ivec3(pos, params.layer);
	ivec2 screen_pos = texel_to_screen(pos);
	uint center = (gl_LocalInvocationID.y + TILE_BORDER) * TILE_SIZE + gl_LocalInvocationID.x + TILE_BORDER;

	vec4 center_normal_depth = tile_normal_depth[center];
	float center_depth = center_normal_depth.w;
	if (center_depth <= 0.0) {
		imageStore(history_image, out_pos, vec4(1.0, 0.0, 0.0, 0.0));
		return;
	}
	float center_shadow = tile_shadow[center].x;

	// Mean and deviation of the noisy shadow over the neighbors on the same surface.
	float weight_sum = 0.0;
	float moment1 = 0.0;
	float moment2 = 0.0;
	// Pixels next to the shadow's edge only see the receiver's own surface, so use the largest blocker
	// distance around the pixel rather than the average.
	float blocker_distance = 0.0;
	// Largest depth step to a direct neighbor on the same surface. Surfaces seen at grazing angles change
	// depth quickly from pixel to pixel, so the history taps can't match the expected depth closely there.
	float depth_slope = 0.0;
	float shadow_min = 1.0;
	float shadow_max = 0.0;
	for (int y = -TILE_BORDER; y <= TILE_BORDER; y++) {
		for (int x = -TILE_BORDER; x <= TILE_BORDER; x++) {
			uint i = uint(int(center) + y * TILE_SIZE + x);
			vec4 normal_depth = tile_normal_depth[i];
			if (normal_depth.w > 0.0 && abs(normal_depth.w - center_depth) < 0.05 * center_depth && dot(normal_depth.xyz, center_normal_depth.xyz) > 0.8) {
				vec2 s = tile_shadow[i];
				if (abs(x) + abs(y) == 1) {
					depth_slope = max(depth_slope, abs(normal_depth.w - center_depth));
				}
				weight_sum += 1.0;
				moment1 += s.x;
				moment2 += s.x * s.x;
				shadow_min = min(shadow_min, s.x);
				shadow_max = max(shadow_max, s.x);
				blocker_distance = max(blocker_distance, s.y);
			}
		}
	}
	// The center always passes its own test, so weight_sum is at least 1.
	float mean = moment1 / weight_sum;
	float deviation = sqrt(max(moment2 / weight_sum - mean * mean, 0.0));

	// Where the neighbors all agree, which is the case for most fully lit and fully shadowed pixels, the
	// clamp below leaves nothing of the history, so skip reading it.
	if (shadow_max - shadow_min < 0.001) {
		imageStore(history_image, out_pos, vec4(mean, resolve_data.max_history_length, 0.0, 0.0));
		return;
	}

	// Godot's motion vectors point from the current to the previous position, in UV units.
	vec2 velocity = texelFetch(sampler2D(velocity_buffer, nearest_sampler), screen_pos, 0).xy;
	vec2 prev_uv = (vec2(screen_pos) + 0.5) / vec2(params.screen_size) + velocity;
	bool moving = length(velocity * vec2(params.screen_size)) > 0.25;

	// Values over 0.5 mark dynamic objects, see the depth pre-pass in scene_forward_clustered.glsl.
	bool dynamic_receiver = texelFetch(sampler2D(normal_roughness_buffer, nearest_sampler), screen_pos, 0).w > 0.5;

	// Where the surface was last frame, to reject history that belonged to another surface.
	float expected_prev_depth = center_depth;
	float depth_tolerance = 0.1;
	bool shadow_moved = false;
	if (!dynamic_receiver) {
		vec3 vertex = reconstruct_view_pos(screen_pos, read_depth(screen_pos));
		vec3 prev_vertex = vertex;
		if (blocker_distance > 0.0 || bool(params.flags & FLAG_LIGHT_MOVED)) {
			shadow_moved = get_shadow_prev_uv(vertex, center_normal_depth.xyz, blocker_distance, prev_uv, prev_vertex);
		}
		expected_prev_depth = -(resolve_data.view_to_prev_view * vec4(prev_vertex, 1.0)).z;
		depth_tolerance = 0.02;
	}

	float history = 0.0;
	float history_length = 0.0;
	if (!bool(params.flags & FLAG_RESET)) {
		// Texel i holds screen pixel i * scale, whose center is at i * scale + 0.5.
		vec2 history_pos = (prev_uv * vec2(params.screen_size) - 0.5) / float(params.scale);
		ivec2 base = ivec2(floor(history_pos));
		vec2 f = history_pos - vec2(base);
		ivec2 prev_rect_end = params.prev_rect.xy + params.prev_rect.zw;

		float tap_weight_sum = 0.0;
		for (int i = 0; i < 4; i++) {
			ivec2 tap = base + ivec2(i & 1, i >> 1);
			if (any(lessThan(tap, params.prev_rect.xy)) || any(greaterThanEqual(tap, prev_rect_end))) {
				continue;
			}
			float prev_depth = texelFetch(sampler2DArray(prev_linear_depth_texture, nearest_sampler), ivec3(tap, params.view), 0).r;
			if (abs(prev_depth - expected_prev_depth) > depth_tolerance * expected_prev_depth + depth_slope) {
				continue;
			}
			vec2 bilinear = mix(1.0 - f, f, vec2(ivec2(i & 1, i >> 1)));
			float w = bilinear.x * bilinear.y;
			vec2 prev = texelFetch(sampler2DArray(prev_history_texture, nearest_sampler), ivec3(tap, params.layer), 0).rg;
			history += prev.r * w;
			history_length += prev.g * w;
			tap_weight_sum += w;
		}

		if (tap_weight_sum > 0.01) {
			history /= tap_weight_sum;
			history_length /= tap_weight_sum;
		} else {
			history_length = 0.0;
		}
	}

	// Clamping the history to the shadow values around the pixel removes ghosting. Shadows that are fully
	// lit or fully dark have no deviation there, so they follow moving shadows at once.
	float clip_scale = moving ? 1.0 : 1.5;
	float clipped_history = clamp(history, mean - clip_scale * deviation, mean + clip_scale * deviation);
	if (abs(history - clipped_history) > max(0.5 * deviation, 0.04)) {
		// The shadow changed, follow the new value quickly.
		history_length = min(history_length, 3.0);
	}

	// The shadow motion vector is an approximation, so trust less history when following it.
	float max_history_length = shadow_moved ? resolve_data.max_history_length_shadow_moved : (moving ? resolve_data.max_history_length_moving : resolve_data.max_history_length);
	history_length = min(history_length + 1.0, max_history_length);
	float accumulated = mix(clipped_history, center_shadow, 1.0 / history_length);
	// Until a pixel has a few frames of history, the spatial mean hides the noise better.
	float result = mix(mean, accumulated, smoothstep(1.0, 6.0, history_length));

	imageStore(history_image, out_pos, vec4(result, history_length, 0.0, 0.0));
}

#endif // MODE_RESOLVE

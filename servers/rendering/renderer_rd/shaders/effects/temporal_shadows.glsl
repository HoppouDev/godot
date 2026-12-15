#[compute]

#version 450

#VERSION_DEFINES

// Accumulates the soft shadows of a few lights over frames, which hides the noise of their filtering.
// MODE_DEPTH stores the linear depth used to detect disocclusions, MODE_MASK evaluates the noisy shadow
// of one light, MODE_MOMENTS_H and MODE_MOMENTS_V measure the mean and spread of that shadow around each
// pixel, and MODE_RESOLVE blends the shadow into the light's history.

#define M_PI 3.14159265359
#define MAX_VIEWS 2

#define GROUP_SIZE 8
// Marks the tiles whose shadow varies, see the mask pass. The bits of any shadow are below it.
#define TILE_VARIES 0xFFFFFFFFu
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
// Shadow motion vectors are turned off: moving shadows only rely on the clamp.
#define FLAG_NO_SHADOW_MOTION (1 << 2)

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

#if defined(MODE_RESOLVE) || defined(MODE_MOMENTS_H) || defined(MODE_MOMENTS_V)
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
// Per tile of the group size, the bits of the shadow if it's the same over the tile, or TILE_VARIES.
layout(r32ui, set = 0, binding = 13) uniform restrict writeonly uimage2DArray tile_image;
// Blue noise in two channels, which starts each texel's sequence, see evaluate_shadow().
layout(set = 0, binding = 14) uniform texture2D blue_noise_texture;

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
// Whether to write the tiles, which only the penumbra moments use.
layout(constant_id = 5) const bool classify_tiles = false;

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

// The scene shaders offset interleaved gradient noise by the frame, so at each pixel the disk's rotation and
// radius change in lockstep over frames, and the accumulated shadow converges to a value that depends on the
// pixel's position: bands across large penumbras. Each texel here walks the 2D R2 sequence from a start in a
// blue noise texture instead, which covers every rotation and radius evenly over frames. Shifting blue noise
// keeps it blue, so each frame's noise is also blue: fine grain that the resolve's neighborhood averages
// well, where white noise would be coarser. The starts can't come from interleaved gradient noise or another
// regular pattern: what each texel converges to depends on its start, and regular starts line up into bands.
float shadow_disk_angle;
#define SHADOW_DISK_ANGLE(m_frame) shadow_disk_angle

// The resolve follows moving casters with it.
#define SHADOW_BLOCKER_DISTANCE_USED

#define DIRECTIONAL_SHADOW_PROCESS_USED
// Area lights with a grid of shadow maps sample a few cells per frame, see light_process_area_shadow_sampled().
#define AREA_SHADOW_SAMPLED_USED
// RendererLightStorage::AREA_LIGHT_SHADOW_GRID.
#define AREA_SHADOW_GRID 3
// How many cells each texel samples per frame.
#define AREA_SHADOW_CELL_SAMPLES 2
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

// The light's shadow at texel p_texel of the tier, and the distance to the blocker.
vec2 evaluate_shadow(ivec2 p_texel) {
	ivec2 pos = texel_to_screen(p_texel);

	float depth = read_depth(pos);
	if (depth == 0.0) {
		return vec2(1.0, 0.0);
	}

	vec3 vertex = reconstruct_view_pos(pos, depth);
	// Indexed by texel, not by screen pixel: tiers at lower resolutions would only read every second or fourth
	// value, which isn't blue noise anymore. The R2 sequence's step is the inverse of the plastic number's powers.
	vec2 start = texelFetch(sampler2D(blue_noise_texture, nearest_sampler), p_texel & 63, 0).rg;
	vec2 noise = fract(start + float(params.frame) * vec2(0.7548776662, 0.5698402910));
	shadow_disk_angle = noise.x * 2.0 * M_PI;
	shadow_kernel_jitter = noise.y;
	// Picks the cell of an area light's shadow. Another texel of the blue noise doesn't correlate with the disk,
	// and the golden ratio spreads each texel's picks evenly over frames.
	float cell_noise = fract(texelFetch(sampler2D(blue_noise_texture, nearest_sampler), (p_texel + ivec2(32, 32)) & 63, 0).r + float(params.frame) * 0.6180339887);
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
				shadow = float(light_process_area_shadow_sampled(idx, vertex, normal, frame, cell_noise, blocker_distance));
			}
		}
	}

	return vec2(shadow, blocker_distance);
}

// Range of the shadow over the group, as the bits of non-negative floats, which sort like the floats.
shared uint group_shadow_min;
shared uint group_shadow_max;

void main() {
	// Classifying the tile makes the group wait for its slowest invocation, which costs more than it saves
	// without the penumbra moments, so it's a specialization constant.
	if (classify_tiles) {
		if (gl_LocalInvocationIndex == 0) {
			group_shadow_min = 0xFFFFFFFF;
			group_shadow_max = 0;
		}
		barrier();
	}

	bool in_rect = all(lessThan(gl_GlobalInvocationID.xy, uvec2(params.rect_size)));
	if (in_rect) {
		ivec2 texel = params.rect_offset + ivec2(gl_GlobalInvocationID.xy);
		vec2 shadow = evaluate_shadow(texel);
		imageStore(mask_image, ivec3(texel, params.view), vec4(shadow, 0.0, 0.0));
		if (classify_tiles) {
			atomicMin(group_shadow_min, floatBitsToUint(shadow.x));
			atomicMax(group_shadow_max, floatBitsToUint(shadow.x));
		}
	}

	if (!classify_tiles) {
		return;
	}
	barrier();

	// Classifies the group's tile for the penumbra moments, like AMD's shadow denoiser: most tiles are fully
	// lit or fully shadowed, where there's nothing to filter. Every tile of the light's rect is written, so
	// the tiles need no clearing between lights.
	if (gl_LocalInvocationIndex == 0) {
		bool uniform_tile = uintBitsToFloat(group_shadow_max) - uintBitsToFloat(group_shadow_min) < 0.001;
		imageStore(tile_image, ivec3(gl_WorkGroupID.xy, params.view), uvec4(uniform_tile ? group_shadow_max : TILE_VARIES));
	}
}

#endif // MODE_MASK

#if defined(MODE_RESOLVE) || defined(MODE_MOMENTS_H) || defined(MODE_MOMENTS_V)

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
	// For penumbra lights, x is the size of a positional light or the tangent of a directional light's
	// angular radius, and y is 1 for directional lights. x is 0 for lights without a penumbra.
	vec4 light_size[MAX_SLOTS];
}
resolve_data;

// The tiles written by the mask pass, one per group, see TILE_VARIES.
layout(set = 0, binding = 12) uniform utexture2DArray tile_texture;

// Whether the tiles within p_extent tiles of the group's tile all have the same shadow, ignoring those
// outside the light's rect. Returns the shadow's bits in r_shadow_bits.
bool are_tiles_uniform(ivec2 p_extent, out uint r_shadow_bits) {
	ivec2 tile_count = (params.rect_size + GROUP_SIZE - 1) / GROUP_SIZE;
	ivec2 tile = ivec2(gl_WorkGroupID.xy);
	r_shadow_bits = texelFetch(usampler2DArray(tile_texture, nearest_sampler), ivec3(tile, params.view), 0).r;
	if (r_shadow_bits == TILE_VARIES) {
		return false;
	}
	for (int y = -p_extent.y; y <= p_extent.y; y++) {
		for (int x = -p_extent.x; x <= p_extent.x; x++) {
			ivec2 neighbor = tile + ivec2(x, y);
			if (all(greaterThanEqual(neighbor, ivec2(0))) && all(lessThan(neighbor, tile_count)) && texelFetch(usampler2DArray(tile_texture, nearest_sampler), ivec3(neighbor, params.view), 0).r != r_shadow_bits) {
				return false;
			}
		}
	}
	return true;
}

#endif

#if defined(MODE_MOMENTS_H) || defined(MODE_MOMENTS_V)

// The moments are measured over the penumbra around each pixel, like NVIDIA's shadow denoiser sizes its
// blur: small around contact shadows, which keeps them sharp, and large in wide penumbrae, where more
// pixels give better statistics. They're measured in two separable passes.
#define MOMENTS_RADIUS 8
// Around lights without a penumbra size, a 5x5 neighborhood.
#define MOMENTS_DEFAULT_RADIUS 2.0
#define ROW_SIZE (GROUP_SIZE + MOMENTS_RADIUS * 2)

layout(set = 0, binding = 4) uniform texture2DArray linear_depth_texture;

shared float row_depth[GROUP_SIZE * ROW_SIZE];

bool is_in_rect(ivec2 p_pos) {
	return all(greaterThanEqual(p_pos, params.rect_offset)) && all(lessThan(p_pos, params.rect_offset + params.rect_size));
}

// The texel loaded at index p_index of a group's rows, which extend MOMENTS_RADIUS texels before and after
// the group along the pass's axis, and the index of the row data in shared memory. Consecutive indices
// load consecutive texels of a screen row, so the loads coalesce in both passes.
ivec2 get_row_pos(uint p_index, out uint r_shared_index) {
	ivec2 group_origin = params.rect_offset + ivec2(gl_WorkGroupID.xy) * GROUP_SIZE;
#ifdef MODE_MOMENTS_H
	ivec2 offset = ivec2(int(p_index % ROW_SIZE) - MOMENTS_RADIUS, int(p_index / ROW_SIZE));
	r_shared_index = p_index;
#else
	ivec2 offset = ivec2(int(p_index % GROUP_SIZE), int(p_index / GROUP_SIZE) - MOMENTS_RADIUS);
	// Stored column by column, so a column of the group is a row of the shared data.
	r_shared_index = uint(offset.x) * ROW_SIZE + uint(offset.y + MOMENTS_RADIUS);
#endif
	return group_origin + offset;
}

// The normals are left out: within a penumbra, depth alone separates the surfaces well enough, and
// loading them costs more than the rest of the pass.
float load_depth(ivec2 p_pos) {
	return texelFetch(sampler2DArray(linear_depth_texture, nearest_sampler), ivec3(p_pos, params.view), 0).r;
}

bool is_same_depth(float p_depth, float p_center_depth) {
	return p_depth > 0.0 && abs(p_depth - p_center_depth) < 0.05 * p_center_depth;
}

#endif

#ifdef MODE_MOMENTS_H

layout(set = 0, binding = 3) uniform texture2DArray mask_texture;
// Mean and mean square of the shadow along the row, and the radius they were measured over.
layout(rgba16f, set = 0, binding = 11) uniform restrict writeonly image2DArray moments_h_image;

shared vec2 row_shadow[GROUP_SIZE * ROW_SIZE]; // Shadow and blocker distance.

// The penumbra radius at p_pos in texels, from the distance to the nearest blocker, with the formulas of
// NVIDIA's shadow denoiser.
float get_penumbra_radius(ivec2 p_pos, float p_blocker_distance) {
	vec4 light_size = resolve_data.light_size[params.slot];
	if (light_size.x <= 0.0) {
		return MOMENTS_DEFAULT_RADIUS;
	}
	if (p_blocker_distance <= 0.0) {
		return 1.0;
	}
	ivec2 screen_pos = texel_to_screen(p_pos);
	vec3 vertex = reconstruct_view_pos(screen_pos, read_depth(screen_pos));
	float radius;
	if (light_size.y > 0.0) {
		radius = p_blocker_distance * light_size.x;
	} else {
		float light_distance = distance(resolve_data.light_position[params.slot].xyz, vertex);
		radius = 0.5 * light_size.x * p_blocker_distance / max(light_distance - p_blocker_distance, 0.001);
	}
	// From view units to texels of this tier.
	float pixels_per_unit = scene_data_block.data.projection_matrix_view[params.view][1][1] * 0.5 * float(params.screen_size.y) / max(-vertex.z, 0.0001);
	return clamp(radius * pixels_per_unit / float(params.scale), 1.0, float(MOMENTS_RADIUS));
}

void main() {
	// Where the rows reach only tiles with the same shadow, there's nothing to filter. The condition is the
	// same for the whole group, which returns before any barrier.
	uint shadow_bits;
	if (are_tiles_uniform(ivec2(1, 0), shadow_bits)) {
		if (all(lessThan(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
			float shadow = uintBitsToFloat(shadow_bits);
			imageStore(moments_h_image, ivec3(params.rect_offset + ivec2(gl_GlobalInvocationID.xy), params.view), vec4(shadow, shadow * shadow, 1.0, 0.0));
		}
		return;
	}

	for (uint i = gl_LocalInvocationIndex; i < GROUP_SIZE * ROW_SIZE; i += GROUP_SIZE * GROUP_SIZE) {
		uint shared_index;
		ivec2 pos = get_row_pos(i, shared_index);
		// A negative shadow marks the texels outside the light's rect, which aren't measured.
		vec2 shadow = is_in_rect(pos) ? texelFetch(sampler2DArray(mask_texture, nearest_sampler), ivec3(pos, params.view), 0).rg : vec2(-1.0, 0.0);
		row_shadow[shared_index] = shadow;
		row_depth[shared_index] = shadow.x >= 0.0 ? load_depth(pos) : 0.0;
	}
	barrier();

	if (any(greaterThanEqual(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
		return;
	}
	ivec2 pos = params.rect_offset + ivec2(gl_GlobalInvocationID.xy);
	uint center = gl_LocalInvocationID.y * ROW_SIZE + gl_LocalInvocationID.x + MOMENTS_RADIUS;
	vec2 center_shadow = row_shadow[center];

	float center_depth = row_depth[center];
	float radius = get_penumbra_radius(pos, center_shadow.y);
	int radius_texels = int(radius + 0.5);
	float count = 0.0;
	float moment1 = 0.0;
	float moment2 = 0.0;
	for (int x = -MOMENTS_RADIUS; x <= MOMENTS_RADIUS; x++) {
		uint i = uint(int(center) + x);
		if (abs(x) <= radius_texels && row_shadow[i].x >= 0.0 && is_same_depth(row_depth[i], center_depth)) {
			float shadow = row_shadow[i].x;
			count += 1.0;
			moment1 += shadow;
			moment2 += shadow * shadow;
		}
	}
	// The center is on its own surface unless it's the sky.
	count = max(count, 1.0);
	imageStore(moments_h_image, ivec3(pos, params.view), vec4(moment1 / count, moment2 / count, radius, 0.0));
}

#endif // MODE_MOMENTS_H

#ifdef MODE_MOMENTS_V

layout(set = 0, binding = 3) uniform texture2DArray moments_h_texture;
// Mean and mean square of the shadow around each pixel.
layout(rg16f, set = 0, binding = 11) uniform restrict writeonly image2DArray moments_image;

shared vec4 row_moments[GROUP_SIZE * ROW_SIZE];

void main() {
	// The columns reach the rows of the tiles above and below, which themselves reach the tiles beside them.
	uint shadow_bits;
	if (are_tiles_uniform(ivec2(1, 1), shadow_bits)) {
		if (all(lessThan(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
			float shadow = uintBitsToFloat(shadow_bits);
			imageStore(moments_image, ivec3(params.rect_offset + ivec2(gl_GlobalInvocationID.xy), params.view), vec4(shadow, shadow * shadow, 0.0, 0.0));
		}
		return;
	}

	for (uint i = gl_LocalInvocationIndex; i < GROUP_SIZE * ROW_SIZE; i += GROUP_SIZE * GROUP_SIZE) {
		uint shared_index;
		ivec2 pos = get_row_pos(i, shared_index);
		vec4 moments = is_in_rect(pos) ? texelFetch(sampler2DArray(moments_h_texture, nearest_sampler), ivec3(pos, params.view), 0) : vec4(-1.0);
		row_moments[shared_index] = moments;
		row_depth[shared_index] = moments.x >= 0.0 ? load_depth(pos) : 0.0;
	}
	barrier();

	if (any(greaterThanEqual(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
		return;
	}
	ivec2 pos = params.rect_offset + ivec2(gl_GlobalInvocationID.xy);
	// The vertical pass runs over the transposed group, so the row index is along the column.
	uint center = gl_LocalInvocationID.x * ROW_SIZE + gl_LocalInvocationID.y + MOMENTS_RADIUS;
	vec4 center_moments = row_moments[center];

	float center_depth = row_depth[center];
	int radius_texels = int(center_moments.z + 0.5);
	float count = 0.0;
	vec2 moments = vec2(0.0);
	for (int y = -MOMENTS_RADIUS; y <= MOMENTS_RADIUS; y++) {
		uint i = uint(int(center) + y);
		if (abs(y) <= radius_texels && row_moments[i].x >= 0.0 && is_same_depth(row_depth[i], center_depth)) {
			count += 1.0;
			moments += row_moments[i].xy;
		}
	}
	count = max(count, 1.0);
	imageStore(moments_image, ivec3(pos, params.view), vec4(moments / count, 0.0, 0.0));
}

#endif // MODE_MOMENTS_V

#ifdef MODE_RESOLVE

layout(set = 0, binding = 3) uniform texture2DArray mask_texture;
layout(set = 0, binding = 4) uniform texture2DArray linear_depth_texture;
layout(set = 0, binding = 5) uniform texture2DArray prev_linear_depth_texture;
layout(set = 0, binding = 6) uniform texture2D normal_roughness_buffer;
layout(set = 0, binding = 7) uniform texture2D velocity_buffer;
layout(set = 0, binding = 8) uniform texture2DArray prev_history_texture;
layout(rg16f, set = 0, binding = 9) uniform restrict writeonly image2DArray history_image;
// Whether the tier measures the moments over the penumbra, see MODE_MOMENTS_H. Without them, the
// statistics come from a 5x5 neighborhood, and the tiles aren't classified.
layout(constant_id = 0) const bool use_penumbra_moments = false;
// Mean and mean square of the shadow over the penumbra around each pixel, see MODE_MOMENTS_V.
layout(set = 0, binding = 11) uniform texture2DArray moments_texture;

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
	// Where the group's neighborhood only reaches tiles with the same shadow, the filter below would return
	// that shadow, and the history wouldn't change it. The whole group returns before any barrier.
	uint shadow_bits;
	// The tiles are only classified for the penumbra moments.
	if (use_penumbra_moments && are_tiles_uniform(ivec2(1, 1), shadow_bits)) {
		if (all(lessThan(gl_GlobalInvocationID.xy, uvec2(params.rect_size)))) {
			imageStore(history_image, ivec3(params.rect_offset + ivec2(gl_GlobalInvocationID.xy), params.layer), vec4(uintBitsToFloat(shadow_bits), resolve_data.max_history_length, 0.0, 0.0));
		}
		return;
	}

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

	// Pixels next to the shadow's edge only see the receiver's own surface, so use the largest blocker
	// distance around the pixel rather than the average.
	float blocker_distance = 0.0;
	// Largest depth step to a direct neighbor on the same surface. Surfaces seen at grazing angles change
	// depth quickly from pixel to pixel, so the history taps can't match the expected depth closely there.
	float depth_slope = 0.0;
	float shadow_min = 1.0;
	float shadow_max = 0.0;
	// Mean and deviation of the noisy shadow over the neighbors on the same surface, for tiers that don't
	// measure them over the penumbra.
	float weight_sum = 0.0;
	float moment1 = 0.0;
	float moment2 = 0.0;
	for (int y = -TILE_BORDER; y <= TILE_BORDER; y++) {
		for (int x = -TILE_BORDER; x <= TILE_BORDER; x++) {
			uint i = uint(int(center) + y * TILE_SIZE + x);
			vec4 normal_depth = tile_normal_depth[i];
			if (normal_depth.w > 0.0 && abs(normal_depth.w - center_depth) < 0.05 * center_depth && dot(normal_depth.xyz, center_normal_depth.xyz) > 0.8) {
				vec2 s = tile_shadow[i];
				if (abs(x) + abs(y) == 1) {
					depth_slope = max(depth_slope, abs(normal_depth.w - center_depth));
				}
				shadow_min = min(shadow_min, s.x);
				shadow_max = max(shadow_max, s.x);
				blocker_distance = max(blocker_distance, s.y);
				weight_sum += 1.0;
				moment1 += s.x;
				moment2 += s.x * s.x;
			}
		}
	}
	// Where the neighbors all agree, which is the case for most fully lit and fully shadowed pixels, the
	// clamp below leaves nothing of the history, so skip reading it. The center always passes its own test.
	if (shadow_max - shadow_min < 0.001) {
		imageStore(history_image, out_pos, vec4(shadow_min, resolve_data.max_history_length, 0.0, 0.0));
		return;
	}

	// The center always passes its own test, so weight_sum is at least 1.
	vec2 moments = vec2(moment1, moment2) / weight_sum;
	if (use_penumbra_moments) {
		moments = texelFetch(sampler2DArray(moments_texture, nearest_sampler), ivec3(pos, params.view), 0).rg;
	}
	float mean = moments.x;
	float deviation = sqrt(max(moments.y - mean * mean, 0.0));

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
		if (!bool(params.flags & FLAG_NO_SHADOW_MOTION) && (blocker_distance > 0.0 || bool(params.flags & FLAG_LIGHT_MOVED))) {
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
	float clip_scale = moving ? 0.5 : 0.75;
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

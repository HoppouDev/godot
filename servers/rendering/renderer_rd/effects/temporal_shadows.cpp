/**************************************************************************/
/*  temporal_shadows.cpp                                                  */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "temporal_shadows.h"
#include "temporal_shadows_blue_noise.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

#define RB_TEMPORAL_SHADOWS_MASK SNAME("mask")
#define RB_TEMPORAL_SHADOWS_HISTORY0 SNAME("history0")
#define RB_TEMPORAL_SHADOWS_HISTORY1 SNAME("history1")
#define RB_TEMPORAL_SHADOWS_DEPTH0 SNAME("depth0")
#define RB_TEMPORAL_SHADOWS_DEPTH1 SNAME("depth1")
#define RB_TEMPORAL_SHADOWS_MOMENTS_H SNAME("moments_h")
#define RB_TEMPORAL_SHADOWS_MOMENTS SNAME("moments")
#define RB_TEMPORAL_SHADOWS_TILES SNAME("tiles")

RSE::ShadowQuality TemporalShadows::get_tier_shadow_quality(RSE::ShadowQuality p_project_quality, SampleQuality p_sample_quality) {
	if (p_project_quality <= RSE::SHADOW_QUALITY_SOFT_VERY_LOW) {
		return p_project_quality;
	}
	switch (p_sample_quality) {
		case SAMPLE_QUALITY_REDUCED:
			return RSE::ShadowQuality(p_project_quality - 1);
		case SAMPLE_QUALITY_MINIMUM:
			return RSE::SHADOW_QUALITY_SOFT_VERY_LOW;
		default:
			return p_project_quality;
	}
}

float TemporalShadows::get_history_length(float p_time, float p_time_step) {
	// Without a frame time, such as on the first frame, assume 60 FPS.
	const float time_step = p_time_step > 0.0 ? p_time_step : 1.0 / 60.0;
	// Fewer than 4 frames doesn't hide the noise. The upper limit keeps the blend factor 1 / length precise
	// in half precision, where the history length is stored.
	return CLAMP(Math::round(p_time / time_step), 4.0f, 128.0f);
}

uint32_t TemporalShadows::get_probe_buffer_size() {
	return PROBE_WIDTH * PROBE_HEIGHT * 4 * sizeof(float);
}

bool TemporalShadows::can_write_probe(const Size2i &p_texel_count) {
	// With fewer than two texels per cell, some cells have no texel at their center.
	return p_texel_count.width >= int(PROBE_WIDTH * 2) && p_texel_count.height >= int(PROBE_HEIGHT * 2);
}

bool TemporalShadows::is_probe_current(uint64_t p_frame, uint64_t p_probe_frame) {
	return p_probe_frame + PROBE_MAX_AGE >= p_frame;
}

float TemporalShadows::get_mean_attenuation(const LightReach &p_light, const Vector3 *p_points, uint32_t p_point_count, uint32_t &r_reached) {
	r_reached = 0;
	if (p_light.range <= 0.0) {
		return 0.0;
	}
	// The distance attenuation grows without bound near the light, so points closer than this count
	// as if they were this far. A few points next to the light shouldn't decide its rank.
	const float min_distance = 0.05 * p_light.range;
	float sum = 0.0;
	for (uint32_t i = 0; i < p_point_count; i++) {
		const Vector3 to_point = p_points[i] - p_light.position;
		const float distance = to_point.length();
		if (distance >= p_light.range) {
			continue;
		}
		float attenuation = 1.0;
		if (distance > 0.0 && (p_light.front_only || p_light.cos_cone > -1.0)) {
			const float cos_angle = p_light.direction.dot(to_point / distance);
			if (p_light.front_only && cos_angle <= 0.0) {
				continue;
			}
			if (p_light.cos_cone > -1.0) {
				if (cos_angle <= p_light.cos_cone) {
					continue;
				}
				// The cone falloff of the scene shaders.
				const float rim = MAX(1e-4f, (1.0f - cos_angle) / (1.0f - p_light.cos_cone));
				attenuation = 1.0 - Math::pow(rim, p_light.cone_attenuation);
			}
		}
		// get_omni_attenuation() of the scene shaders.
		float nd = distance / p_light.range;
		nd *= nd;
		nd *= nd;
		nd = MAX(1.0f - nd, 0.0f);
		attenuation *= nd * nd * Math::pow(MAX(distance, min_distance), -p_light.attenuation);
		sum += attenuation;
		r_reached++;
	}
	return r_reached > 0 ? sum / r_reached : 0.0;
}

float TemporalShadows::get_score(float p_coverage, float p_brightness, float p_max_brightness) {
	if (p_brightness <= 0.0 || p_max_brightness <= 0.0) {
		return 0.0;
	}
	// The square root keeps the brightness from outweighing the coverage: a light a quarter as bright
	// counts like one covering half as much of the screen.
	return p_coverage * Math::sqrt(MIN(p_brightness / p_max_brightness, 1.0f));
}

void TemporalShadows::assign_slots(const SlotCandidate *p_candidates, uint32_t p_candidate_count, RID *r_slots, uint32_t p_slot_count, float p_hysteresis) {
	struct RankedCandidate {
		uint32_t index = 0;
		float score = 0.0;
		uint64_t id = 0;

		bool operator<(const RankedCandidate &p_other) const {
			// Highest score first. Ties go to the light created first, which doesn't change from frame to
			// frame like the order of the candidates can.
			return score > p_other.score || (score == p_other.score && id < p_other.id);
		}
	};

	LocalVector<RankedCandidate> ranked;
	ranked.resize(p_candidate_count);
	for (uint32_t i = 0; i < p_candidate_count; i++) {
		float score = p_candidates[i].score;
		for (uint32_t s = 0; s < p_slot_count; s++) {
			if (r_slots[s] == p_candidates[i].light_instance) {
				score *= p_hysteresis;
				break;
			}
		}
		ranked[i] = { i, score, p_candidates[i].light_instance.get_id() };
	}
	ranked.sort();

	const uint32_t selected_count = MIN(p_slot_count, p_candidate_count);

	// Free the slots of lights that weren't selected.
	for (uint32_t s = 0; s < p_slot_count; s++) {
		if (r_slots[s].is_null()) {
			continue;
		}
		bool selected = false;
		for (uint32_t k = 0; k < selected_count; k++) {
			if (p_candidates[ranked[k].index].light_instance == r_slots[s]) {
				selected = true;
				break;
			}
		}
		if (!selected) {
			r_slots[s] = RID();
		}
	}

	// Selected lights without a slot take the first free one.
	for (uint32_t k = 0; k < selected_count; k++) {
		const RID light_instance = p_candidates[ranked[k].index].light_instance;
		bool has_slot = false;
		for (uint32_t s = 0; s < p_slot_count; s++) {
			if (r_slots[s] == light_instance) {
				has_slot = true;
				break;
			}
		}
		if (has_slot) {
			continue;
		}
		for (uint32_t s = 0; s < p_slot_count; s++) {
			if (r_slots[s].is_null()) {
				r_slots[s] = light_instance;
				break;
			}
		}
	}
}

void TemporalShadows::assign_tiers(const SlotCandidate *p_candidates, uint32_t p_candidate_count, const uint32_t *p_tier_slot_counts, uint32_t p_tier_count, RID *r_slots) {
	LocalVector<SlotCandidate> remaining;
	remaining.resize(p_candidate_count);
	for (uint32_t i = 0; i < p_candidate_count; i++) {
		remaining[i] = p_candidates[i];
	}

	RID *tier_slots = r_slots;
	for (uint32_t tier = 0; tier < p_tier_count; tier++) {
		const uint32_t slot_count = p_tier_slot_counts[tier];
		assign_slots(remaining.ptr(), remaining.size(), tier_slots, slot_count);

		// The lights placed in this tier don't compete for the next ones.
		for (uint32_t i = 0; i < remaining.size();) {
			bool placed = false;
			for (uint32_t s = 0; s < slot_count && !placed; s++) {
				placed = tier_slots[s] == remaining[i].light_instance;
			}
			if (placed) {
				remaining.remove_at(i);
			} else {
				i++;
			}
		}
		tier_slots += slot_count;
	}
}

TemporalShadows::TemporalShadows(uint32_t p_max_directional_lights) {
	max_directional_lights = p_max_directional_lights;
}

TemporalShadows::~TemporalShadows() {
	if (blue_noise_texture.is_valid()) {
		RD::get_singleton()->free_rid(blue_noise_texture);
	}
	if (shader_version.is_valid()) {
		shader.version_free(shader_version);
	}
}

RID TemporalShadows::get_blue_noise_texture() {
	if (blue_noise_texture.is_valid()) {
		return blue_noise_texture;
	}
	RD::TextureFormat tf;
	tf.format = RD::DATA_FORMAT_R8G8_UNORM;
	tf.width = TEMPORAL_SHADOWS_BLUE_NOISE_SIZE;
	tf.height = TEMPORAL_SHADOWS_BLUE_NOISE_SIZE;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
	Vector<uint8_t> blue_noise;
	blue_noise.resize(sizeof(temporal_shadows_blue_noise));
	memcpy(blue_noise.ptrw(), temporal_shadows_blue_noise, sizeof(temporal_shadows_blue_noise));
	blue_noise_texture = RD::get_singleton()->texture_create(tf, RD::TextureView(), Vector<Vector<uint8_t>>{ blue_noise });
	return blue_noise_texture;
}

void TemporalShadows::_ensure_shader() {
	if (shader_version.is_valid()) {
		return;
	}

	String defines = "\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS " + itos(max_directional_lights) + "\n";
#ifdef REAL_T_IS_DOUBLE
	// The scene data layout must match the one the scene shaders use.
	defines += "\n#define USE_DOUBLE_PRECISION\n";
#endif

	Vector<String> modes;
	modes.push_back("\n#define MODE_DEPTH\n");
	modes.push_back("\n#define MODE_MASK\n");
	modes.push_back("\n#define MODE_RESOLVE\n");
	modes.push_back("\n#define MODE_MOMENTS_H\n");
	modes.push_back("\n#define MODE_MOMENTS_V\n");
	shader.initialize(modes, defines);
	shader_version = shader.version_create();

	// The mask pipelines depend on the shadow filter quality, see _get_mask_pipeline().
	pipelines[MODE_DEPTH] = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(shader_version, MODE_DEPTH));
	for (int i = 0; i < 2; i++) {
		RD::PipelineSpecializationConstant use_penumbra_moments;
		use_penumbra_moments.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
		use_penumbra_moments.constant_id = 0;
		use_penumbra_moments.bool_value = i == 1;
		Vector<RD::PipelineSpecializationConstant> specialization;
		specialization.push_back(use_penumbra_moments);
		resolve_pipelines[i] = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(shader_version, MODE_RESOLVE), specialization);
	}
	pipelines[MODE_MOMENTS_H] = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(shader_version, MODE_MOMENTS_H));
	pipelines[MODE_MOMENTS_V] = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(shader_version, MODE_MOMENTS_V));
}

RID TemporalShadows::_get_mask_pipeline(const ProcessParams &p_params) {
	// Like the scene shaders, the sample counts are specialization constants: with them the shadow
	// loops are unrolled, which halves the cost of the mask. Tiers can use different sample counts.
	Vector<RD::PipelineSpecializationConstant> specialization;
	const uint32_t values[] = { p_params.use_directional_soft_shadows, p_params.soft_shadow_samples, p_params.penumbra_shadow_samples, p_params.directional_soft_shadow_samples, p_params.directional_penumbra_shadow_samples };
	for (uint32_t i = 0; i < std_size(values); i++) {
		RD::PipelineSpecializationConstant sc;
		sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
		sc.constant_id = i;
		sc.int_value = values[i];
		specialization.push_back(sc);
	}
	RD::PipelineSpecializationConstant classify_tiles;
	classify_tiles.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
	classify_tiles.constant_id = std_size(values);
	classify_tiles.bool_value = p_params.use_penumbra_moments;
	specialization.push_back(classify_tiles);

	for (const MaskPipeline &mask_pipeline : mask_pipelines) {
		if (mask_pipeline.specialization == specialization) {
			return mask_pipeline.pipeline;
		}
	}

	// A few tiers with a few qualities need few pipelines. More only come from changing the shadow quality
	// at runtime, so start over then.
	if (mask_pipelines.size() >= MAX_TIERS * 2) {
		for (const MaskPipeline &mask_pipeline : mask_pipelines) {
			RD::get_singleton()->free_rid(mask_pipeline.pipeline);
		}
		mask_pipelines.clear();
	}
	MaskPipeline mask_pipeline;
	mask_pipeline.specialization = specialization;
	mask_pipeline.pipeline = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(shader_version, MODE_MASK), specialization);
	mask_pipelines.push_back(mask_pipeline);
	return mask_pipeline.pipeline;
}

StringName TemporalShadows::get_tier_scope(uint32_t p_tier) {
	static const StringName scopes[MAX_TIERS] = {
		SNAME("rb_temporal_shadows_tier0"),
		SNAME("rb_temporal_shadows_tier1"),
		SNAME("rb_temporal_shadows_tier2"),
		SNAME("rb_temporal_shadows_tier3"),
	};
	ERR_FAIL_UNSIGNED_INDEX_V(p_tier, MAX_TIERS, StringName());
	return scopes[p_tier];
}

Size2i TemporalShadows::get_tier_size(uint32_t p_divisor, const Size2i &p_screen_size) {
	const int divisor = MAX(p_divisor, 1u);
	return (p_screen_size + Size2i(divisor - 1, divisor - 1)) / divisor;
}

Rect2i TemporalShadows::get_tier_rect(uint32_t p_divisor, const Rect2i &p_screen_rect) {
	// Screen rects never have negative coordinates, so the division rounds down.
	const int divisor = MAX(p_divisor, 1u);
	const Point2i begin = p_screen_rect.position / divisor;
	const Point2i end = (p_screen_rect.get_end() + Point2i(divisor - 1, divisor - 1)) / divisor;
	return Rect2i(begin, end - begin);
}

bool TemporalShadows::ensure_buffers(Ref<RenderSceneBuffersRD> p_render_buffers, uint32_t p_tier, uint32_t p_divisor, uint32_t p_slot_capacity, bool p_use_penumbra_moments) {
	ERR_FAIL_COND_V(p_render_buffers.is_null(), false);
	const uint32_t view_count = p_render_buffers->get_view_count();
	const StringName scope = get_tier_scope(p_tier);
	const Size2i size = get_tier_size(p_divisor, p_render_buffers->get_internal_size());

	if (p_render_buffers->has_texture(scope, RB_TEMPORAL_SHADOWS_HISTORY0)) {
		// The render buffers free these textures on resize, so only the slot capacity and the tier's resolution
		// can differ.
		const RD::TextureFormat format = p_render_buffers->get_texture_format(scope, RB_TEMPORAL_SHADOWS_HISTORY0);
		if (format.array_layers == p_slot_capacity * view_count && int(format.width) == size.width && int(format.height) == size.height && p_render_buffers->has_texture(scope, RB_TEMPORAL_SHADOWS_MOMENTS) == p_use_penumbra_moments) {
			return false;
		}
		p_render_buffers->clear_context(scope);
	}

	RD::TextureFormat tf;
	tf.width = size.width;
	tf.height = size.height;
	tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;

	// Noisy shadow of the light being processed, one layer per view.
	tf.format = RD::DATA_FORMAT_R16G16_SFLOAT;
	tf.array_layers = view_count;
	p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_MASK, tf);

	// Accumulated shadow and history length, one layer per slot and view.
	tf.array_layers = p_slot_capacity * view_count;
	p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_HISTORY0, tf);
	p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_HISTORY1, tf);

	// Linear depth, to detect disocclusions.
	tf.format = RD::DATA_FORMAT_R32_SFLOAT;
	tf.array_layers = view_count;
	p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_DEPTH0, tf);
	p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_DEPTH1, tf);

	if (p_use_penumbra_moments) {
		// Moments of the light being processed, along rows and then around each pixel, one layer per view.
		tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_MOMENTS_H, tf);
		tf.format = RD::DATA_FORMAT_R16G16_SFLOAT;
		p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_MOMENTS, tf);
	}

	// Whether the shadow of the light being processed varies over each tile of 8x8 texels, one layer per view.
	tf.format = RD::DATA_FORMAT_R32_UINT;
	tf.width = (size.width + 7) / 8;
	tf.height = (size.height + 7) / 8;
	p_render_buffers->create_texture_from_format(scope, RB_TEMPORAL_SHADOWS_TILES, tf);

	return true;
}

RID TemporalShadows::get_linear_depth_texture(Ref<RenderSceneBuffersRD> p_render_buffers, uint32_t p_tier, uint32_t p_history_index) const {
	ERR_FAIL_COND_V(p_render_buffers.is_null(), RID());
	const StringName name = p_history_index ? RB_TEMPORAL_SHADOWS_DEPTH1 : RB_TEMPORAL_SHADOWS_DEPTH0;
	if (!p_render_buffers->has_texture(get_tier_scope(p_tier), name)) {
		return RID();
	}
	return p_render_buffers->get_texture(get_tier_scope(p_tier), name);
}

uint32_t TemporalShadows::get_resolve_uniform_buffer_size() {
	return sizeof(ResolveUniformBuffer);
}

RID TemporalShadows::get_history_texture(Ref<RenderSceneBuffersRD> p_render_buffers, uint32_t p_tier, uint32_t p_history_index) const {
	ERR_FAIL_COND_V(p_render_buffers.is_null(), RID());
	const StringName name = p_history_index ? RB_TEMPORAL_SHADOWS_HISTORY1 : RB_TEMPORAL_SHADOWS_HISTORY0;
	if (!p_render_buffers->has_texture(get_tier_scope(p_tier), name)) {
		return RID();
	}
	return p_render_buffers->get_texture(get_tier_scope(p_tier), name);
}

void TemporalShadows::process(Ref<RenderSceneBuffersRD> p_render_buffers, const ProcessParams &p_params) {
	ERR_FAIL_COND(p_render_buffers.is_null());
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);
	RD *rd = RD::get_singleton();

	_ensure_shader();
	const RID mask_pipeline = _get_mask_pipeline(p_params);

	const Size2i screen_size = p_render_buffers->get_internal_size();
	// Everything below is in texels of the tier's buffers, except screen_size.
	const Size2i size = get_tier_size(p_params.divisor, screen_size);
	const uint32_t view_count = p_render_buffers->get_view_count();

	RID mask = p_render_buffers->get_texture(get_tier_scope(p_params.tier), RB_TEMPORAL_SHADOWS_MASK);
	// Without the penumbra moments, the resolve doesn't read them, but its uniform set still needs a texture.
	RID moments_h;
	RID moments = mask;
	if (p_params.use_penumbra_moments) {
		moments_h = p_render_buffers->get_texture(get_tier_scope(p_params.tier), RB_TEMPORAL_SHADOWS_MOMENTS_H);
		moments = p_render_buffers->get_texture(get_tier_scope(p_params.tier), RB_TEMPORAL_SHADOWS_MOMENTS);
	}
	RID tiles = p_render_buffers->get_texture(get_tier_scope(p_params.tier), RB_TEMPORAL_SHADOWS_TILES);
	RID history = get_history_texture(p_render_buffers, p_params.tier, p_params.history_index);
	RID prev_history = get_history_texture(p_render_buffers, p_params.tier, 1 - p_params.history_index);
	RID linear_depth = get_linear_depth_texture(p_render_buffers, p_params.tier, p_params.history_index);
	RID prev_linear_depth = get_linear_depth_texture(p_render_buffers, p_params.tier, 1 - p_params.history_index);

	RID nearest_sampler_rd = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID linear_sampler_rd = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RID depth_shader = shader.version_get_shader(shader_version, MODE_DEPTH);
	RID mask_shader = shader.version_get_shader(shader_version, MODE_MASK);
	RID resolve_shader = shader.version_get_shader(shader_version, MODE_RESOLVE);
	RID moments_h_shader = shader.version_get_shader(shader_version, MODE_MOMENTS_H);
	RID moments_v_shader = shader.version_get_shader(shader_version, MODE_MOMENTS_V);
	ERR_FAIL_COND(depth_shader.is_null() || mask_shader.is_null() || resolve_shader.is_null() || moments_h_shader.is_null() || moments_v_shader.is_null());

	RD::Uniform u_scene_data(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p_params.scene_uniform_buffer);
	RD::Uniform u_nearest_sampler(RD::UNIFORM_TYPE_SAMPLER, 1, nearest_sampler_rd);
	RD::Uniform u_resolve_data(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 10, p_params.resolve_uniform_buffer);

	{
		ResolveUniformBuffer resolve_data = {};
		MaterialStorage::store_transform(p_params.view_to_prev_view, resolve_data.view_to_prev_view);
		MaterialStorage::store_transform(p_params.view_to_prev_view.affine_inverse(), resolve_data.prev_view_to_view);
		resolve_data.max_history_length = get_history_length(HISTORY_TIME, p_params.time_step);
		resolve_data.max_history_length_moving = get_history_length(HISTORY_TIME_MOVING, p_params.time_step);
		resolve_data.max_history_length_shadow_moved = get_history_length(HISTORY_TIME_SHADOW_MOVED, p_params.time_step);
		for (uint32_t i = 0; i < p_params.slot_count; i++) {
			const Slot &slot = p_params.slots[i];
			for (int j = 0; j < 4; j++) {
				resolve_data.light_position[slot.index][j] = slot.light_position[j];
				resolve_data.prev_light_position[slot.index][j] = slot.prev_light_position[j];
			}
			resolve_data.light_size[slot.index][0] = slot.penumbra_light_size;
			resolve_data.light_size[slot.index][1] = slot.light_type == LIGHT_TYPE_DIRECTIONAL ? 1.0 : 0.0;
			for (int j = 2; j < 4; j++) {
				resolve_data.light_size[slot.index][j] = 0.0;
			}
		}
		rd->buffer_update(p_params.resolve_uniform_buffer, 0, sizeof(ResolveUniformBuffer), &resolve_data);
	}

	for (uint32_t v = 0; v < view_count; v++) {
		RD::Uniform u_depth_buffer(RD::UNIFORM_TYPE_TEXTURE, 2, p_render_buffers->get_depth_texture(v));

		PushConstant base = {};
		base.screen_size[0] = screen_size.width;
		base.screen_size[1] = screen_size.height;
		base.view = v;
		base.scale = p_params.divisor;

		RD::ComputeListID compute_list = rd->compute_list_begin();

		{
			// Linear depth of this frame, which the next frame uses to detect disocclusions.
			PushConstant push_constant = base;
			push_constant.rect_size[0] = size.width;
			push_constant.rect_size[1] = size.height;

			push_constant.write_probe = p_params.write_probe && v == 0 && can_write_probe(size);

			RD::Uniform u_linear_depth(RD::UNIFORM_TYPE_IMAGE, 3, linear_depth);
			RD::Uniform u_probe(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, p_params.probe_buffer);
			rd->compute_list_bind_compute_pipeline(compute_list, pipelines[MODE_DEPTH]);
			rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(depth_shader, 0, u_scene_data, u_nearest_sampler, u_depth_buffer, u_linear_depth, u_probe), 0);
			rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(PushConstant));
			rd->compute_list_dispatch_threads(compute_list, size.width, size.height, 1);
			rd->compute_list_add_barrier(compute_list);
		}

		for (uint32_t i = 0; i < p_params.slot_count; i++) {
			const Slot &slot = p_params.slots[i];
			const Rect2i rect = get_tier_rect(p_params.divisor, slot.rect);
			if (rect.size.width <= 0 || rect.size.height <= 0) {
				continue;
			}

			PushConstant slot_base = base;
			slot_base.rect_offset[0] = rect.position.x;
			slot_base.rect_offset[1] = rect.position.y;
			slot_base.rect_size[0] = rect.size.width;
			slot_base.rect_size[1] = rect.size.height;
			slot_base.layer = slot.index * view_count + v;

			{
				MaskPushConstant push_constant = {};
				push_constant.base = slot_base;
				push_constant.light_type = slot.light_type;
				push_constant.light_index = slot.light_index;
				push_constant.frame = p_params.frame;

				RD::Uniform u_shadow_sampler(RD::UNIFORM_TYPE_SAMPLER, 3, p_params.shadow_sampler);
				RD::Uniform u_linear_sampler(RD::UNIFORM_TYPE_SAMPLER, 4, linear_sampler_rd);
				RD::Uniform u_shadow_atlas(RD::UNIFORM_TYPE_TEXTURE, 5, p_params.shadow_atlas);
				RD::Uniform u_directional_shadow_atlas(RD::UNIFORM_TYPE_TEXTURE, 6, p_params.directional_shadow_atlas);
				RD::Uniform u_omni_lights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7, p_params.omni_light_buffer);
				RD::Uniform u_spot_lights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8, p_params.spot_light_buffer);
				RD::Uniform u_area_lights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, p_params.area_light_buffer);
				RD::Uniform u_directional_lights(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 10, p_params.directional_light_buffer);
				RD::Uniform u_normal_roughness(RD::UNIFORM_TYPE_TEXTURE, 11, p_params.normal_roughness[v]);
				RD::Uniform u_mask(RD::UNIFORM_TYPE_IMAGE, 12, mask);
				RD::Uniform u_tiles(RD::UNIFORM_TYPE_IMAGE, 13, tiles);
				RD::Uniform u_blue_noise(RD::UNIFORM_TYPE_TEXTURE, 14, get_blue_noise_texture());

				rd->compute_list_bind_compute_pipeline(compute_list, mask_pipeline);
				rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(mask_shader, 0, u_scene_data, u_nearest_sampler, u_depth_buffer, u_shadow_sampler, u_linear_sampler, u_shadow_atlas, u_directional_shadow_atlas, u_omni_lights, u_spot_lights, u_area_lights, u_directional_lights, u_normal_roughness, u_mask, u_tiles, u_blue_noise), 0);
				rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(MaskPushConstant));
				rd->compute_list_dispatch_threads(compute_list, rect.size.width, rect.size.height, 1);
				rd->compute_list_add_barrier(compute_list);
			}

			ResolvePushConstant push_constant = {};
			push_constant.base = slot_base;
			const Rect2i prev_rect = get_tier_rect(p_params.divisor, slot.prev_rect);
			push_constant.prev_rect[0] = prev_rect.position.x;
			push_constant.prev_rect[1] = prev_rect.position.y;
			push_constant.prev_rect[2] = prev_rect.size.width;
			push_constant.prev_rect[3] = prev_rect.size.height;
			push_constant.slot = slot.index;
			push_constant.multiview = view_count > 1;
			push_constant.flags = slot.reset ? RESOLVE_FLAG_RESET : 0;
			if (!slot.reset && !slot.light_position.is_equal_approx(slot.prev_light_position)) {
				push_constant.flags |= RESOLVE_FLAG_LIGHT_MOVED;
			}
			if (!p_params.use_shadow_motion_vectors) {
				push_constant.flags |= RESOLVE_FLAG_NO_SHADOW_MOTION;
			}

			RD::Uniform u_linear_depth(RD::UNIFORM_TYPE_TEXTURE, 4, linear_depth);
			RD::Uniform u_normal_roughness(RD::UNIFORM_TYPE_TEXTURE, 6, p_params.normal_roughness[v]);
			RD::Uniform u_tiles(RD::UNIFORM_TYPE_TEXTURE, 12, tiles);

			if (p_params.use_penumbra_moments) {
				// Moments along the rows, then along the columns.
				RD::Uniform u_mask(RD::UNIFORM_TYPE_TEXTURE, 3, mask);
				RD::Uniform u_moments_h(RD::UNIFORM_TYPE_IMAGE, 11, moments_h);
				rd->compute_list_bind_compute_pipeline(compute_list, pipelines[MODE_MOMENTS_H]);
				rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(moments_h_shader, 0, u_scene_data, u_nearest_sampler, u_depth_buffer, u_mask, u_linear_depth, u_resolve_data, u_moments_h, u_tiles), 0);
				rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ResolvePushConstant));
				rd->compute_list_dispatch_threads(compute_list, rect.size.width, rect.size.height, 1);
				rd->compute_list_add_barrier(compute_list);

				RD::Uniform u_moments_h_texture(RD::UNIFORM_TYPE_TEXTURE, 3, moments_h);
				RD::Uniform u_moments(RD::UNIFORM_TYPE_IMAGE, 11, moments);
				rd->compute_list_bind_compute_pipeline(compute_list, pipelines[MODE_MOMENTS_V]);
				rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(moments_v_shader, 0, u_scene_data, u_nearest_sampler, u_depth_buffer, u_moments_h_texture, u_linear_depth, u_resolve_data, u_moments, u_tiles), 0);
				rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ResolvePushConstant));
				rd->compute_list_dispatch_threads(compute_list, rect.size.width, rect.size.height, 1);
				rd->compute_list_add_barrier(compute_list);
			}

			{
				RD::Uniform u_mask(RD::UNIFORM_TYPE_TEXTURE, 3, mask);
				RD::Uniform u_prev_linear_depth(RD::UNIFORM_TYPE_TEXTURE, 5, prev_linear_depth);
				RD::Uniform u_velocity(RD::UNIFORM_TYPE_TEXTURE, 7, p_render_buffers->get_velocity_buffer(false, v));
				RD::Uniform u_prev_history(RD::UNIFORM_TYPE_TEXTURE, 8, prev_history);
				RD::Uniform u_history(RD::UNIFORM_TYPE_IMAGE, 9, history);
				RD::Uniform u_moments(RD::UNIFORM_TYPE_TEXTURE, 11, moments);

				rd->compute_list_bind_compute_pipeline(compute_list, resolve_pipelines[p_params.use_penumbra_moments]);
				rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(resolve_shader, 0, u_scene_data, u_nearest_sampler, u_depth_buffer, u_mask, u_linear_depth, u_prev_linear_depth, u_normal_roughness, u_velocity, u_prev_history, u_history, u_resolve_data, u_moments, u_tiles), 0);
				rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ResolvePushConstant));
				rd->compute_list_dispatch_threads(compute_list, rect.size.width, rect.size.height, 1);
				rd->compute_list_add_barrier(compute_list);
			}
		}

		rd->compute_list_end();
	}
}

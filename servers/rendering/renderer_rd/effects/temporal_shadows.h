/**************************************************************************/
/*  temporal_shadows.h                                                    */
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

#pragma once

#include "servers/rendering/renderer_rd/shaders/effects/temporal_shadows.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

#define RB_SCOPE_TEMPORAL_SHADOWS SNAME("rb_temporal_shadows")
#define RB_SCOPE_TEMPORAL_SHADOWS_HALF SNAME("rb_temporal_shadows_half")

namespace RendererRD {

// Accumulates the soft shadows of a few lights over frames to hide the noise of their filtering.
// Each frame, the shadow of every slotted light is evaluated into a mask from the depth pre-pass, then
// blended into that light's history, reprojected with the motion vectors.
// The lights that cover the most of the screen are accumulated at full resolution, and the next ones
// at half resolution, which costs about a quarter as much.
class TemporalShadows {
public:
	enum Tier {
		TIER_FULL_RESOLUTION,
		TIER_HALF_RESOLUTION,
		TIER_MAX,
	};

	// The most slots one tier can have.
	static constexpr uint32_t MAX_SLOTS = MAX(RenderDataRD::MAX_TEMPORAL_SHADOW_FULL_RESOLUTION_SLOTS, RenderDataRD::MAX_TEMPORAL_SHADOW_HALF_RESOLUTION_SLOTS);

	enum LightType {
		LIGHT_TYPE_DIRECTIONAL,
		LIGHT_TYPE_OMNI,
		LIGHT_TYPE_SPOT,
		LIGHT_TYPE_AREA,
	};

	struct SlotCandidate {
		RID light_instance;
		float score = 0.0;
	};

	// The depth pass also samples the visible surfaces on a grid of PROBE_WIDTH by PROBE_HEIGHT points of the
	// first view, as view-space positions with w = 1, or w = 0 for the sky. Reading them back tells how much
	// light each light casts on what is on screen.
	static constexpr uint32_t PROBE_WIDTH = 64;
	static constexpr uint32_t PROBE_HEIGHT = 36;
	static uint32_t get_probe_buffer_size();
	// Whether process() writes the probe points for a screen of p_screen_size pixels.
	static bool is_probe_written(const Size2i &p_screen_size);

	// Where a positional light reaches, to evaluate its attenuation like the scene shaders do.
	struct LightReach {
		Vector3 position;
		Vector3 direction; // The direction the light faces, for spot and area lights.
		float range = 0.0;
		float attenuation = 1.0; // The decay exponent of the distance attenuation.
		float cos_cone = -1.0; // Spot lights only light points within this cone.
		float cone_attenuation = 1.0;
		bool front_only = false; // Area lights only light points in front of them.
	};
	// The mean attenuation of p_light over the points it reaches, and how many points that is.
	static float get_mean_attenuation(const LightReach &p_light, const Vector3 *p_points, uint32_t p_point_count, uint32_t &r_reached);

	// The score of a light whose shadow covers p_coverage of the screen (0 to 1) and that is p_brightness
	// bright, where the brightest light of its kind is p_max_brightness bright. Coverage alone can't rank
	// lights that cover the whole screen, and the dithering of a dim light's shadow is less visible.
	static float get_score(float p_coverage, float p_brightness, float p_max_brightness);

	// Assigns the candidates with the highest scores to slots, keeping lights in the slots they already have.
	// The score of a light that already has a slot is multiplied by p_hysteresis, so slots don't flicker
	// between lights with similar scores.
	static void assign_slots(const SlotCandidate *p_candidates, uint32_t p_candidate_count, RID *r_slots, uint32_t p_slot_count, float p_hysteresis = 1.5f);

	struct Slot {
		uint32_t index = 0; // Slot index within its tier, which selects the history layer.
		LightType light_type = LIGHT_TYPE_DIRECTIONAL;
		uint32_t light_index = 0; // Index in the light buffer of this type.
		Rect2i rect;
		Rect2i prev_rect;
		bool reset = false;
		// In the current view space. For directional lights, w is 0 and xyz is the direction to the light.
		Vector4 light_position;
		Vector4 prev_light_position;
	};

	struct ProcessParams {
		RID scene_uniform_buffer;
		RID resolve_uniform_buffer; // Created with get_resolve_uniform_buffer_size(), one per viewport.
		RID shadow_sampler;
		RID shadow_atlas;
		RID directional_shadow_atlas;
		RID omni_light_buffer;
		RID spot_light_buffer;
		RID area_light_buffer;
		RID directional_light_buffer;
		RID probe_buffer; // Created with get_probe_buffer_size(), one per viewport.

		RID normal_roughness[RendererSceneRender::MAX_RENDER_VIEWS]; // One per view.
		Transform3D view_to_prev_view; // From the current to the previous camera space.

		Tier tier = TIER_FULL_RESOLUTION;
		const Slot *slots = nullptr;
		uint32_t slot_count = 0;
		uint32_t history_index = 0; // History written this frame, the other one is last frame's.
		uint32_t frame = 0;

		bool use_directional_soft_shadows = false;
		uint32_t soft_shadow_samples = 0;
		uint32_t penumbra_shadow_samples = 0;
		uint32_t directional_soft_shadow_samples = 0;
		uint32_t directional_penumbra_shadow_samples = 0;
	};

	TemporalShadows(uint32_t p_max_directional_lights);
	~TemporalShadows();

	// Allocates the buffers of p_tier for p_slot_capacity slots. Returns true if they were (re)allocated,
	// which leaves the history undefined.
	bool ensure_buffers(Ref<RenderSceneBuffersRD> p_render_buffers, Tier p_tier, uint32_t p_slot_capacity);
	void process(Ref<RenderSceneBuffersRD> p_render_buffers, const ProcessParams &p_params);

	static uint32_t get_resolve_uniform_buffer_size();
	// The size of the buffers of p_tier for a screen of p_screen_size pixels, and the rect of them that
	// covers p_screen_rect.
	static Size2i get_tier_size(Tier p_tier, const Size2i &p_screen_size);
	static Rect2i get_tier_rect(Tier p_tier, const Rect2i &p_screen_rect);

	// The accumulated shadows of p_tier written in the history with p_history_index, one layer per slot and
	// view. Returns an invalid RID if the buffers aren't allocated.
	RID get_history_texture(Ref<RenderSceneBuffersRD> p_render_buffers, Tier p_tier, uint32_t p_history_index) const;
	// The linear depth the history of p_tier with p_history_index was accumulated for, one layer per view.
	RID get_linear_depth_texture(Ref<RenderSceneBuffersRD> p_render_buffers, Tier p_tier, uint32_t p_history_index) const;

private:
	enum Mode {
		MODE_DEPTH,
		MODE_MASK,
		MODE_RESOLVE,
		MODE_MAX,
	};

	struct PushConstant {
		int32_t rect_offset[2];
		int32_t rect_size[2];
		int32_t screen_size[2];
		uint32_t view;
		uint32_t layer;
		uint32_t scale; // Screen pixels per texel of the tier's buffers, along each axis.
		uint32_t write_probe; // Whether the depth pass writes the probe points.
		uint32_t pad[2];
	};

	struct MaskPushConstant {
		PushConstant base;
		uint32_t light_type;
		uint32_t light_index;
		uint32_t frame;
		uint32_t pad;
	};

	struct ResolvePushConstant {
		PushConstant base;
		int32_t prev_rect[4];
		uint32_t flags;
		uint32_t slot;
		uint32_t multiview;
		uint32_t pad;
	};

	struct ResolveUniformBuffer {
		float view_to_prev_view[16];
		float prev_view_to_view[16];
		float light_position[MAX_SLOTS][4];
		float prev_light_position[MAX_SLOTS][4];
	};

	enum ResolveFlags {
		RESOLVE_FLAG_RESET = 1 << 0,
		RESOLVE_FLAG_LIGHT_MOVED = 1 << 1,
	};

	uint32_t max_directional_lights = 0;
	TemporalShadowsShaderRD shader;
	RID shader_version;
	RID pipelines[MODE_MAX];
	// The shadow filter quality the mask pipeline was created for.
	Vector<RD::PipelineSpecializationConstant> mask_specialization;

	// Compiles the shaders the first time they're needed, so projects that don't use temporal shadows don't pay for it.
	void _ensure_shader();
	void _update_mask_pipeline(const ProcessParams &p_params);
};

} // namespace RendererRD

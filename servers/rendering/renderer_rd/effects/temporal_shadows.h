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

namespace RendererRD {

// Accumulates the soft shadows of a few lights over frames to hide the noise of their filtering.
// Each frame, the shadow of every slotted light is evaluated into a mask from the depth pre-pass, then
// blended into that light's history, reprojected with the motion vectors.
// The slots are split in tiers: the best-ranked lights fill the first tier, the next ones the second,
// and so on. Each tier accumulates at its own resolution, as a reduced resolution costs much less.
class TemporalShadows {
public:
	static constexpr uint32_t MAX_TIERS = RenderDataRD::MAX_TEMPORAL_SHADOW_TIERS;
	// The most slots one tier can have. The shader sizes its arrays with the same value.
	static constexpr uint32_t MAX_SLOTS = 16;
	static_assert(MAX_SLOTS == 16, "Update MAX_SLOTS in temporal_shadows.glsl too.");
	static_assert(MAX_TIERS == 4, "Update the tier arrays of scene_forward_clustered_inc.glsl and the slot codes too.");

	// How many shadow samples a tier takes per pixel each frame, relative to the scene shaders. The
	// accumulation hides the extra noise of fewer samples, at the cost of more frames to converge.
	enum SampleQuality {
		SAMPLE_QUALITY_PROJECT, // The soft shadow filter quality of the project.
		SAMPLE_QUALITY_REDUCED, // One quality level lower, but no lower than Soft Very Low.
		SAMPLE_QUALITY_MINIMUM, // Soft Very Low.
		SAMPLE_QUALITY_MAX,
	};

	struct TierConfig {
		uint32_t divisor = 1; // Screen pixels per texel along each axis: 1, 2 or 4.
		uint32_t slot_count = 0;
		SampleQuality sample_quality = SAMPLE_QUALITY_PROJECT;
		// Measures the spread of the shadow over the penumbra around each pixel instead of a 5x5 neighborhood,
		// like NVIDIA's shadow denoiser. It follows moving shadows more closely and hides the noise of the
		// first frames better, but its two extra passes cost about as much as the rest for each light.
		bool use_penumbra_moments = false;
	};

	// The soft shadow filter quality a tier with p_sample_quality uses when the project uses p_project_quality.
	// It's never higher than the project's, and Hard stays Hard, as it has no noise to accumulate.
	static RSE::ShadowQuality get_tier_shadow_quality(RSE::ShadowQuality p_project_quality, SampleQuality p_sample_quality);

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
	// Whether a tier with p_texel_count texels has a texel at the center of every probe cell.
	static bool can_write_probe(const Size2i &p_texel_count);
	// Only frames that accumulate a light write the probe, so a probe in which no light reaches anything
	// would keep every light out for good. Past this many frames, it no longer ranks the lights.
	static constexpr uint64_t PROBE_MAX_AGE = 8;
	// Whether the probe written in frame p_probe_frame still ranks the lights in frame p_frame.
	static bool is_probe_current(uint64_t p_frame, uint64_t p_probe_frame);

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
	// Assigns the candidates to the slots of p_tier_count tiers with p_tier_slot_counts slots each, laid out one
	// tier after the other in r_slots: the best-ranked candidates fill the first tier, the next ones the
	// second, and so on, with the hysteresis of assign_slots() within each tier.
	static void assign_tiers(const SlotCandidate *p_candidates, uint32_t p_candidate_count, const uint32_t *p_tier_slot_counts, uint32_t p_tier_count, RID *r_slots);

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
		// Sizes the penumbra: the size of a positional light, or the tangent of a directional light's angular
		// radius. 0 for lights without a penumbra, whose shadows only use filtering.
		float penumbra_light_size = 0.0;
	};

	struct ProcessParams {
		RID scene_uniform_buffer;
		RID resolve_uniform_buffer; // Created with get_resolve_uniform_buffer_size(), one per viewport and tier.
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

		uint32_t tier = 0; // Selects the tier's buffers.
		uint32_t divisor = 1; // The tier's resolution divisor.
		bool use_penumbra_moments = false;
		bool write_probe = false; // Whether this tier's depth pass writes the probe points.
		const Slot *slots = nullptr;
		uint32_t slot_count = 0;
		uint32_t history_index = 0; // History written this frame, the other one is last frame's.
		float time_step = 0.0; // Seconds since the previous frame.
		// Whether to follow shadows that move with their caster or light, see the resolve.
		bool use_shadow_motion_vectors = true;
		uint32_t frame = 0;

		bool use_directional_soft_shadows = false;
		uint32_t soft_shadow_samples = 0;
		uint32_t penumbra_shadow_samples = 0;
		uint32_t directional_soft_shadow_samples = 0;
		uint32_t directional_penumbra_shadow_samples = 0;
	};

	// 64x64 blue noise in two channels, see temporal_shadows_blue_noise.h. The scene shaders use it too.
	RID get_blue_noise_texture();

	TemporalShadows(uint32_t p_max_directional_lights);
	~TemporalShadows();

	// How long the history of a pixel lasts, in seconds: while still, while moving, and while following the
	// motion of a shadow. These are 32, 16 and 8 frames at 60 FPS. Shorter times follow changes faster, longer
	// times hide more noise.
	static constexpr float HISTORY_TIME = 32.0 / 60.0;
	static constexpr float HISTORY_TIME_MOVING = 16.0 / 60.0;
	static constexpr float HISTORY_TIME_SHADOW_MOVED = 8.0 / 60.0;
	// The history length that lasts p_time seconds at frames of p_time_step seconds, within the range the
	// accumulation supports.
	static float get_history_length(float p_time, float p_time_step);

	// The render buffers scope of the buffers of tier p_tier.
	static StringName get_tier_scope(uint32_t p_tier);

	// Allocates the buffers of tier p_tier, with a resolution divisor of p_divisor, for p_slot_capacity slots,
	// and those of the penumbra moments if the tier uses them.
	// Returns true if they were (re)allocated, which leaves the history undefined.
	bool ensure_buffers(Ref<RenderSceneBuffersRD> p_render_buffers, uint32_t p_tier, uint32_t p_divisor, uint32_t p_slot_capacity, bool p_use_penumbra_moments);
	void process(Ref<RenderSceneBuffersRD> p_render_buffers, const ProcessParams &p_params);

	static uint32_t get_resolve_uniform_buffer_size();
	// The size of the buffers of a tier with a resolution divisor of p_divisor for a screen of p_screen_size
	// pixels, and the rect of them that covers p_screen_rect.
	static Size2i get_tier_size(uint32_t p_divisor, const Size2i &p_screen_size);
	static Rect2i get_tier_rect(uint32_t p_divisor, const Rect2i &p_screen_rect);

	// The accumulated shadows of tier p_tier written in the history with p_history_index, one layer per slot
	// and view. Returns an invalid RID if the buffers aren't allocated.
	RID get_history_texture(Ref<RenderSceneBuffersRD> p_render_buffers, uint32_t p_tier, uint32_t p_history_index) const;
	// The linear depth the history of tier p_tier with p_history_index was accumulated for, one layer per view.
	RID get_linear_depth_texture(Ref<RenderSceneBuffersRD> p_render_buffers, uint32_t p_tier, uint32_t p_history_index) const;

private:
	enum Mode {
		MODE_DEPTH,
		MODE_MASK,
		MODE_RESOLVE,
		MODE_MOMENTS_H,
		MODE_MOMENTS_V,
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
		float max_history_length;
		float max_history_length_moving;
		float max_history_length_shadow_moved;
		float pad;
		float light_size[MAX_SLOTS][4];
	};

	enum ResolveFlags {
		RESOLVE_FLAG_RESET = 1 << 0,
		RESOLVE_FLAG_LIGHT_MOVED = 1 << 1,
		RESOLVE_FLAG_NO_SHADOW_MOTION = 1 << 2,
	};

	uint32_t max_directional_lights = 0;
	TemporalShadowsShaderRD shader;
	RID shader_version;
	RID pipelines[MODE_MAX];
	// The resolve without and with the penumbra moments, see TierConfig::use_penumbra_moments.
	RID resolve_pipelines[2];
	// The mask pipelines, by the sample counts they were created for.
	struct MaskPipeline {
		Vector<RD::PipelineSpecializationConstant> specialization;
		RID pipeline;
	};
	LocalVector<MaskPipeline> mask_pipelines;
	// The mask's per-pixel noise, see temporal_shadows_blue_noise.h.
	RID blue_noise_texture;

	// Compiles the shaders the first time they're needed, so projects that don't use temporal shadows don't pay for it.
	void _ensure_shader();
	RID _get_mask_pipeline(const ProcessParams &p_params);
};

} // namespace RendererRD

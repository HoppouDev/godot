/**************************************************************************/
/*  render_data_rd.h                                                      */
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

#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/rendering_server_types.h"
#include "servers/rendering/storage/render_data.h"

class RenderDataRD : public RenderData {
	GDCLASS(RenderDataRD, RenderData);

public:
	// Access methods to expose data externally
	virtual Ref<RenderSceneBuffers> get_render_scene_buffers() const override { return render_buffers; }
	virtual RenderSceneData *get_render_scene_data() const override { return scene_data; }

	virtual RID get_environment() const override { return environment; }
	virtual RID get_camera_attributes() const override { return camera_attributes; }

	// Members are publicly accessible within the render engine.
	Ref<RenderSceneBuffersRD> render_buffers;
	RenderSceneDataRD *scene_data = nullptr;

	const PagedArray<RenderGeometryInstance *> *instances = nullptr;
	const PagedArray<RID> *lights = nullptr;
	const PagedArray<RID> *reflection_probes = nullptr;
	const PagedArray<RID> *voxel_gi_instances = nullptr;
	const PagedArray<RID> *decals = nullptr;
	const PagedArray<RID> *lightmaps = nullptr;
	const PagedArray<RID> *fog_volumes = nullptr;
	RID environment;
	RID camera_attributes;
	RID compositor;
	RID shadow_atlas;
	RID occluder_debug_tex;
	RID reflection_atlas;
	RID reflection_probe;
	int reflection_probe_pass = 0;

	RID cluster_buffer;
	uint32_t cluster_size = 0;
	uint32_t cluster_max_elements = 0;

	uint32_t directional_light_count = 0;
	bool directional_light_soft_shadows = false;

	/* Temporal shadows */
	// The temporal shadows slots of every tier, in tier order. The renderer stores the light instance of each
	// slot and its code, which update_light_buffers() copies into the light's data. update_light_buffers()
	// stores the light's index in the light buffer of its type, or 0xFFFFFFFF if it wasn't added to it.
	static constexpr uint32_t MAX_TEMPORAL_SHADOW_SLOTS = 32;
	static constexpr uint32_t MAX_TEMPORAL_SHADOW_TIERS = 4;
	RID temporal_shadow_lights[MAX_TEMPORAL_SHADOW_SLOTS];
	uint32_t temporal_shadow_slot_codes[MAX_TEMPORAL_SHADOW_SLOTS] = {};
	uint32_t temporal_shadow_light_indices[MAX_TEMPORAL_SHADOW_SLOTS] = {};

	// The code of a slot tells the scene shaders where its accumulated shadow is: the slot within its tier in
	// bits 0-7, the tier in bits 8-9, and the log2 of the tier's resolution divisor in bits 10-11.
	static uint32_t encode_temporal_shadow_slot(uint32_t p_tier, uint32_t p_tier_slot, uint32_t p_divisor) {
		const uint32_t divisor_shift = p_divisor >= 4 ? 2 : (p_divisor >= 2 ? 1 : 0);
		return p_tier_slot | (p_tier << 8) | (divisor_shift << 10);
	}

	bool lightmap_bicubic_filter = false;

	float window_output_max_value = 1.0;

	RenderingServerTypes::RenderInfo *render_info = nullptr;

	/* Viewport data */
	bool transparent_bg = false;
	Rect2i render_region;

	/* Shadow data */
	const RendererSceneRender::RenderShadowData *render_shadows = nullptr;
	int render_shadow_count = 0;

	LocalVector<int> cube_shadows;
	LocalVector<int> shadows;
	LocalVector<int> directional_shadows;
	LocalVector<int> contact_shadows;

	/* GI info */
	const RendererSceneRender::RenderHDDAGIData *render_hddagi_regions = nullptr;
	int render_hddagi_region_count = 0;
	const RendererSceneRender::RenderHDDAGIUpdateData *hddagi_update_data = nullptr;

	uint32_t voxel_gi_count = 0;
};

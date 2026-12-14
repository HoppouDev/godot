/**************************************************************************/
/*  temporal_shadow_settings.h                                            */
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

#include "core/io/resource.h"
#include "scene/property_list_helper.h"

// The temporal shadows settings of a Viewport, see RenderingServer::viewport_set_temporal_shadow_tier().
class TemporalShadowSettings : public Resource {
	GDCLASS(TemporalShadowSettings, Resource);

public:
	enum Resolution {
		RESOLUTION_FULL,
		RESOLUTION_HALF,
		RESOLUTION_QUARTER,
	};

	enum SampleQuality {
		SAMPLE_QUALITY_PROJECT,
		SAMPLE_QUALITY_REDUCED,
		SAMPLE_QUALITY_MINIMUM,
	};

	static constexpr int MAX_TIERS = 4;
	static constexpr int MAX_TIER_SLOTS = 16;
	static constexpr int MAX_SLOTS = 32;

	struct TierData {
		Resolution resolution = RESOLUTION_FULL;
		int slot_count = 4;
		SampleQuality sample_quality = SAMPLE_QUALITY_PROJECT;
		bool use_penumbra_moments = false;
	};

private:
	Vector<TierData> tiers;
	bool use_shadow_motion_vectors = true;
	bool use_visible_surface_ranking = true;

	static inline PropertyListHelper base_property_helper;
	PropertyListHelper property_helper;

protected:
	static void _bind_methods();
	bool _set(const StringName &p_name, const Variant &p_value) { return property_helper.property_set_value(p_name, p_value); }
	bool _get(const StringName &p_name, Variant &r_ret) const { return property_helper.property_get_value(p_name, r_ret); }
	void _get_property_list(List<PropertyInfo> *p_list) const { property_helper.get_property_list(p_list); }
	bool _property_can_revert(const StringName &p_name) const { return property_helper.property_can_revert(p_name); }
	bool _property_get_revert(const StringName &p_name, Variant &r_property) const { return property_helper.property_get_revert(p_name, r_property); }

public:
	void set_tier_count(int p_count);
	int get_tier_count() const;

	void set_tier_resolution(int p_tier, Resolution p_resolution);
	Resolution get_tier_resolution(int p_tier) const;

	void set_tier_slot_count(int p_tier, int p_slot_count);
	int get_tier_slot_count(int p_tier) const;

	void set_tier_sample_quality(int p_tier, SampleQuality p_sample_quality);
	SampleQuality get_tier_sample_quality(int p_tier) const;

	void set_tier_use_penumbra_moments(int p_tier, bool p_enable);
	bool is_tier_using_penumbra_moments(int p_tier) const;

	void set_use_shadow_motion_vectors(bool p_enable);
	bool is_using_shadow_motion_vectors() const;

	void set_use_visible_surface_ranking(bool p_enable);
	bool is_using_visible_surface_ranking() const;

	// The slots of all the tiers.
	int get_slot_count() const;

	TemporalShadowSettings();
};

VARIANT_ENUM_CAST(TemporalShadowSettings::Resolution);
VARIANT_ENUM_CAST(TemporalShadowSettings::SampleQuality);

/**************************************************************************/
/*  temporal_shadow_settings.cpp                                          */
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

#include "temporal_shadow_settings.h"

#include "core/object/class_db.h"

void TemporalShadowSettings::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_tier_count", "count"), &TemporalShadowSettings::set_tier_count);
	ClassDB::bind_method(D_METHOD("get_tier_count"), &TemporalShadowSettings::get_tier_count);
	ClassDB::bind_method(D_METHOD("set_tier_resolution", "tier", "resolution"), &TemporalShadowSettings::set_tier_resolution);
	ClassDB::bind_method(D_METHOD("get_tier_resolution", "tier"), &TemporalShadowSettings::get_tier_resolution);
	ClassDB::bind_method(D_METHOD("set_tier_slot_count", "tier", "slot_count"), &TemporalShadowSettings::set_tier_slot_count);
	ClassDB::bind_method(D_METHOD("get_tier_slot_count", "tier"), &TemporalShadowSettings::get_tier_slot_count);
	ClassDB::bind_method(D_METHOD("set_tier_sample_quality", "tier", "sample_quality"), &TemporalShadowSettings::set_tier_sample_quality);
	ClassDB::bind_method(D_METHOD("get_tier_sample_quality", "tier"), &TemporalShadowSettings::get_tier_sample_quality);
	ClassDB::bind_method(D_METHOD("set_tier_use_penumbra_moments", "tier", "enable"), &TemporalShadowSettings::set_tier_use_penumbra_moments);
	ClassDB::bind_method(D_METHOD("is_tier_using_penumbra_moments", "tier"), &TemporalShadowSettings::is_tier_using_penumbra_moments);
	ClassDB::bind_method(D_METHOD("set_use_shadow_motion_vectors", "enable"), &TemporalShadowSettings::set_use_shadow_motion_vectors);
	ClassDB::bind_method(D_METHOD("is_using_shadow_motion_vectors"), &TemporalShadowSettings::is_using_shadow_motion_vectors);
	ClassDB::bind_method(D_METHOD("set_use_visible_surface_ranking", "enable"), &TemporalShadowSettings::set_use_visible_surface_ranking);
	ClassDB::bind_method(D_METHOD("is_using_visible_surface_ranking"), &TemporalShadowSettings::is_using_visible_surface_ranking);
	ClassDB::bind_method(D_METHOD("get_slot_count"), &TemporalShadowSettings::get_slot_count);

	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "use_shadow_motion_vectors"), "set_use_shadow_motion_vectors", "is_using_shadow_motion_vectors");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "use_visible_surface_ranking"), "set_use_visible_surface_ranking", "is_using_visible_surface_ranking");
	ADD_ARRAY_COUNT("Tiers", "tier_count", "set_tier_count", "get_tier_count", "tier_");

	constexpr TierData tier_defaults;
	base_property_helper.set_prefix("tier_");
	base_property_helper.set_array_length_getter(&TemporalShadowSettings::get_tier_count);
	base_property_helper.register_property(PropertyInfo(Variant::INT, "resolution", PROPERTY_HINT_ENUM, "Full,Half,Quarter"), tier_defaults.resolution, &TemporalShadowSettings::set_tier_resolution, &TemporalShadowSettings::get_tier_resolution);
	base_property_helper.register_property(PropertyInfo(Variant::INT, "slot_count", PROPERTY_HINT_RANGE, "0,16,1"), tier_defaults.slot_count, &TemporalShadowSettings::set_tier_slot_count, &TemporalShadowSettings::get_tier_slot_count);
	base_property_helper.register_property(PropertyInfo(Variant::INT, "sample_quality", PROPERTY_HINT_ENUM, "Project,Reduced,Minimum"), tier_defaults.sample_quality, &TemporalShadowSettings::set_tier_sample_quality, &TemporalShadowSettings::get_tier_sample_quality);
	base_property_helper.register_property(PropertyInfo(Variant::BOOL, "use_penumbra_moments"), tier_defaults.use_penumbra_moments, &TemporalShadowSettings::set_tier_use_penumbra_moments, &TemporalShadowSettings::is_tier_using_penumbra_moments);
	PropertyListHelper::register_base_helper(get_class_static(), &base_property_helper);

	BIND_ENUM_CONSTANT(RESOLUTION_FULL);
	BIND_ENUM_CONSTANT(RESOLUTION_HALF);
	BIND_ENUM_CONSTANT(RESOLUTION_QUARTER);

	BIND_ENUM_CONSTANT(SAMPLE_QUALITY_PROJECT);
	BIND_ENUM_CONSTANT(SAMPLE_QUALITY_REDUCED);
	BIND_ENUM_CONSTANT(SAMPLE_QUALITY_MINIMUM);
}

void TemporalShadowSettings::set_tier_count(int p_count) {
	ERR_FAIL_INDEX_MSG(p_count, MAX_TIERS + 1, vformat("Temporal shadows can have at most %d tiers.", MAX_TIERS));
	if (tiers.size() == p_count) {
		return;
	}
	tiers.resize(p_count);
	notify_property_list_changed();
	emit_changed();
}

int TemporalShadowSettings::get_tier_count() const {
	return tiers.size();
}

void TemporalShadowSettings::set_tier_resolution(int p_tier, Resolution p_resolution) {
	ERR_FAIL_INDEX(p_tier, tiers.size());
	ERR_FAIL_INDEX(p_resolution, RESOLUTION_QUARTER + 1);
	if (tiers[p_tier].resolution != p_resolution) {
		tiers.write[p_tier].resolution = p_resolution;
		emit_changed();
	}
}

TemporalShadowSettings::Resolution TemporalShadowSettings::get_tier_resolution(int p_tier) const {
	ERR_FAIL_INDEX_V(p_tier, tiers.size(), RESOLUTION_FULL);
	return tiers[p_tier].resolution;
}

void TemporalShadowSettings::set_tier_slot_count(int p_tier, int p_slot_count) {
	ERR_FAIL_INDEX(p_tier, tiers.size());
	ERR_FAIL_INDEX_MSG(p_slot_count, MAX_TIER_SLOTS + 1, vformat("A tier of temporal shadows can have at most %d slots.", MAX_TIER_SLOTS));
	if (tiers[p_tier].slot_count != p_slot_count) {
		tiers.write[p_tier].slot_count = p_slot_count;
		emit_changed();
	}
}

int TemporalShadowSettings::get_tier_slot_count(int p_tier) const {
	ERR_FAIL_INDEX_V(p_tier, tiers.size(), 0);
	return tiers[p_tier].slot_count;
}

void TemporalShadowSettings::set_tier_sample_quality(int p_tier, SampleQuality p_sample_quality) {
	ERR_FAIL_INDEX(p_tier, tiers.size());
	ERR_FAIL_INDEX(p_sample_quality, SAMPLE_QUALITY_MINIMUM + 1);
	if (tiers[p_tier].sample_quality != p_sample_quality) {
		tiers.write[p_tier].sample_quality = p_sample_quality;
		emit_changed();
	}
}

TemporalShadowSettings::SampleQuality TemporalShadowSettings::get_tier_sample_quality(int p_tier) const {
	ERR_FAIL_INDEX_V(p_tier, tiers.size(), SAMPLE_QUALITY_PROJECT);
	return tiers[p_tier].sample_quality;
}

void TemporalShadowSettings::set_tier_use_penumbra_moments(int p_tier, bool p_enable) {
	ERR_FAIL_INDEX(p_tier, tiers.size());
	if (tiers[p_tier].use_penumbra_moments != p_enable) {
		tiers.write[p_tier].use_penumbra_moments = p_enable;
		emit_changed();
	}
}

bool TemporalShadowSettings::is_tier_using_penumbra_moments(int p_tier) const {
	ERR_FAIL_INDEX_V(p_tier, tiers.size(), false);
	return tiers[p_tier].use_penumbra_moments;
}

void TemporalShadowSettings::set_use_shadow_motion_vectors(bool p_enable) {
	if (use_shadow_motion_vectors != p_enable) {
		use_shadow_motion_vectors = p_enable;
		emit_changed();
	}
}

bool TemporalShadowSettings::is_using_shadow_motion_vectors() const {
	return use_shadow_motion_vectors;
}

void TemporalShadowSettings::set_use_visible_surface_ranking(bool p_enable) {
	if (use_visible_surface_ranking != p_enable) {
		use_visible_surface_ranking = p_enable;
		emit_changed();
	}
}

bool TemporalShadowSettings::is_using_visible_surface_ranking() const {
	return use_visible_surface_ranking;
}

int TemporalShadowSettings::get_slot_count() const {
	int slot_count = 0;
	for (const TierData &tier : tiers) {
		slot_count += tier.slot_count;
	}
	return slot_count;
}

bool TemporalShadowSettings::_property_get_revert(const StringName &p_name, Variant &r_property) const {
	if (!property_helper.property_get_revert(p_name, r_property)) {
		return false;
	}
	// The second default tier, set in the constructor, differs from the defaults of new tiers.
	if (p_name == SNAME("tier_1/resolution")) {
		r_property = RESOLUTION_HALF;
	} else if (p_name == SNAME("tier_1/slot_count")) {
		r_property = 8;
	}
	return true;
}

TemporalShadowSettings::TemporalShadowSettings() {
	property_helper.setup_for_instance(base_property_helper, this);

	// The same tiers as a viewport without settings: 4 lights at full resolution, then 8 at half resolution.
	tiers.resize(2);
	tiers.write[1].resolution = RESOLUTION_HALF;
	tiers.write[1].slot_count = 8;
}

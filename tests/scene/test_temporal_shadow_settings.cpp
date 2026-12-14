/**************************************************************************/
/*  test_temporal_shadow_settings.cpp                                     */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_temporal_shadow_settings)

#ifndef _3D_DISABLED

#include "scene/resources/3d/temporal_shadow_settings.h"

namespace TestTemporalShadowSettings {

TEST_CASE("[TemporalShadowSettings] Defaults match a viewport without settings") {
	Ref<TemporalShadowSettings> settings;
	settings.instantiate();

	CHECK(settings->get_tier_count() == 2);
	CHECK(settings->get_tier_resolution(0) == TemporalShadowSettings::RESOLUTION_FULL);
	CHECK(settings->get_tier_slot_count(0) == 4);
	CHECK(settings->get_tier_resolution(1) == TemporalShadowSettings::RESOLUTION_HALF);
	CHECK(settings->get_tier_slot_count(1) == 8);
	for (int i = 0; i < 2; i++) {
		CHECK(settings->get_tier_sample_quality(i) == TemporalShadowSettings::SAMPLE_QUALITY_PROJECT);
		CHECK_FALSE(settings->is_tier_using_penumbra_moments(i));
	}
	CHECK(settings->is_using_shadow_motion_vectors());
	CHECK(settings->is_using_visible_surface_ranking());
	CHECK(settings->get_slot_count() == 12);

	CHECK_MESSAGE(int(settings->property_get_revert("tier_1/resolution")) == TemporalShadowSettings::RESOLUTION_HALF, "Reverting tier 1 restores the class default.");
	CHECK(int(settings->property_get_revert("tier_1/slot_count")) == 8);
	CHECK(int(settings->property_get_revert("tier_0/slot_count")) == 4);
}

TEST_CASE("[TemporalShadowSettings] Tiers as array properties") {
	Ref<TemporalShadowSettings> settings;
	settings.instantiate();

	settings->set("tier_count", 3);
	CHECK_MESSAGE(settings->get_tier_slot_count(2) == 4, "New tiers start at full resolution with 4 slots.");
	CHECK(settings->get_tier_resolution(2) == TemporalShadowSettings::RESOLUTION_FULL);

	settings->set("tier_2/resolution", TemporalShadowSettings::RESOLUTION_QUARTER);
	settings->set("tier_2/slot_count", 6);
	settings->set("tier_2/sample_quality", TemporalShadowSettings::SAMPLE_QUALITY_MINIMUM);
	settings->set("tier_2/use_penumbra_moments", true);
	CHECK(settings->get_tier_resolution(2) == TemporalShadowSettings::RESOLUTION_QUARTER);
	CHECK(int(settings->get("tier_2/slot_count")) == 6);
	CHECK(settings->get_tier_sample_quality(2) == TemporalShadowSettings::SAMPLE_QUALITY_MINIMUM);
	CHECK(settings->is_tier_using_penumbra_moments(2));
	CHECK(settings->get_slot_count() == 18);

	List<PropertyInfo> properties;
	settings->get_property_list(&properties);
	bool has_tier_properties = false;
	for (const PropertyInfo &property : properties) {
		has_tier_properties = has_tier_properties || property.name == "tier_2/use_penumbra_moments";
	}
	CHECK_MESSAGE(has_tier_properties, "The tiers are listed for the inspector.");

	settings->set_tier_count(1);
	CHECK(settings->get_tier_count() == 1);
	CHECK(settings->get_slot_count() == 4);
}

TEST_CASE("[TemporalShadowSettings] Invalid values are rejected") {
	Ref<TemporalShadowSettings> settings;
	settings.instantiate();

	ERR_PRINT_OFF;
	settings->set_tier_count(TemporalShadowSettings::MAX_TIERS + 1);
	settings->set_tier_slot_count(0, TemporalShadowSettings::MAX_TIER_SLOTS + 1);
	settings->set_tier_slot_count(5, 1);
	settings->set_tier_resolution(0, TemporalShadowSettings::Resolution(3));
	ERR_PRINT_ON;

	CHECK(settings->get_tier_count() == 2);
	CHECK(settings->get_tier_slot_count(0) == 4);
	CHECK(settings->get_tier_resolution(0) == TemporalShadowSettings::RESOLUTION_FULL);
}

} // namespace TestTemporalShadowSettings

#endif // _3D_DISABLED

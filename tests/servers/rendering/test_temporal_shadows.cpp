/**************************************************************************/
/*  test_temporal_shadows.cpp                                             */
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

TEST_FORCE_LINK(test_temporal_shadows)

#ifdef RD_ENABLED

#include "servers/rendering/renderer_rd/effects/temporal_shadows.h"

namespace TestTemporalShadows {

using RendererRD::TemporalShadows;

static RID light(uint64_t p_id) {
	return RID::from_uint64(p_id);
}

TEST_CASE("[TemporalShadows] Highest scores get slots") {
	TemporalShadows::SlotCandidate candidates[] = { { light(1), 0.1 }, { light(2), 0.9 }, { light(3), 0.5 } };
	RID slots[2];
	TemporalShadows::assign_slots(candidates, 3, slots, 2);

	CHECK(slots[0] == light(2));
	CHECK(slots[1] == light(3));
}

TEST_CASE("[TemporalShadows] Lights keep their slots") {
	RID slots[2] = { light(3), light(2) };
	TemporalShadows::SlotCandidate candidates[] = { { light(2), 0.9 }, { light(3), 0.5 } };
	TemporalShadows::assign_slots(candidates, 2, slots, 2);

	CHECK_MESSAGE(slots[0] == light(3), "Selected lights shouldn't move to another slot, which would reset their history.");
	CHECK(slots[1] == light(2));
}

TEST_CASE("[TemporalShadows] Hysteresis") {
	RID slots[1] = { light(1) };

	TemporalShadows::SlotCandidate slightly_better[] = { { light(1), 0.5 }, { light(2), 0.7 } };
	TemporalShadows::assign_slots(slightly_better, 2, slots, 1);
	CHECK_MESSAGE(slots[0] == light(1), "A light within the hysteresis shouldn't take the slot.");

	TemporalShadows::SlotCandidate much_better[] = { { light(1), 0.5 }, { light(2), 0.8 } };
	TemporalShadows::assign_slots(much_better, 2, slots, 1);
	CHECK_MESSAGE(slots[0] == light(2), "A light beyond the hysteresis should take the slot.");
}

TEST_CASE("[TemporalShadows] Freed slots are reused") {
	RID slots[3] = { light(1), light(2), light(3) };
	TemporalShadows::SlotCandidate candidates[] = { { light(1), 0.5 }, { light(3), 0.5 }, { light(4), 0.4 } };
	TemporalShadows::assign_slots(candidates, 3, slots, 3);

	CHECK(slots[0] == light(1));
	CHECK_MESSAGE(slots[1] == light(4), "The new light should take the slot of the light that is gone.");
	CHECK(slots[2] == light(3));
}

TEST_CASE("[TemporalShadows] Fewer candidates than slots") {
	RID slots[4] = { light(1), light(2), RID(), RID() };
	TemporalShadows::SlotCandidate candidates[] = { { light(2), 0.5 } };
	TemporalShadows::assign_slots(candidates, 1, slots, 4);

	CHECK(slots[0].is_null());
	CHECK(slots[1] == light(2));
	CHECK(slots[2].is_null());
	CHECK(slots[3].is_null());

	TemporalShadows::assign_slots(nullptr, 0, slots, 4);
	for (int i = 0; i < 4; i++) {
		CHECK(slots[i].is_null());
	}
}

TEST_CASE("[TemporalShadows] Ties don't depend on the candidate order") {
	TemporalShadows::SlotCandidate candidates[] = { { light(3), 0.5 }, { light(1), 0.5 }, { light(2), 0.5 } };
	RID slots[2];
	TemporalShadows::assign_slots(candidates, 3, slots, 2);

	CHECK_MESSAGE(slots[0] == light(1), "Ties should go to the light created first.");
	CHECK(slots[1] == light(2));

	TemporalShadows::SlotCandidate reordered[] = { { light(2), 0.5 }, { light(3), 0.5 }, { light(1), 0.5 } };
	RID other_slots[2];
	TemporalShadows::assign_slots(reordered, 3, other_slots, 2);
	CHECK(other_slots[0] == light(1));
	CHECK(other_slots[1] == light(2));
}

TEST_CASE("[TemporalShadows] Brightness ranks lights that cover the whole screen") {
	const float bright = TemporalShadows::get_score(1.0, 4.0, 4.0);
	const float dim = TemporalShadows::get_score(1.0, 1.0, 4.0);
	CHECK(bright > dim);
	CHECK(dim == doctest::Approx(0.5));
	// A smaller but much brighter light can outrank a dim one that covers more of the screen.
	CHECK(TemporalShadows::get_score(0.6, 4.0, 4.0) > TemporalShadows::get_score(1.0, 0.25, 4.0));
}

TEST_CASE("[TemporalShadows] Lights that add no light score 0") {
	CHECK(TemporalShadows::get_score(1.0, 0.0, 4.0) == 0.0);
	CHECK(TemporalShadows::get_score(1.0, 0.0, 0.0) == 0.0);
}

TEST_CASE("[TemporalShadows] Attenuation over the visible surfaces") {
	TemporalShadows::LightReach omni;
	omni.range = 10.0;

	const Vector3 near_points[] = { Vector3(1, 0, 0), Vector3(0, 2, 0) };
	const Vector3 far_points[] = { Vector3(6, 0, 0), Vector3(0, 7, 0) };
	uint32_t reached = 0;
	const float near_attenuation = TemporalShadows::get_mean_attenuation(omni, near_points, 2, reached);
	CHECK(reached == 2);
	const float far_attenuation = TemporalShadows::get_mean_attenuation(omni, far_points, 2, reached);
	CHECK(reached == 2);
	CHECK_MESSAGE(near_attenuation > far_attenuation, "Lights near what's visible should rank higher.");

	const Vector3 out_of_range[] = { Vector3(11, 0, 0), Vector3(0, -20, 0) };
	CHECK(TemporalShadows::get_mean_attenuation(omni, out_of_range, 2, reached) == 0.0);
	CHECK(reached == 0);
}

TEST_CASE("[TemporalShadows] Spot and area lights only reach the points they face") {
	const Vector3 points[] = { Vector3(0, 0, -3), Vector3(0, 0, 3), Vector3(3, 0, -0.5) };
	uint32_t reached = 0;

	TemporalShadows::LightReach spot;
	spot.range = 10.0;
	spot.direction = Vector3(0, 0, -1);
	spot.cos_cone = Math::cos(Math::deg_to_rad(45.0));
	TemporalShadows::get_mean_attenuation(spot, points, 3, reached);
	CHECK_MESSAGE(reached == 1, "Only the point inside the cone is lit.");

	TemporalShadows::LightReach area;
	area.range = 10.0;
	area.direction = Vector3(0, 0, -1);
	area.front_only = true;
	TemporalShadows::get_mean_attenuation(area, points, 3, reached);
	CHECK_MESSAGE(reached == 2, "Only the points in front of the light are lit.");
}

TEST_CASE("[TemporalShadows] Tiers fill in ranking order") {
	TemporalShadows::SlotCandidate candidates[] = { { light(1), 0.1 }, { light(2), 0.9 }, { light(3), 0.5 }, { light(4), 0.7 }, { light(5), 0.3 }, { light(6), 0.05 } };
	const uint32_t tier_slot_counts[] = { 1, 2, 2 };
	RID slots[5];
	TemporalShadows::assign_tiers(candidates, 6, tier_slot_counts, 3, slots);

	CHECK_MESSAGE(slots[0] == light(2), "The best-ranked light fills the first tier.");
	// The next two, in the second tier, and the two after them in the third.
	CHECK(((slots[1] == light(4) && slots[2] == light(3)) || (slots[1] == light(3) && slots[2] == light(4))));
	CHECK(((slots[3] == light(5) && slots[4] == light(1)) || (slots[3] == light(1) && slots[4] == light(5))));
}

TEST_CASE("[TemporalShadows] Lights keep their tier until another one ranks clearly higher") {
	const uint32_t tier_slot_counts[] = { 1, 1 };
	RID slots[2] = { light(1), light(2) };

	TemporalShadows::SlotCandidate slightly_better[] = { { light(1), 0.5 }, { light(2), 0.6 } };
	TemporalShadows::assign_tiers(slightly_better, 2, tier_slot_counts, 2, slots);
	CHECK(slots[0] == light(1));
	CHECK(slots[1] == light(2));

	TemporalShadows::SlotCandidate much_better[] = { { light(1), 0.5 }, { light(2), 0.8 } };
	TemporalShadows::assign_tiers(much_better, 2, tier_slot_counts, 2, slots);
	CHECK_MESSAGE(slots[0] == light(2), "A light that ranks more than 1.5 times higher moves to the first tier.");
	CHECK_MESSAGE(slots[1] == light(1), "The light it replaced moves to the next tier.");
}

TEST_CASE("[TemporalShadows] Empty tiers and fewer lights than slots") {
	TemporalShadows::SlotCandidate candidates[] = { { light(1), 0.5 } };
	const uint32_t tier_slot_counts[] = { 0, 2, 3 };
	RID slots[5];
	TemporalShadows::assign_tiers(candidates, 1, tier_slot_counts, 3, slots);
	CHECK_MESSAGE(slots[0] == light(1), "A tier without slots is skipped.");
	for (int i = 1; i < 5; i++) {
		CHECK(slots[i].is_null());
	}
}

TEST_CASE("[TemporalShadows] Slot codes") {
	CHECK(RenderDataRD::encode_temporal_shadow_slot(0, 0, 1) == 0u);
	const uint32_t code = RenderDataRD::encode_temporal_shadow_slot(2, 13, 4);
	CHECK_MESSAGE((code & 0xFFu) == 13u, "The slot within its tier is in bits 0-7.");
	CHECK_MESSAGE(((code >> 8) & 3u) == 2u, "The tier is in bits 8-9.");
	CHECK_MESSAGE((1u << ((code >> 10) & 3u)) == 4u, "The log2 of the divisor is in bits 10-11.");
	CHECK_MESSAGE(RenderDataRD::encode_temporal_shadow_slot(3, 15, 2) != 0xFFFFFFFF, "No slot code is the value of lights without a slot.");
}

TEST_CASE("[TemporalShadows] History length from time") {
	CHECK(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME, 1.0 / 60.0) == doctest::Approx(32.0));
	CHECK(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME_MOVING, 1.0 / 60.0) == doctest::Approx(16.0));
	CHECK(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME_SHADOW_MOVED, 1.0 / 60.0) == doctest::Approx(8.0));
	CHECK_MESSAGE(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME, 1.0 / 30.0) == doctest::Approx(16.0), "Half as many frames at half the frame rate.");
	CHECK_MESSAGE(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME, 0.0) == doctest::Approx(32.0), "Without a frame time, 60 FPS is assumed.");
	CHECK(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME_SHADOW_MOVED, 1.0 / 15.0) == doctest::Approx(4.0));
	CHECK_MESSAGE(TemporalShadows::get_history_length(TemporalShadows::HISTORY_TIME, 1.0 / 1000.0) == doctest::Approx(128.0), "The history length has an upper limit.");
}

TEST_CASE("[TemporalShadows] Old probes stop ranking the lights") {
	CHECK_MESSAGE(TemporalShadows::is_probe_current(100, 97), "A probe read back a few frames later still ranks the lights.");
	CHECK(TemporalShadows::is_probe_current(100, 100 - TemporalShadows::PROBE_MAX_AGE));
	CHECK_MESSAGE(!TemporalShadows::is_probe_current(100, 99 - TemporalShadows::PROBE_MAX_AGE), "A probe no frame has replaced, such as when no light is accumulated, expires.");
}

TEST_CASE("[TemporalShadows] Tier sample quality") {
	CHECK(TemporalShadows::get_tier_shadow_quality(RSE::SHADOW_QUALITY_SOFT_HIGH, TemporalShadows::SAMPLE_QUALITY_PROJECT) == RSE::SHADOW_QUALITY_SOFT_HIGH);
	CHECK(TemporalShadows::get_tier_shadow_quality(RSE::SHADOW_QUALITY_SOFT_HIGH, TemporalShadows::SAMPLE_QUALITY_REDUCED) == RSE::SHADOW_QUALITY_SOFT_MEDIUM);
	CHECK(TemporalShadows::get_tier_shadow_quality(RSE::SHADOW_QUALITY_SOFT_HIGH, TemporalShadows::SAMPLE_QUALITY_MINIMUM) == RSE::SHADOW_QUALITY_SOFT_VERY_LOW);
	CHECK_MESSAGE(TemporalShadows::get_tier_shadow_quality(RSE::SHADOW_QUALITY_SOFT_VERY_LOW, TemporalShadows::SAMPLE_QUALITY_REDUCED) == RSE::SHADOW_QUALITY_SOFT_VERY_LOW, "Never lower than Soft Very Low.");
	CHECK_MESSAGE(TemporalShadows::get_tier_shadow_quality(RSE::SHADOW_QUALITY_HARD, TemporalShadows::SAMPLE_QUALITY_MINIMUM) == RSE::SHADOW_QUALITY_HARD, "Hard stays Hard.");
}

} // namespace TestTemporalShadows

#endif // RD_ENABLED

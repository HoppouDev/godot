/**************************************************************************/
/*  test_area_light_shadows.cpp                                           */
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

TEST_FORCE_LINK(test_area_light_shadows)

#include "servers/rendering/storage/light_storage.h"

namespace TestAreaLightShadows {

TEST_CASE("[AreaLightShadows] The middle cell is the light's center") {
	const Vector2 area_size(0.6, 0.3);
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, Vector2(), 1, 0).is_equal_approx(Vector3()));
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, Vector2(), 3, 4).is_equal_approx(Vector3()));
}

TEST_CASE("[AreaLightShadows] Cells cover the light row by row") {
	const Vector2 area_size(0.6, 0.3);
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, Vector2(), 3, 0).is_equal_approx(Vector3(-0.2, -0.1, 0)));
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, Vector2(), 3, 2).is_equal_approx(Vector3(0.2, -0.1, 0)));
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, Vector2(), 3, 8).is_equal_approx(Vector3(0.2, 0.1, 0)));
}

TEST_CASE("[AreaLightShadows] Cells follow the curve of a curved light") {
	const Vector2 area_size(0.6, 0.3);
	const Vector2 curvature(0.02, 0.01);
	// The center stays on the light's plane, the others lie behind it (+Z) by curvature * uv^2, with uv from -1 to 1.
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, curvature, 3, 4).is_equal_approx(Vector3()));
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, curvature, 3, 1).is_equal_approx(Vector3(0, -0.1, 0.01 * 4.0 / 9.0)));
	CHECK(RendererLightStorage::area_light_get_shadow_cell_offset(area_size, curvature, 3, 8).is_equal_approx(Vector3(0.2, 0.1, 0.03 * 4.0 / 9.0)));
}

TEST_CASE("[AreaLightShadows] Cell rects are whole pixels within the light's rect") {
	const Rect2i rect(1024, 0, 1024, 1024);
	CHECK(RendererLightStorage::area_light_get_shadow_cell_rect(rect, 1, 0) == rect);
	CHECK(RendererLightStorage::area_light_get_shadow_cell_rect(rect, 3, 0) == Rect2i(1024, 0, 341, 341));
	CHECK(RendererLightStorage::area_light_get_shadow_cell_rect(rect, 3, 5) == Rect2i(1024 + 682, 341, 341, 341));
	for (uint32_t cell = 0; cell < 9; cell++) {
		CHECK(rect.encloses(RendererLightStorage::area_light_get_shadow_cell_rect(rect, 3, cell)));
	}
}

TEST_CASE("[AreaLightShadows] Cube faces look along the light's axes") {
	const Transform3D light(Basis(Vector3(0, 1, 0), Math::PI / 2.0), Vector3(1, 2, 3));
	// Face 5 looks where the light shines (-Z), face 4 behind it.
	const Transform3D front = RendererLightStorage::get_shadow_cube_face_transform(light, 5);
	CHECK((-front.basis.get_column(2)).is_equal_approx(-light.basis.get_column(2)));
	CHECK(front.origin.is_equal_approx(light.origin));
	const Transform3D back = RendererLightStorage::get_shadow_cube_face_transform(light, 4);
	CHECK((-back.basis.get_column(2)).is_equal_approx(light.basis.get_column(2)));
	const Transform3D side = RendererLightStorage::get_shadow_cube_face_transform(light, 0);
	CHECK((-side.basis.get_column(2)).is_equal_approx(light.basis.get_column(0)));
}

} // namespace TestAreaLightShadows

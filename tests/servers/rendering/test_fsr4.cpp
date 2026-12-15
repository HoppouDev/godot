/**************************************************************************/
/*  test_fsr4.cpp                                                         */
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

TEST_FORCE_LINK(test_fsr4)

#ifdef RD_ENABLED

#include "servers/rendering/renderer_rd/effects/ffx/fsr4.h"

namespace TestFSR4 {

using RendererRD::FSR4Effect;

TEST_CASE("[FSR4] The newest FSR 4 version is found") {
	CHECK(FSR4Effect::find_fsr4_version({ "FSR 3.1.5", "FSR 4.0.2", "FSR 4.1.2", "FSR 4.1.0" }) == 2);
	CHECK(FSR4Effect::find_fsr4_version({ "FSR 4.10.0", "FSR 4.9.1" }) == 0);
	CHECK(FSR4Effect::find_fsr4_version({ "FSR 4.1", "FSR 4.1.1" }) == 1);
}

TEST_CASE("[FSR4] AMD's version names are recognized") {
	CHECK(FSR4Effect::find_fsr4_version({ "3.1.6", "2.3.4" }) == -1);
	CHECK(FSR4Effect::find_fsr4_version({ "3.1.6", "4.1.2", "4.0.3" }) == 1);
}

TEST_CASE("[FSR4] Version names with a suffix are recognized") {
	CHECK(FSR4Effect::find_fsr4_version({ "4.1.2 (fsr4up-vk)" }) == 0);
	CHECK(FSR4Effect::find_fsr4_version({ "3.1.6", "4.0.1 (a)", "4.1.2 (b)" }) == 2);
}

TEST_CASE("[FSR4] Driver versions are recognized") {
	CHECK(FSR4Effect::find_fsr4_version({ "FSR 3.1.5", "FSR 4.1.2*" }) == 1);
}

TEST_CASE("[FSR4] Other upscalers aren't found") {
	CHECK(FSR4Effect::find_fsr4_version({}) == -1);
	CHECK(FSR4Effect::find_fsr4_version({ "FSR 3.1.5", "FSR 2.3.4" }) == -1);
	CHECK(FSR4Effect::find_fsr4_version({ "FSR 40.0", "XeSS 4.0", "4", "4.x" }) == -1);
}

} // namespace TestFSR4

#endif // RD_ENABLED

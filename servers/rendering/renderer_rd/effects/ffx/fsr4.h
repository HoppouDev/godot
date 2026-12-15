/**************************************************************************/
/*  fsr4.h                                                                */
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

#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/string/ustring.h"
#include "core/templates/local_vector.h"
#include "core/templates/paged_allocator.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "servers/rendering/rendering_device_driver.h"

namespace RendererRD {

// An FSR 4 upscaling context, see FSR4Effect::create_context().
struct FSR4Context {
	void *ffx_context = nullptr;
	Size2i internal_size;
	Size2i target_size;
};

// AMD FSR 4 upscaling. FSR 4 is only available through the AMD FSR API, whose implementation AMD distributes as
// signed binaries, so it's loaded at run time: on Windows, AMD's amd_fidelityfx_loader_vk.dll next to the
// executable, and on Linux, an implementation of the API named amd_fidelityfx_upscaler_vk.so. The environment
// variable GODOT_FSR4_LIBRARY can give the path of the library instead. Only the Vulkan driver is supported.
class FSR4Effect {
public:
	struct Parameters {
		FSR4Context *context = nullptr;
		RID color;
		RID depth;
		RID velocity;
		// An RGBA8 texture whose red channel holds the reactive mask. May be invalid.
		RID reactive;
		RID output;
		Vector2 jitter;
		float z_near = 0.0f;
		float z_far = 0.0f;
		float fovy = 0.0f;
		// In seconds.
		float delta_time = 0.0f;
		float sharpness = 0.0f;
		bool reset = false;
	};

	// Whether FSR 4 can be used. Loads the library on the first call, and prints why FSR 4 can't be used once.
	bool is_available();
	// Returns null if the context couldn't be created.
	FSR4Context *create_context(const Size2i &p_internal_size, const Size2i &p_target_size);
	// Destroys the context once the frames that may still use it are done.
	void free_context(FSR4Context *p_context);
	// Destroys the contexts freed long enough ago. Call once per frame.
	void process_pending_frees();
	void upscale(const Parameters &p_params);

	// Returns the index of the newest FSR 4 version in the version names of the FSR API, or -1 if there's none.
	static int find_fsr4_version(const Vector<String> &p_version_names);

	FSR4Effect();
	~FSR4Effect();

private:
	struct CallbackArgs;

	enum State {
		STATE_UNINITIALIZED,
		STATE_AVAILABLE,
		STATE_UNAVAILABLE,
	};

	struct PendingFree {
		void *ffx_context = nullptr;
		uint64_t frame = 0;
	};

	State state = STATE_UNINITIALIZED;
	void *library_handle = nullptr;
	void *create_context_function = nullptr;
	void *destroy_context_function = nullptr;
	void *dispatch_function = nullptr;
	void *query_function = nullptr;
	uint64_t version_id = 0;
	LocalVector<PendingFree> pending_frees;
	PagedAllocator<CallbackArgs, true, 16> *args_allocator = nullptr;

	bool _initialize(String &r_reason);
	void _destroy_ffx_context(void *p_ffx_context);
	static void _callback(RDD *p_driver, RDD::CommandBufferID p_command_buffer, CallbackArgs *p_args);
};

} // namespace RendererRD

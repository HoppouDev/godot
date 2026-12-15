/**************************************************************************/
/*  fsr4.cpp                                                              */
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

#include "fsr4.h"

#include "core/io/file_access.h"
#include "core/os/os.h"
#include "servers/rendering/rendering_device.h"

#ifdef VULKAN_ENABLED
#include "drivers/vulkan/rendering_context_driver_vulkan.h"
#include "drivers/vulkan/rendering_device_driver_vulkan.h"

// After the Vulkan headers of Godot, so that the <vulkan/vulkan.h> of the FSR API declares no prototypes.
#include <thirdparty/amd-fsr-api/api/include/ffx_api.h>
#include <thirdparty/amd-fsr-api/api/include/vk/ffx_api_vk.h>
#include <thirdparty/amd-fsr-api/upscalers/include/ffx_upscale.h>
#endif

using namespace RendererRD;

#ifdef VULKAN_ENABLED

struct FSR4Effect::CallbackArgs {
	FSR4Effect *owner = nullptr;
	ffxContext ffx_context = nullptr;
	ffxDispatchDescUpscale dispatch = {};
};

static VkDeviceContext _get_device_context() {
	RenderingDevice *rd = RD::get_singleton();
	VkDeviceContext device_context = {};
	device_context.vkDevice = (VkDevice)rd->get_driver_resource(RD::DRIVER_RESOURCE_LOGICAL_DEVICE);
	device_context.vkPhysicalDevice = (VkPhysicalDevice)rd->get_driver_resource(RD::DRIVER_RESOURCE_PHYSICAL_DEVICE);
	RenderingContextDriverVulkan *context_driver = static_cast<RenderingContextDriverVulkan *>(rd->get_context_driver());
	device_context.vkDeviceProcAddr = context_driver->functions_get().GetDeviceProcAddr;
	return device_context;
}

// Describes a texture of Godot for the FSR API, in the state its declared usage puts it in, see upscale().
static FfxApiResource _get_resource(RID p_texture, uint32_t p_state) {
	RenderingDevice *rd = RD::get_singleton();
	const RD::TextureFormat format = rd->texture_get_format(p_texture);
	const VkImage image = (VkImage)rd->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE, p_texture);

	VkImageCreateInfo create_info = {};
	create_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create_info.imageType = VK_IMAGE_TYPE_2D;
	create_info.format = (VkFormat)rd->get_driver_resource(RD::DRIVER_RESOURCE_TEXTURE_DATA_FORMAT, p_texture);
	create_info.extent = { format.width, format.height, 1 };
	create_info.mipLevels = format.mipmaps;
	create_info.arrayLayers = format.array_layers;
	create_info.usage = (format.usage_bits & RD::TEXTURE_USAGE_STORAGE_BIT) ? VK_IMAGE_USAGE_STORAGE_BIT : 0;

	return ffxApiGetResourceVK((void *)image, ffxApiGetImageResourceDescriptionVK(image, create_info, 0), p_state);
}

static void _message_callback(uint32_t p_type, const wchar_t *p_message) {
	const String message = String("FSR 4: ") + String(p_message);
	if (p_type == FFX_API_MESSAGE_TYPE_ERROR) {
		ERR_PRINT(message);
	} else {
		print_verbose(message);
	}
}

// Returns the path of the FSR library, or an empty string if there's none.
static String _find_library() {
	const String path = OS::get_singleton()->get_environment("GODOT_FSR4_LIBRARY");
	if (!path.is_empty()) {
		return FileAccess::exists(path) ? path : String();
	}

#ifdef WINDOWS_ENABLED
	// AMD's loader, which loads amd_fidelityfx_upscaler_vk.dll from the same folder.
	const String file = "amd_fidelityfx_loader_vk.dll";
#else
	const String file = "amd_fidelityfx_upscaler_vk.so";
#endif
	const String executable_dir = OS::get_singleton()->get_executable_path().get_base_dir();
	const String candidates[] = { executable_dir.path_join(file), executable_dir.path_join("../lib").path_join(file) };
	for (const String &candidate : candidates) {
		if (FileAccess::exists(candidate)) {
			return candidate;
		}
	}
	return String();
}

#else

struct FSR4Effect::CallbackArgs {};

#endif // VULKAN_ENABLED

int FSR4Effect::find_fsr4_version(const Vector<String> &p_version_names) {
	int newest = -1;
	Vector<int> newest_numbers;
	for (int i = 0; i < p_version_names.size(); i++) {
		// AMD's library names versions like "4.1.2", with a trailing "*" for the versions that come with the
		// driver. Other implementations may add a prefix or a suffix, like "FSR 4.1.2" or "4.1.2 (name)".
		const String name = p_version_names[i].strip_edges().trim_prefix("FSR ").get_slicec(' ', 0).trim_suffix("*");
		const PackedStringArray parts = name.split(".");
		if (parts.size() < 2 || parts[0] != "4" || !name.replace(".", "").is_valid_int()) {
			continue;
		}

		Vector<int> numbers;
		for (const String &part : parts) {
			numbers.push_back(part.to_int());
		}
		bool newer = newest == -1;
		for (int j = 0; !newer && j < MAX(numbers.size(), newest_numbers.size()); j++) {
			const int number = j < numbers.size() ? numbers[j] : 0;
			const int newest_number = j < newest_numbers.size() ? newest_numbers[j] : 0;
			if (number != newest_number) {
				newer = number > newest_number;
				break;
			}
		}
		if (newer) {
			newest = i;
			newest_numbers = numbers;
		}
	}
	return newest;
}

bool FSR4Effect::_initialize(String &r_reason) {
#ifdef VULKAN_ENABLED
	RenderingDevice *rd = RD::get_singleton();
	if (rd->get_device_capabilities().device_family != RDD::DEVICE_VULKAN) {
		r_reason = "FSR 4 is only supported with the Vulkan rendering driver.";
		return false;
	}

	// The FSR 4 networks run on 8-bit integers with integer dot products, or on 8-bit floats with cooperative matrices.
	const RenderingDeviceDriverVulkan::ExternalLibraryCapabilities &capabilities = static_cast<RenderingDeviceDriverVulkan *>(rd->get_device_driver())->get_external_library_capabilities();
	const bool int8_supported = capabilities.shader_integer_dot_product && capabilities.subgroup_size_control;
	const bool fp8_supported = capabilities.cooperative_matrix && capabilities.shader_float8;
	if (!int8_supported && !fp8_supported) {
		r_reason = "The GPU doesn't support the Vulkan features FSR 4 needs (integer dot products and subgroup size control, or cooperative matrices of 8-bit floats).";
		return false;
	}

	const String path = _find_library();
	if (path.is_empty()) {
#ifdef WINDOWS_ENABLED
		r_reason = "AMD's amd_fidelityfx_loader_vk.dll and amd_fidelityfx_upscaler_vk.dll weren't found next to the executable.";
#else
		r_reason = "No amd_fidelityfx_upscaler_vk.so was found next to the executable, in ../lib, or at the path in the GODOT_FSR4_LIBRARY environment variable.";
#endif
		return false;
	}
	if (OS::get_singleton()->open_dynamic_library(path, library_handle) != OK) {
		r_reason = vformat("The FSR library at \"%s\" couldn't be loaded.", path);
		return false;
	}

	void *configure_function = nullptr;
	const char *names[] = { "ffxCreateContext", "ffxDestroyContext", "ffxDispatch", "ffxQuery", "ffxConfigure" };
	void **functions[] = { &create_context_function, &destroy_context_function, &dispatch_function, &query_function, &configure_function };
	for (int i = 0; i < 5; i++) {
		if (OS::get_singleton()->get_dynamic_library_symbol_handle(library_handle, names[i], *functions[i], true) != OK) {
			r_reason = vformat("The FSR library at \"%s\" doesn't export %s().", path, names[i]);
			return false;
		}
	}

	// Pick the newest FSR 4 version the library provides for this GPU.
	VkDeviceContext device_context = _get_device_context();
	ffxQueryDescGetVersions versions = {};
	versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
	versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	versions.device = &device_context;
	uint64_t version_count = 0;
	versions.outputCount = &version_count;
	const PfnFfxQuery query = (PfnFfxQuery)query_function;
	if (query(nullptr, &versions.header) != FFX_API_RETURN_OK || version_count == 0) {
		r_reason = "The FSR library provides no upscaler for this GPU.";
		return false;
	}

	LocalVector<uint64_t> version_ids;
	LocalVector<const char *> version_name_pointers;
	version_ids.resize(version_count);
	version_name_pointers.resize(version_count);
	versions.versionIds = version_ids.ptr();
	versions.versionNames = version_name_pointers.ptr();
	if (query(nullptr, &versions.header) != FFX_API_RETURN_OK) {
		r_reason = "The FSR library couldn't list its upscalers.";
		return false;
	}

	Vector<String> version_names;
	for (uint64_t i = 0; i < version_count; i++) {
		version_names.push_back(String::utf8(version_name_pointers[i]));
	}
	const int index = find_fsr4_version(version_names);
	if (index == -1) {
		r_reason = vformat("The FSR library provides no FSR 4 upscaler for this GPU, only: %s.", String(", ").join(version_names));
		return false;
	}
	version_id = version_ids[index];
	print_verbose(vformat("FSR 4: Using %s from \"%s\".", version_names[index], path));
	return true;
#else
	r_reason = "FSR 4 needs the Vulkan rendering driver, which this build doesn't include.";
	return false;
#endif
}

bool FSR4Effect::is_available() {
	if (state == STATE_UNINITIALIZED) {
		String reason;
		state = _initialize(reason) ? STATE_AVAILABLE : STATE_UNAVAILABLE;
		if (state == STATE_UNAVAILABLE) {
			WARN_PRINT(vformat("FSR 4 isn't available, so FSR 3 is used instead. %s", reason));
		}
	}
	return state == STATE_AVAILABLE;
}

FSR4Context *FSR4Effect::create_context(const Size2i &p_internal_size, const Size2i &p_target_size) {
	ERR_FAIL_COND_V(state != STATE_AVAILABLE, nullptr);
#ifdef VULKAN_ENABLED
	ffxCreateBackendVKDesc backend = {};
	backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
	backend.deviceContext = _get_device_context();

	ffxCreateContextDescUpscaleVersion api_version = {};
	api_version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
	api_version.version = FFX_UPSCALER_VERSION;

	ffxOverrideVersion override_version = {};
	override_version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
	override_version.versionId = version_id;

	ffxCreateContextDescUpscale desc = {};
	desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	// Godot's color is linear HDR, and its depth is reversed. The luminance Godot computes isn't the exposure FSR
	// expects, so FSR computes its own.
	desc.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
	desc.maxRenderSize = { uint32_t(p_internal_size.width), uint32_t(p_internal_size.height) };
	desc.maxUpscaleSize = { uint32_t(p_target_size.width), uint32_t(p_target_size.height) };
	desc.fpMessage = _message_callback;

	desc.header.pNext = &backend.header;
	backend.header.pNext = &api_version.header;
	api_version.header.pNext = &override_version.header;

	ffxContext ffx_context = nullptr;
	const ffxReturnCode_t result = ((PfnFfxCreateContext)create_context_function)(&ffx_context, &desc.header, nullptr);
	if (result != FFX_API_RETURN_OK) {
		// Don't try again every frame.
		state = STATE_UNAVAILABLE;
		ERR_FAIL_V_MSG(nullptr, vformat("FSR 4: Couldn't create an upscaling context (error %d), so FSR 3 is used instead.", result));
	}

	FSR4Context *context = memnew(FSR4Context);
	context->ffx_context = ffx_context;
	context->internal_size = p_internal_size;
	context->target_size = p_target_size;
	return context;
#else
	return nullptr;
#endif
}

void FSR4Effect::_destroy_ffx_context(void *p_ffx_context) {
#ifdef VULKAN_ENABLED
	ffxContext ffx_context = p_ffx_context;
	((PfnFfxDestroyContext)destroy_context_function)(&ffx_context, nullptr);
#endif
}

void FSR4Effect::free_context(FSR4Context *p_context) {
	if (p_context == nullptr) {
		return;
	}
	// FSR frees its own GPU resources immediately, unlike Godot, so wait for the frames that may still use them.
	if (p_context->ffx_context != nullptr) {
		pending_frees.push_back({ p_context->ffx_context, RD::get_singleton()->get_frames_drawn() });
	}
	memdelete(p_context);
}

void FSR4Effect::process_pending_frees() {
	if (pending_frees.is_empty()) {
		return;
	}
	const uint64_t frames_drawn = RD::get_singleton()->get_frames_drawn();
	const uint64_t frame_delay = RD::get_singleton()->get_frame_delay();
	for (uint32_t i = 0; i < pending_frees.size();) {
		if (frames_drawn > pending_frees[i].frame + frame_delay) {
			_destroy_ffx_context(pending_frees[i].ffx_context);
			pending_frees.remove_at_unordered(i);
		} else {
			i++;
		}
	}
}

void FSR4Effect::upscale(const Parameters &p_params) {
	ERR_FAIL_NULL(p_params.context);
#ifdef VULKAN_ENABLED
	CallbackArgs *args = args_allocator->alloc();
	args->owner = this;
	args->ffx_context = p_params.context->ffx_context;

	// The usages declared below put the inputs in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, and the output in
	// VK_IMAGE_LAYOUT_GENERAL, which are the layouts of these states.
	ffxDispatchDescUpscale &dispatch = args->dispatch;
	dispatch = {};
	dispatch.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
	dispatch.color = _get_resource(p_params.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dispatch.depth = _get_resource(p_params.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	dispatch.motionVectors = _get_resource(p_params.velocity, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	if (p_params.reactive.is_valid()) {
		dispatch.reactive = _get_resource(p_params.reactive, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	}
	dispatch.output = _get_resource(p_params.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);

	const Size2i &internal_size = p_params.context->internal_size;
	const Size2i &target_size = p_params.context->target_size;
	dispatch.jitterOffset = { p_params.jitter.x, p_params.jitter.y };
	// Godot's motion vectors are in UV space.
	dispatch.motionVectorScale = { float(internal_size.width), float(internal_size.height) };
	dispatch.renderSize = { uint32_t(internal_size.width), uint32_t(internal_size.height) };
	dispatch.upscaleSize = { uint32_t(target_size.width), uint32_t(target_size.height) };
	dispatch.enableSharpening = p_params.sharpness > 1e-6f;
	dispatch.sharpness = p_params.sharpness;
	dispatch.frameTimeDelta = p_params.delta_time * 1000.0f;
	dispatch.preExposure = 1.0f;
	dispatch.reset = p_params.reset;
	dispatch.cameraNear = p_params.z_near;
	dispatch.cameraFar = p_params.z_far;
	dispatch.cameraFovAngleVertical = p_params.fovy;
	dispatch.viewSpaceToMetersFactor = 1.0f;

	RD::CallbackResource resources[5] = {
		{ .rid = p_params.color, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE },
		{ .rid = p_params.depth, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE },
		{ .rid = p_params.velocity, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE },
		{ .rid = p_params.output, .usage = RD::CALLBACK_RESOURCE_USAGE_STORAGE_IMAGE_READ_WRITE },
		{ .rid = p_params.reactive, .usage = RD::CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE },
	};
	const uint32_t resource_count = p_params.reactive.is_valid() ? 5 : 4;
	RD::get_singleton()->driver_callback_add((RDD::DriverCallback)FSR4Effect::_callback, args, VectorView<RD::CallbackResource>(resources, resource_count));
#endif
}

void FSR4Effect::_callback(RDD *p_driver, RDD::CommandBufferID p_command_buffer, CallbackArgs *p_args) {
#ifdef VULKAN_ENABLED
	RenderingDeviceDriverVulkan *driver = static_cast<RenderingDeviceDriverVulkan *>(p_driver);
	p_args->dispatch.commandList = driver->command_buffer_get_native_handle(p_command_buffer);

	const ffxReturnCode_t result = ((PfnFfxDispatch)p_args->owner->dispatch_function)(&p_args->ffx_context, &p_args->dispatch.header);
	if (result != FFX_API_RETURN_OK) {
		ERR_PRINT_ONCE(vformat("FSR 4: Couldn't dispatch the upscaler (error %d).", result));
	}
	p_args->owner->args_allocator->free(p_args);
#endif
}

FSR4Effect::FSR4Effect() {
	args_allocator = memnew((PagedAllocator<CallbackArgs, true, 16>));
}

FSR4Effect::~FSR4Effect() {
#ifdef VULKAN_ENABLED
	// The renderer is freed before the rendering device waits for the frames in flight, which may still use the
	// contexts.
	if (!pending_frees.is_empty()) {
		vkDeviceWaitIdle((VkDevice)RD::get_singleton()->get_driver_resource(RD::DRIVER_RESOURCE_LOGICAL_DEVICE));
	}
#endif
	for (const PendingFree &pending_free : pending_frees) {
		_destroy_ffx_context(pending_free.ffx_context);
	}
	memdelete(args_allocator);
	if (library_handle != nullptr) {
		OS::get_singleton()->close_dynamic_library(library_handle);
	}
}

// Shadow sampling shared by the scene shaders and the temporal shadows effect.
// The including shader declares the light buffers, the shadow atlases, shadow_sampler,
// SAMPLER_LINEAR_CLAMP, scene_data_block, the sc_*() sample count functions and
// SPEC_CONSTANT_LOOP_ANNOTATION.

#ifndef SHADOWS_DISABLED

// Compute shaders have no gl_FragCoord, so they provide the pixel position used for the noise.
// They can also define SHADOW_BLOCKER_DISTANCE_USED to get the distance from the receiver to the
// blocker along the light ray, which is 0 without a blocker. The scene shaders don't need it.
#ifndef SHADOW_NOISE_POS
#define SHADOW_NOISE_POS gl_FragCoord.xy
#endif

// The sample offsets of the shadow filters, which the temporal shadows effect replaces with offsets for
// its own sample counts.
#ifndef SHADOW_KERNEL_DIRECTIONAL_PENUMBRA
#define SHADOW_KERNEL_DIRECTIONAL_PENUMBRA(m_index) scene_data_block.data.directional_penumbra_shadow_kernel[m_index]
#define SHADOW_KERNEL_DIRECTIONAL_SOFT(m_index) scene_data_block.data.directional_soft_shadow_kernel[m_index]
#define SHADOW_KERNEL_PENUMBRA(m_index) scene_data_block.data.penumbra_shadow_kernel[m_index]
#define SHADOW_KERNEL_SOFT(m_index) scene_data_block.data.soft_shadow_kernel[m_index]
#endif

// Interleaved Gradient Noise
// https://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare
float quick_hash(vec2 pos) {
	const vec3 magic = vec3(0.06711056f, 0.00583715f, 52.9829189f);
	return fract(magic.z * fract(dot(pos, magic.xy)));
}

// The rotation of the filter disks, in radians. Offsetting this noise by the frame only covers a few of the
// rotations and radii at each pixel, so the temporal shadows effect replaces it with its own noise.
#ifndef SHADOW_DISK_ANGLE
#define SHADOW_DISK_ANGLE(m_frame) (quick_hash(SHADOW_NOISE_POS + vec2((m_frame) * 5.588238)) * 2.0 * M_PI)
#endif

half sample_directional_pcf_shadow(texture2D shadow, vec2 shadow_pixel_size, vec4 coord, float taa_frame_count) {
	vec2 pos = coord.xy;
	float depth = coord.z;

	//if only one sample is taken, take it from the center
	if (sc_directional_soft_shadow_samples() == 0) {
		return half(textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(pos, depth, 1.0)));
	}

	mat2 disk_rotation;
	{
		float r = SHADOW_DISK_ANGLE(taa_frame_count);
		float sr = sin(r);
		float cr = cos(r);
		disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
	}

	float avg = 0.0;

	SPEC_CONSTANT_LOOP_ANNOTATION
	for (uint i = 0; i < sc_directional_soft_shadow_samples(); i++) {
		avg += textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(pos + shadow_pixel_size * (disk_rotation * SHADOW_KERNEL_DIRECTIONAL_SOFT(i).xy), depth, 1.0));
	}

	return half(avg * (1.0 / float(sc_directional_soft_shadow_samples())));
}

half sample_pcf_shadow(texture2D shadow, vec2 shadow_pixel_size, vec3 coord, float taa_frame_count) {
	vec2 pos = coord.xy;
	float depth = coord.z;

	//if only one sample is taken, take it from the center
	if (sc_soft_shadow_samples() == 0) {
		return half(textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(pos, depth, 1.0)));
	}

	mat2 disk_rotation;
	{
		float r = SHADOW_DISK_ANGLE(taa_frame_count);
		float sr = sin(r);
		float cr = cos(r);
		disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
	}

	float avg = 0.0;

	SPEC_CONSTANT_LOOP_ANNOTATION
	for (uint i = 0; i < sc_soft_shadow_samples(); i++) {
		avg += textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(pos + shadow_pixel_size * (disk_rotation * SHADOW_KERNEL_SOFT(i).xy), depth, 1.0));
	}

	return half(avg * (1.0 / float(sc_soft_shadow_samples())));
}

half sample_omni_pcf_shadow(texture2D shadow, float blur_scale, vec2 coord, vec4 uv_rect, vec2 flip_offset, float depth, float taa_frame_count) {
	//if only one sample is taken, take it from the center
	if (sc_soft_shadow_samples() == 0) {
		vec2 pos = coord * 0.5 + 0.5;
		pos = uv_rect.xy + pos * uv_rect.zw;
		return half(textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(pos, depth, 1.0)));
	}

	mat2 disk_rotation;
	{
		float r = SHADOW_DISK_ANGLE(taa_frame_count);
		float sr = sin(r);
		float cr = cos(r);
		disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
	}

	float avg = 0.0;
	vec2 offset_scale = blur_scale * 2.0 * scene_data_block.data.shadow_atlas_pixel_size / uv_rect.zw;

	SPEC_CONSTANT_LOOP_ANNOTATION
	for (uint i = 0; i < sc_soft_shadow_samples(); i++) {
		vec2 offset = offset_scale * (disk_rotation * SHADOW_KERNEL_SOFT(i).xy);
		vec2 sample_coord = coord + offset;

		float sample_coord_length_squared = dot(sample_coord, sample_coord);
		bool do_flip = sample_coord_length_squared > 1.0;

		if (do_flip) {
			float len = sqrt(sample_coord_length_squared);
			sample_coord = sample_coord * (2.0 / len - 1.0);
		}

		sample_coord = sample_coord * 0.5 + 0.5;
		sample_coord = uv_rect.xy + sample_coord * uv_rect.zw;

		if (do_flip) {
			sample_coord += flip_offset;
		}
		avg += textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(sample_coord, depth, 1.0));
	}

	return half(avg * (1.0 / float(sc_soft_shadow_samples())));
}

half sample_directional_soft_shadow(texture2D shadow, vec3 pssm_coord, vec2 tex_scale, float taa_frame_count, out float r_blocker_depth) {
	//find blocker
	float blocker_count = 0.0;
	float blocker_average = 0.0;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
	// The search also finds the receiver's own surface next to it, so the blocker that casts the shadow
	// is the one nearest to the light, not the average.
	float blocker_nearest = 0.0;
#endif
	r_blocker_depth = 0.0;

	mat2 disk_rotation;
	{
		float r = SHADOW_DISK_ANGLE(taa_frame_count);
		float sr = sin(r);
		float cr = cos(r);
		disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
	}

	SPEC_CONSTANT_LOOP_ANNOTATION
	for (uint i = 0; i < sc_directional_penumbra_shadow_samples(); i++) {
		vec2 suv = pssm_coord.xy + (disk_rotation * SHADOW_KERNEL_DIRECTIONAL_PENUMBRA(i).xy) * tex_scale;
		float d = textureLod(sampler2D(shadow, SAMPLER_LINEAR_CLAMP), suv, 0.0).r;
		if (d > pssm_coord.z) {
			blocker_average += d;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			blocker_nearest = max(blocker_nearest, d);
#endif
			blocker_count += 1.0;
		}
	}

	if (blocker_count > 0.0) {
		//blockers found, do soft shadow
		blocker_average /= blocker_count;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		r_blocker_depth = blocker_nearest;
#endif
		float penumbra = (-pssm_coord.z + blocker_average) / (1.0 - blocker_average);
		tex_scale *= penumbra;

		float s = 0.0;

		SPEC_CONSTANT_LOOP_ANNOTATION
		for (uint i = 0; i < sc_directional_penumbra_shadow_samples(); i++) {
			vec2 suv = pssm_coord.xy + (disk_rotation * SHADOW_KERNEL_DIRECTIONAL_PENUMBRA(i).xy) * tex_scale;
			s += textureProj(sampler2DShadow(shadow, shadow_sampler), vec4(suv, pssm_coord.z, 1.0));
		}

		return half(s / float(sc_directional_penumbra_shadow_samples()));

	} else {
		//no blockers found, so no shadow
		return half(1.0);
	}
}

// Returns the shadow of an omni light, with its shadow opacity applied.
half light_process_omni_shadow(uint idx, vec3 vertex, hvec3 normal, float taa_frame_count, out float r_blocker_distance) {
	half shadow = half(1.0);
	r_blocker_distance = 0.0;
	// there is a shadowmap
	vec2 texel_size = scene_data_block.data.shadow_atlas_pixel_size;
	vec4 base_uv_rect = omni_lights.data[idx].atlas_rect;
	base_uv_rect.xy += texel_size;
	base_uv_rect.zw -= texel_size * 2.0;

	// Omni lights use direction.xy to store to store the offset between the two paraboloid regions
	vec2 flip_offset = omni_lights.data[idx].direction.xy;

	vec3 local_vert = (omni_lights.data[idx].shadow_matrix * vec4(vertex, 1.0)).xyz;

	float shadow_len = length(local_vert); //need to remember shadow len from here
	vec3 shadow_dir = normalize(local_vert);

	vec3 local_normal = normalize(mat3(omni_lights.data[idx].shadow_matrix) * vec3(normal));
	vec3 normal_bias = local_normal * omni_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(local_normal, shadow_dir)));

	if (sc_use_light_soft_shadows() && omni_lights.data[idx].soft_shadow_size > 0.0) {
		//soft shadow

		//find blocker

		float blocker_count = 0.0;
		float blocker_average = 0.0;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		// The search also finds the receiver's own surface next to it, so the blocker that casts the shadow
		// is the one nearest to the light, not the average.
		float blocker_nearest = 0.0;
#endif

		mat2 disk_rotation;
		{
			float r = SHADOW_DISK_ANGLE(taa_frame_count);
			float sr = sin(r);
			float cr = cos(r);
			disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
		}

		vec3 basis_normal = shadow_dir;
		vec3 v0 = abs(basis_normal.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
		vec3 tangent = normalize(cross(v0, basis_normal));
		vec3 bitangent = normalize(cross(tangent, basis_normal));
		float z_norm = 1.0 - shadow_len * omni_lights.data[idx].inv_radius;

		tangent *= omni_lights.data[idx].soft_shadow_size * omni_lights.data[idx].soft_shadow_scale;
		bitangent *= omni_lights.data[idx].soft_shadow_size * omni_lights.data[idx].soft_shadow_scale;

		SPEC_CONSTANT_LOOP_ANNOTATION
		for (uint i = 0; i < sc_penumbra_shadow_samples(); i++) {
			vec2 disk = disk_rotation * SHADOW_KERNEL_PENUMBRA(i).xy;

			vec3 pos = local_vert + tangent * disk.x + bitangent * disk.y;

			pos = normalize(pos);

			vec4 uv_rect = base_uv_rect;

			if (pos.z >= 0.0) {
				uv_rect.xy += flip_offset;
			}

			pos.z = 1.0 + abs(pos.z);
			pos.xy /= pos.z;

			pos.xy = pos.xy * 0.5 + 0.5;
			pos.xy = uv_rect.xy + pos.xy * uv_rect.zw;

			float d = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), pos.xy, 0.0).r;
			if (d > z_norm) {
				blocker_average += d;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
				blocker_nearest = max(blocker_nearest, d);
#endif
				blocker_count += 1.0;
			}
		}

		if (blocker_count > 0.0) {
			//blockers found, do soft shadow
			blocker_average /= blocker_count;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			r_blocker_distance = max(shadow_len - (1.0 - blocker_nearest) / omni_lights.data[idx].inv_radius, 0.0);
#endif
			float penumbra = (-z_norm + blocker_average) / (1.0 - blocker_average);
			tangent *= penumbra;
			bitangent *= penumbra;

			z_norm += omni_lights.data[idx].inv_radius * omni_lights.data[idx].shadow_bias;

			shadow = half(0.0);

			SPEC_CONSTANT_LOOP_ANNOTATION
			for (uint i = 0; i < sc_penumbra_shadow_samples(); i++) {
				vec2 disk = disk_rotation * SHADOW_KERNEL_PENUMBRA(i).xy;
				vec3 pos = local_vert + tangent * disk.x + bitangent * disk.y;

				pos = normalize(pos);
				pos = normalize(pos + normal_bias);

				vec4 uv_rect = base_uv_rect;

				if (pos.z >= 0.0) {
					uv_rect.xy += flip_offset;
				}

				pos.z = 1.0 + abs(pos.z);
				pos.xy /= pos.z;

				pos.xy = pos.xy * 0.5 + 0.5;
				pos.xy = uv_rect.xy + pos.xy * uv_rect.zw;
				shadow += half(textureProj(sampler2DShadow(shadow_atlas, shadow_sampler), vec4(pos.xy, z_norm, 1.0)));
			}

			shadow /= half(sc_penumbra_shadow_samples());
			shadow = mix(half(1.0), shadow, half(omni_lights.data[idx].shadow_opacity));

		} else {
			//no blockers found, so no shadow
			shadow = half(1.0);
		}
	} else {
		vec4 uv_rect = base_uv_rect;

		vec3 shadow_sample = normalize(shadow_dir + normal_bias);
		if (shadow_sample.z >= 0.0) {
			uv_rect.xy += flip_offset;
			flip_offset *= -1.0;
		}

		shadow_sample.z = 1.0 + abs(shadow_sample.z);
		vec2 pos = shadow_sample.xy / shadow_sample.z;
		float depth = shadow_len - omni_lights.data[idx].shadow_bias;
		depth *= omni_lights.data[idx].inv_radius;
		depth = 1.0 - depth;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		float blocker_depth = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), uv_rect.xy + (pos * 0.5 + 0.5) * uv_rect.zw, 0.0).r;
		if (blocker_depth > depth) {
			r_blocker_distance = max(shadow_len - (1.0 - blocker_depth) / omni_lights.data[idx].inv_radius, 0.0);
		}
#endif
		shadow = mix(half(1.0), sample_omni_pcf_shadow(shadow_atlas, omni_lights.data[idx].soft_shadow_scale / shadow_sample.z, pos, uv_rect, flip_offset, depth, taa_frame_count), half(omni_lights.data[idx].shadow_opacity));
	}
	return shadow;
}

// Returns the shadow of a spot light, with its shadow opacity applied.
half light_process_spot_shadow(uint idx, vec3 vertex, hvec3 normal, vec3 light_rel_vec, float light_length, hvec3 light_rel_vec_norm, float taa_frame_count, out float r_blocker_distance) {
	vec3 spot_dir = spot_lights.data[idx].direction;
	half shadow = half(1.0);
	r_blocker_distance = 0.0;
	vec3 normal_bias = vec3(normal) * light_length * spot_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(normal, light_rel_vec_norm)));

	//there is a shadowmap
	vec4 v = vec4(vertex + normal_bias, 1.0);

	vec4 splane = (spot_lights.data[idx].shadow_matrix * v);
	splane.z += spot_lights.data[idx].shadow_bias;
	splane /= splane.w;

	if (sc_use_light_soft_shadows() && spot_lights.data[idx].soft_shadow_size > 0.0) {
		//soft shadow

		//find blocker
		float z_norm = dot(spot_dir, -light_rel_vec) * spot_lights.data[idx].inv_radius;

		vec2 shadow_uv = splane.xy * spot_lights.data[idx].atlas_rect.zw + spot_lights.data[idx].atlas_rect.xy;

		float blocker_count = 0.0;
		float blocker_average = 0.0;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		// The search also finds the receiver's own surface next to it, so the blocker that casts the shadow
		// is the one nearest to the light, not the average.
		float blocker_nearest = 0.0;
#endif

		mat2 disk_rotation;
		{
			float r = SHADOW_DISK_ANGLE(taa_frame_count);
			float sr = sin(r);
			float cr = cos(r);
			disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
		}

		float uv_size = spot_lights.data[idx].soft_shadow_size * z_norm * spot_lights.data[idx].soft_shadow_scale;
		vec2 clamp_max = spot_lights.data[idx].atlas_rect.xy + spot_lights.data[idx].atlas_rect.zw;

		SPEC_CONSTANT_LOOP_ANNOTATION
		for (uint i = 0; i < sc_penumbra_shadow_samples(); i++) {
			vec2 suv = shadow_uv + (disk_rotation * SHADOW_KERNEL_PENUMBRA(i).xy) * uv_size;
			suv = clamp(suv, spot_lights.data[idx].atlas_rect.xy, clamp_max);
			float d = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), suv, 0.0).r;
			if (d > splane.z) {
				blocker_average += d;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
				blocker_nearest = max(blocker_nearest, d);
#endif
				blocker_count += 1.0;
			}
		}

		if (blocker_count > 0.0) {
			//blockers found, do soft shadow
			blocker_average /= blocker_count;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			// The shadow map is a perspective projection, so unproject the blocker instead of linearizing its depth.
			vec4 blocker = inverse(spot_lights.data[idx].shadow_matrix) * vec4(splane.xy, blocker_nearest, 1.0);
			r_blocker_distance = distance(vertex, blocker.xyz / blocker.w);
#endif
			float penumbra = (-z_norm + blocker_average) / (1.0 - blocker_average);
			uv_size *= penumbra;

			shadow = half(0.0);

			SPEC_CONSTANT_LOOP_ANNOTATION
			for (uint i = 0; i < sc_penumbra_shadow_samples(); i++) {
				vec2 suv = shadow_uv + (disk_rotation * SHADOW_KERNEL_PENUMBRA(i).xy) * uv_size;
				suv = clamp(suv, spot_lights.data[idx].atlas_rect.xy, clamp_max);
				shadow += half(textureProj(sampler2DShadow(shadow_atlas, shadow_sampler), vec4(suv, splane.z, 1.0)));
			}

			shadow /= half(sc_penumbra_shadow_samples());
			shadow = mix(half(1.0), shadow, half(spot_lights.data[idx].shadow_opacity));

		} else {
			//no blockers found, so no shadow
			shadow = half(1.0);
		}
	} else {
		//hard shadow
		vec3 shadow_uv = vec3(splane.xy * spot_lights.data[idx].atlas_rect.zw + spot_lights.data[idx].atlas_rect.xy, splane.z);
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		float blocker_depth = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), shadow_uv.xy, 0.0).r;
		if (blocker_depth > splane.z) {
			vec4 blocker = inverse(spot_lights.data[idx].shadow_matrix) * vec4(splane.xy, blocker_depth, 1.0);
			r_blocker_distance = distance(vertex, blocker.xyz / blocker.w);
		}
#endif
		shadow = mix(half(1.0), sample_pcf_shadow(shadow_atlas, spot_lights.data[idx].soft_shadow_scale * scene_data_block.data.shadow_atlas_pixel_size, shadow_uv, taa_frame_count), half(spot_lights.data[idx].shadow_opacity));
	}
	return shadow;
}

// The rect of cell p_cell of the area light's shadow map, which holds the shadow from that cell of a grid over the
// light, see RendererLightStorage::area_light_get_shadow_cell_rect(). The middle cell is the light's center.
vec4 area_shadow_cell_rect(uint p_idx, uint p_cell) {
	uint grid = area_lights.data[p_idx].area_shadow_grid;
	vec4 rect = area_lights.data[p_idx].atlas_rect;
	if (grid <= 1) {
		return rect;
	}
	// The cells are whole pixels, like their rects in the atlas.
	vec2 pixel_size = scene_data_block.data.shadow_atlas_pixel_size;
	vec2 cell_size = floor(round(rect.zw / pixel_size) / float(grid)) * pixel_size;
	return vec4(rect.xy + vec2(p_cell % grid, p_cell / grid) * cell_size, cell_size);
}

// The center of cell p_cell of the grid over the area light, in the light's space, see
// RendererLightStorage::area_light_get_shadow_cell_offset().
vec3 area_shadow_cell_offset(uint p_idx, uint p_cell) {
	uint grid = area_lights.data[p_idx].area_shadow_grid;
	if (grid <= 1) {
		return vec3(0.0);
	}
	vec2 area_size = vec2(length(area_lights.data[p_idx].area_width), length(area_lights.data[p_idx].area_height));
	vec2 uv = (vec2(p_cell % grid, p_cell / grid) + 0.5) / float(grid) * 2.0 - 1.0;
	return vec3(uv * 0.5 * area_size, dot(area_lights.data[p_idx].area_curvature, uv * uv));
}

// The depth of the receiver's plane in the direction p_dir from an area light, in its shadow map's encoding.
// Filter samples compared with it don't count the receiver's own surface as a blocker, which a wide filter
// would at grazing angles. The distance is kept within a factor of 2 of the receiver's, as the plane leaves
// the surface away from the receiver.
float area_shadow_receiver_depth(vec3 p_local_vert, vec3 p_local_normal, vec3 p_dir, float p_shadow_len, float p_inv_range) {
	float facing = dot(p_dir, p_local_normal);
	float t = facing < -0.01 ? dot(p_local_vert, p_local_normal) / facing : p_shadow_len;
	return 1.0 - clamp(t, p_shadow_len * 0.5, p_shadow_len * 2.0) * p_inv_range;
}

// Returns the shadow of an area light as seen from cell p_cell of its shadow map, with its shadow opacity applied.
// The soft shadow's penumbra is that of a light of size p_soft_size there.
half area_shadow_process_cell(uint idx, vec3 vertex, hvec3 normal, float taa_frame_count, uint p_cell, float p_soft_size, out float r_blocker_distance) {
	half shadow = half(1.0);
	r_blocker_distance = 0.0;
	// there is a shadowmap
	vec2 texel_size = scene_data_block.data.shadow_atlas_pixel_size;
	vec4 base_uv_rect = area_shadow_cell_rect(idx, p_cell);
	base_uv_rect.xy += texel_size;
	base_uv_rect.zw -= texel_size * 2.0;

	vec3 local_vert = (area_lights.data[idx].shadow_matrix * vec4(vertex, 1.0)).xyz - area_shadow_cell_offset(idx, p_cell);

	float shadow_len = length(local_vert); //need to remember shadow len from here
	vec3 shadow_dir = normalize(local_vert);

	vec3 local_normal = normalize(mat3(area_lights.data[idx].shadow_matrix) * vec3(normal));
	vec3 normal_bias = local_normal * area_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(local_normal, shadow_dir)));

	float inv_center_range = area_lights.data[idx].cone_attenuation;

	if (sc_use_light_soft_shadows() && p_soft_size > 0.0) {
		//soft shadow

		//find blocker

		float blocker_count = 0.0;
		float blocker_average = 0.0;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		// The search also finds the receiver's own surface next to it, so the blocker that casts the shadow
		// is the one nearest to the light, not the average.
		float blocker_nearest = 0.0;
#endif

		mat2 disk_rotation;
		{
			float r = SHADOW_DISK_ANGLE(taa_frame_count);
			float sr = sin(r);
			float cr = cos(r);
			disk_rotation = mat2(vec2(cr, -sr), vec2(sr, cr));
		}

		vec3 basis_normal = shadow_dir;
		vec3 v0 = abs(basis_normal.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
		vec3 tangent = normalize(cross(v0, basis_normal));
		vec3 bitangent = normalize(cross(tangent, basis_normal));
		float z_norm = 1.0 - shadow_len * inv_center_range;

		tangent *= p_soft_size * area_lights.data[idx].soft_shadow_scale;
		bitangent *= p_soft_size * area_lights.data[idx].soft_shadow_scale;

		SPEC_CONSTANT_LOOP_ANNOTATION
		for (uint i = 0; i < sc_penumbra_shadow_samples(); i++) {
			vec2 disk = disk_rotation * SHADOW_KERNEL_PENUMBRA(i).xy;

			vec3 pos = local_vert + tangent * disk.x + bitangent * disk.y;

			pos = normalize(pos);
			float z_receiver = area_shadow_receiver_depth(local_vert, local_normal, pos, shadow_len, inv_center_range);

			vec4 uv_rect = base_uv_rect;

			pos.z = 1.0 + abs(pos.z);
			pos.xy /= pos.z;

			pos.xy = pos.xy * 0.5 + 0.5;
			pos.xy = uv_rect.xy + pos.xy * uv_rect.zw;

			float d = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), pos.xy, 0.0).r;
			if (d > z_receiver) {
				blocker_average += d;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
				blocker_nearest = max(blocker_nearest, d);
#endif
				blocker_count += 1.0;
			}
		}

		if (blocker_count > 0.0) {
			//blockers found, do soft shadow
			blocker_average /= blocker_count;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			r_blocker_distance = max(shadow_len - (1.0 - blocker_nearest) / inv_center_range, 0.0);
#endif
			float penumbra = (-z_norm + blocker_average) / (1.0 - blocker_average);
			tangent *= penumbra;
			bitangent *= penumbra;

			float depth_bias = inv_center_range * area_lights.data[idx].shadow_bias;

			shadow = half(0.0);

			SPEC_CONSTANT_LOOP_ANNOTATION
			for (uint i = 0; i < sc_penumbra_shadow_samples(); i++) {
				vec2 disk = disk_rotation * SHADOW_KERNEL_PENUMBRA(i).xy;
				vec3 pos = local_vert + tangent * disk.x + bitangent * disk.y;

				pos = normalize(pos);
				float z_receiver = area_shadow_receiver_depth(local_vert, local_normal, pos, shadow_len, inv_center_range) + depth_bias;
				pos = normalize(pos + normal_bias);

				vec4 uv_rect = base_uv_rect;

				pos.z = 1.0 + abs(pos.z);
				pos.xy /= pos.z;

				pos.xy = pos.xy * 0.5 + 0.5;
				pos.xy = uv_rect.xy + pos.xy * uv_rect.zw;
				shadow += half(textureProj(sampler2DShadow(shadow_atlas, shadow_sampler), vec4(pos.xy, z_receiver, 1.0)));
			}

			shadow /= half(sc_penumbra_shadow_samples());
			shadow = mix(half(1.0), shadow, half(area_lights.data[idx].shadow_opacity));

		} else {
			//no blockers found, so no shadow
			shadow = half(1.0);
		}
	} else {
		vec4 uv_rect = base_uv_rect;

		vec3 shadow_sample = normalize(shadow_dir + normal_bias);

		shadow_sample.z = 1.0 + abs(shadow_sample.z);
		vec2 pos = shadow_sample.xy / shadow_sample.z;
		float depth = shadow_len - area_lights.data[idx].shadow_bias;
		depth *= inv_center_range;
		depth = 1.0 - depth;
#ifdef SHADOW_BLOCKER_DISTANCE_USED
		float blocker_depth = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), uv_rect.xy + (pos * 0.5 + 0.5) * uv_rect.zw, 0.0).r;
		if (blocker_depth > depth) {
			r_blocker_distance = max(shadow_len - (1.0 - blocker_depth) / inv_center_range, 0.0);
		}
#endif
		shadow = mix(half(1.0), sample_omni_pcf_shadow(shadow_atlas, area_lights.data[idx].soft_shadow_scale / shadow_sample.z, pos, uv_rect, vec2(0), depth, taa_frame_count), half(area_lights.data[idx].shadow_opacity));
	}
	return shadow;
}

// Returns the shadow of an area light, with its shadow opacity applied.
half light_process_area_shadow(uint idx, vec3 vertex, hvec3 normal, float taa_frame_count, out float r_blocker_distance) {
	// The middle cell's map is rendered from the light's center.
	uint grid = area_lights.data[idx].area_shadow_grid;
	return area_shadow_process_cell(idx, vertex, normal, taa_frame_count, (grid * grid) / 2, area_lights.data[idx].soft_shadow_size, r_blocker_distance);
}

#ifdef AREA_SHADOW_SAMPLED_USED

// The diffuse light that a cell centered on p_cell_center casts on a receiver at p_local_vert facing p_local_normal,
// in the light's space, up to a constant: the cosines at both ends over the squared distance. The light shines
// along -Z.
float area_shadow_cell_weight(vec3 p_cell_center, vec3 p_local_vert, vec3 p_local_normal) {
	vec3 to_receiver = p_local_vert - p_cell_center;
	float distance_squared = max(dot(to_receiver, to_receiver), 1e-6);
	float cos_light = max(-to_receiver.z, 0.0);
	float cos_receiver = max(-dot(to_receiver, p_local_normal), 0.0);
	return cos_light * cos_receiver / (distance_squared * distance_squared);
}

// Returns the shadow of an area light whose shadow map holds the shadows from a grid of cells over the light, as
// seen from one cell, picked with p_noise (0 to 1) in proportion to the light the cell casts on the receiver without
// shadows. Averaged over frames, it converges to the shadow weighted by the light of each part of the light, which
// is the shadow that multiplies the unshadowed light exactly: see Heitz, Hill and McGuire, "Combining Analytic
// Direct Illumination and Stochastic Shadows" (2018). Each cell's penumbra is that of a disk the size of the cell.
half light_process_area_shadow_sampled(uint idx, vec3 vertex, hvec3 normal, float taa_frame_count, float p_noise, out float r_blocker_distance) {
	// The grid is a constant, so the loops below unroll and the weights stay in registers.
	if (area_lights.data[idx].area_shadow_grid != AREA_SHADOW_GRID) {
		return light_process_area_shadow(idx, vertex, normal, taa_frame_count, r_blocker_distance);
	}

	vec3 local_vert = (area_lights.data[idx].shadow_matrix * vec4(vertex, 1.0)).xyz;
	vec3 local_normal = normalize(mat3(area_lights.data[idx].shadow_matrix) * vec3(normal));

	// The cells' centers are computed like area_shadow_cell_offset(), from values read once.
	vec2 area_size = vec2(length(area_lights.data[idx].area_width), length(area_lights.data[idx].area_height));
	vec2 curvature = area_lights.data[idx].area_curvature;
	// The radius of a disk with the cell's area, made 1.5 times larger: the disks of the cells then overlap enough
	// to blend into one penumbra, instead of showing the steps between the cells.
	float cell_radius = 1.5 * sqrt(area_size.x * area_size.y / M_PI) / float(AREA_SHADOW_GRID);

	// The running sums of the weights.
	float cumulative[AREA_SHADOW_GRID * AREA_SHADOW_GRID];
	float total = 0.0;
	for (uint cell = 0; cell < AREA_SHADOW_GRID * AREA_SHADOW_GRID; cell++) {
		vec2 uv = (vec2(cell % AREA_SHADOW_GRID, cell / AREA_SHADOW_GRID) + 0.5) / float(AREA_SHADOW_GRID) * 2.0 - 1.0;
		total += area_shadow_cell_weight(vec3(uv * 0.5 * area_size, dot(curvature, uv * uv)), local_vert, local_normal);
		cumulative[cell] = total;
	}

	// The cells differ most in the penumbra. Picking AREA_SHADOW_CELL_SAMPLES of them with evenly spaced values
	// takes cells from different parts of the light in the same frame, which hides more of the difference.
	half shadow = half(0.0);
	r_blocker_distance = 0.0;
	for (uint i = 0; i < AREA_SHADOW_CELL_SAMPLES; i++) {
		// The picked cell is the first whose running sum passes the target.
		float target = fract(p_noise + float(i) / float(AREA_SHADOW_CELL_SAMPLES)) * total;
		uint picked = 0;
		for (uint cell = 0; cell < AREA_SHADOW_GRID * AREA_SHADOW_GRID - 1; cell++) {
			picked += cumulative[cell] <= target ? 1 : 0;
		}
		float blocker_distance;
		shadow += area_shadow_process_cell(idx, vertex, normal, taa_frame_count, picked, cell_radius, blocker_distance);
		r_blocker_distance = max(r_blocker_distance, blocker_distance);
	}
	return shadow / half(AREA_SHADOW_CELL_SAMPLES);
}

#endif // AREA_SHADOW_SAMPLED_USED

#ifdef DIRECTIONAL_SHADOW_PROCESS_USED

// Returns the shadow of directional light i, before its fade, shadow opacity and screen-space contact shadows.
// geo_normal is the interpolated vertex normal, not the normal-mapped one.
float light_process_directional_shadow(uint i, vec3 vertex, vec3 geo_normal, float taa_frame_count, out float r_blocker_distance) {
	float shadow = 1.0;
	r_blocker_distance = 0.0;
	float blocker_depth;
	float depth_z = -vertex.z;
	vec3 light_dir = directional_lights.data[i].direction;
	vec3 base_normal_bias = geo_normal * (1.0 - max(0.0, dot(light_dir, -geo_normal)));

#define BIAS_FUNC(m_var, m_idx) \
	m_var.xyz += light_dir * directional_lights.data[i].shadow_bias[m_idx]; \
	vec3 normal_bias = base_normal_bias * directional_lights.data[i].shadow_normal_bias[m_idx]; \
	normal_bias -= light_dir * dot(light_dir, normal_bias); \
	m_var.xyz += normal_bias;

	//version with soft shadows, more expensive
	if (sc_use_directional_soft_shadows() && directional_lights.data[i].softshadow_angle > 0) {
		uint blend_count = 0;
		const uint blend_max = directional_lights.data[i].blend_splits ? 2 : 1;

		if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 0)

			vec4 pssm_coord = (directional_lights.data[i].shadow_matrix1 * v);
			pssm_coord /= pssm_coord.w;

			float range_pos = dot(directional_lights.data[i].direction, v.xyz);
			float range_begin = directional_lights.data[i].shadow_range_begin.x;
			float test_radius = (range_pos - range_begin) * directional_lights.data[i].softshadow_angle;
			vec2 tex_scale = directional_lights.data[i].uv_scale1 * test_radius;
			shadow = sample_directional_soft_shadow(directional_shadow_atlas, pssm_coord.xyz, tex_scale * directional_lights.data[i].soft_shadow_scale, taa_frame_count, blocker_depth);
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			if (blend_count == 0 && blocker_depth > 0.0) {
				// Directional shadow maps store depth linearly over the split's range.
				r_blocker_distance = (blocker_depth - pssm_coord.z) * directional_lights.data[i].shadow_z_range.x;
			}
#endif
			blend_count++;
		}

		if (blend_count < blend_max && depth_z < directional_lights.data[i].shadow_split_offsets.y) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 1)

			vec4 pssm_coord = (directional_lights.data[i].shadow_matrix2 * v);
			pssm_coord /= pssm_coord.w;

			float range_pos = dot(directional_lights.data[i].direction, v.xyz);
			float range_begin = directional_lights.data[i].shadow_range_begin.y;
			float test_radius = (range_pos - range_begin) * directional_lights.data[i].softshadow_angle;
			vec2 tex_scale = directional_lights.data[i].uv_scale2 * test_radius;
			float s = sample_directional_soft_shadow(directional_shadow_atlas, pssm_coord.xyz, tex_scale * directional_lights.data[i].soft_shadow_scale, taa_frame_count, blocker_depth);
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			if (blend_count == 0 && blocker_depth > 0.0) {
				// Directional shadow maps store depth linearly over the split's range.
				r_blocker_distance = (blocker_depth - pssm_coord.z) * directional_lights.data[i].shadow_z_range.y;
			}
#endif

			if (blend_count == 0) {
				shadow = s;
			} else {
				//blend
				float blend = smoothstep(0.0, directional_lights.data[i].shadow_split_offsets.x, depth_z);
				shadow = mix(shadow, s, blend);
			}

			blend_count++;
		}

		if (blend_count < blend_max && depth_z < directional_lights.data[i].shadow_split_offsets.z) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 2)

			vec4 pssm_coord = (directional_lights.data[i].shadow_matrix3 * v);
			pssm_coord /= pssm_coord.w;

			float range_pos = dot(directional_lights.data[i].direction, v.xyz);
			float range_begin = directional_lights.data[i].shadow_range_begin.z;
			float test_radius = (range_pos - range_begin) * directional_lights.data[i].softshadow_angle;
			vec2 tex_scale = directional_lights.data[i].uv_scale3 * test_radius;
			float s = sample_directional_soft_shadow(directional_shadow_atlas, pssm_coord.xyz, tex_scale * directional_lights.data[i].soft_shadow_scale, taa_frame_count, blocker_depth);
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			if (blend_count == 0 && blocker_depth > 0.0) {
				// Directional shadow maps store depth linearly over the split's range.
				r_blocker_distance = (blocker_depth - pssm_coord.z) * directional_lights.data[i].shadow_z_range.z;
			}
#endif

			if (blend_count == 0) {
				shadow = s;
			} else {
				//blend
				float blend = smoothstep(directional_lights.data[i].shadow_split_offsets.x, directional_lights.data[i].shadow_split_offsets.y, depth_z);
				shadow = mix(shadow, s, blend);
			}

			blend_count++;
		}

		if (blend_count < blend_max && depth_z < directional_lights.data[i].shadow_split_offsets.w) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 3)

			vec4 pssm_coord = (directional_lights.data[i].shadow_matrix4 * v);
			pssm_coord /= pssm_coord.w;

			float range_pos = dot(directional_lights.data[i].direction, v.xyz);
			float range_begin = directional_lights.data[i].shadow_range_begin.w;
			float test_radius = (range_pos - range_begin) * directional_lights.data[i].softshadow_angle;
			vec2 tex_scale = directional_lights.data[i].uv_scale4 * test_radius;
			float s = sample_directional_soft_shadow(directional_shadow_atlas, pssm_coord.xyz, tex_scale * directional_lights.data[i].soft_shadow_scale, taa_frame_count, blocker_depth);
#ifdef SHADOW_BLOCKER_DISTANCE_USED
			if (blend_count == 0 && blocker_depth > 0.0) {
				// Directional shadow maps store depth linearly over the split's range.
				r_blocker_distance = (blocker_depth - pssm_coord.z) * directional_lights.data[i].shadow_z_range.w;
			}
#endif

			if (blend_count == 0) {
				shadow = s;
			} else {
				//blend
				float blend = smoothstep(directional_lights.data[i].shadow_split_offsets.y, directional_lights.data[i].shadow_split_offsets.z, depth_z);
				shadow = mix(shadow, s, blend);
			}
		}

	} else { //no soft shadows

		vec4 pssm_coord;
		float blur_factor;

		if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 0)

			pssm_coord = (directional_lights.data[i].shadow_matrix1 * v);
			blur_factor = 1.0;
		} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 1)

			pssm_coord = (directional_lights.data[i].shadow_matrix2 * v);
			// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
			blur_factor = directional_lights.data[i].shadow_split_offsets.x / directional_lights.data[i].shadow_split_offsets.y;
		} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 2)

			pssm_coord = (directional_lights.data[i].shadow_matrix3 * v);
			// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
			blur_factor = directional_lights.data[i].shadow_split_offsets.x / directional_lights.data[i].shadow_split_offsets.z;
		} else {
			vec4 v = vec4(vertex, 1.0);

			BIAS_FUNC(v, 3)

			pssm_coord = (directional_lights.data[i].shadow_matrix4 * v);
			// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
			blur_factor = directional_lights.data[i].shadow_split_offsets.x / directional_lights.data[i].shadow_split_offsets.w;
		}

		pssm_coord /= pssm_coord.w;

#ifdef SHADOW_BLOCKER_DISTANCE_USED
		{
			int split = depth_z < directional_lights.data[i].shadow_split_offsets.x ? 0 : (depth_z < directional_lights.data[i].shadow_split_offsets.y ? 1 : (depth_z < directional_lights.data[i].shadow_split_offsets.z ? 2 : 3));
			blocker_depth = textureLod(sampler2D(directional_shadow_atlas, SAMPLER_LINEAR_CLAMP), pssm_coord.xy, 0.0).r;
			if (blocker_depth > pssm_coord.z) {
				r_blocker_distance = (blocker_depth - pssm_coord.z) * directional_lights.data[i].shadow_z_range[split];
			}
		}
#endif

		shadow = sample_directional_pcf_shadow(directional_shadow_atlas, scene_data_block.data.directional_shadow_pixel_size * directional_lights.data[i].soft_shadow_scale * (blur_factor + (1.0 - blur_factor) * float(directional_lights.data[i].blend_splits)), pssm_coord, taa_frame_count);

		if (directional_lights.data[i].blend_splits) {
			float pssm_blend;
			float blur_factor2;

			if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
				vec4 v = vec4(vertex, 1.0);
				BIAS_FUNC(v, 1)
				pssm_coord = (directional_lights.data[i].shadow_matrix2 * v);
				pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.x - directional_lights.data[i].shadow_split_offsets.x * 0.1, directional_lights.data[i].shadow_split_offsets.x, depth_z);
				// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
				blur_factor2 = directional_lights.data[i].shadow_split_offsets.x / directional_lights.data[i].shadow_split_offsets.y;
			} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
				vec4 v = vec4(vertex, 1.0);
				BIAS_FUNC(v, 2)
				pssm_coord = (directional_lights.data[i].shadow_matrix3 * v);
				pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.y - directional_lights.data[i].shadow_split_offsets.y * 0.1, directional_lights.data[i].shadow_split_offsets.y, depth_z);
				// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
				blur_factor2 = directional_lights.data[i].shadow_split_offsets.x / directional_lights.data[i].shadow_split_offsets.z;
			} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
				vec4 v = vec4(vertex, 1.0);
				BIAS_FUNC(v, 3)
				pssm_coord = (directional_lights.data[i].shadow_matrix4 * v);
				pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.z - directional_lights.data[i].shadow_split_offsets.z * 0.1, directional_lights.data[i].shadow_split_offsets.z, depth_z);
				// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
				blur_factor2 = directional_lights.data[i].shadow_split_offsets.x / directional_lights.data[i].shadow_split_offsets.w;
			} else {
				pssm_blend = 0.0; //if no blend, same coord will be used (divide by z will result in same value, and already cached)
				blur_factor2 = 1.0;
			}

			pssm_coord /= pssm_coord.w;

			float shadow2 = sample_directional_pcf_shadow(directional_shadow_atlas, scene_data_block.data.directional_shadow_pixel_size * directional_lights.data[i].soft_shadow_scale * (blur_factor2 + (1.0 - blur_factor2) * float(directional_lights.data[i].blend_splits)), pssm_coord, taa_frame_count);
			shadow = mix(shadow, shadow2, pssm_blend);
		}
	}

#undef BIAS_FUNC

	return shadow;
}

#endif // DIRECTIONAL_SHADOW_PROCESS_USED

#endif // SHADOWS_DISABLED

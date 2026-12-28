/**
 * @file animation_system.cpp
 * @brief 
 */

#include "animation_system.hpp"
#include <utility>
#include <algorithm>

AnimationSystem::AnimationSystem(MTL::Device *device)
{
    if (device)
    {
        for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
        {
            skinning_buffers[i] = device->newBuffer(
                Config::MAX_TOTAL_BONES * sizeof(matrix_float4x4), 
                MTL::ResourceStorageModeShared);
        }
    }
}

AnimationSystem::~AnimationSystem()
{
    for (SkeletonDescription *skeleton : skeletons)
    {
        delete skeleton;
    }

    for (SkinBindingDescription *skin_binding : skin_bindings)
    {
        delete skin_binding;
    }

    for (AnimationClipDescription *clip : clips)
    {
        delete clip;
    }

    for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
    {
        if (skinning_buffers[i])
        {
            skinning_buffers[i]->release();
            skinning_buffers[i] = nullptr;
        }
    }
}

SkeletonHandle AnimationSystem::add_skeleton(SkeletonDescription description)
{
    SkeletonRenderThreadInputBufferEntry entry;
    largest_skeleton_handle++;
    entry.handle = largest_skeleton_handle;
    entry.description = new SkeletonDescription(std::move(description));

    skeleton_buffer_manager.add_to_additions_input_buffer(&entry, 1, largest_skeleton_handle);
    return entry.handle;
}

SkinBindingHandle AnimationSystem::add_skin_binding(SkinBindingDescription description)
{
    SkinBindingRenderThreadInputBufferEntry entry;
    largest_skin_binding_handle++;
    entry.handle = largest_skin_binding_handle;
    entry.description = new SkinBindingDescription(std::move(description));

    skin_binding_buffer_manager.add_to_additions_input_buffer(&entry, 1, largest_skin_binding_handle);
    return entry.handle;
}

ClipHandle AnimationSystem::add_clip(AnimationClipDescription description)
{
    ClipRenderThreadInputBufferEntry entry;
    largest_clip_handle++;
    entry.handle = largest_clip_handle;
    entry.description = new AnimationClipDescription(std::move(description));
    
    clip_buffer_manager.add_to_additions_input_buffer(&entry, 1, largest_clip_handle);
    return entry.handle;
}

AnimationInstanceHandle AnimationSystem::add_instance(SkeletonHandle skeleton, SkinBindingHandle skin_binding)
{
    AnimationInstanceRenderThreadInputBufferEntry entry;
    entry.skeleton = skeleton;
    entry.skin_binding = skin_binding;

    if (!free_instance_handles.empty())
    {
        entry.handle = free_instance_handles.back();
        free_instance_handles.pop_back();
    }
    else
    {
        largest_instance_handle++;
        entry.handle = largest_instance_handle;
    }

    instance_buffer_manager.add_to_additions_input_buffer(&entry, 1, largest_instance_handle);
    return entry.handle;
}

void AnimationSystem::remove_instance(AnimationInstanceHandle instance)
{
    free_instance_handles.push_back(instance);
    instance_buffer_manager.add_to_removals_input_buffer(&instance, 1);
}

void AnimationSystem::add_playback_update(PlaybackUpdateEntry entry)
{
    ThreadCommunication::add_to_buffer(playback_updates_input_buffer, &entry, 1);
}

void AnimationSystem::play(AnimationInstanceHandle instance, ClipHandle clip, const bool loop)
{
    add_playback_update({ .handle = instance, .type = PlaybackUpdateType::Play, .clip = clip, .loop = loop });
}

void AnimationSystem::stop(AnimationInstanceHandle instance)
{
    add_playback_update({ .handle = instance, .type = PlaybackUpdateType::Stop });
}

void AnimationSystem::set_playback_speed(AnimationInstanceHandle instance, const float speed)
{
    add_playback_update({ .handle = instance, .type = PlaybackUpdateType::SetPlaybackSpeed, .playback_speed = speed });
}

template<typename Description, typename Entry, typename Handle>
static void store_descriptions(std::vector<Description*>& storage, Entry *entries, size_t count, Handle max_handle)
{
    if (count > 0 && max_handle >= storage.size())
    {
        storage.resize(max_handle + 1, nullptr);
    }

    for (size_t i = 0; i < count; ++i)
    {
        storage[entries[i].handle] = entries[i].description;
    }

    delete[] entries;
}

void AnimationSystem::drain_input_buffers()
{
    AnimationInstanceHandle *removed_instances = nullptr;
    size_t removed_instance_count = 0;
    instance_buffer_manager.drain_removals_input_buffer(&removed_instances, &removed_instance_count);

    PlaybackUpdateEntry *playback_updates = nullptr;
    size_t playback_update_count = 0;
    ThreadCommunication::drain_buffer(playback_updates_input_buffer, &playback_updates, &playback_update_count);

    AnimationInstanceRenderThreadInputBufferEntry *added_instances = nullptr;
    size_t added_instance_count = 0;
    AnimationInstanceHandle max_instance_handle = 0;
    instance_buffer_manager.drain_additions_input_buffer(&added_instances, &added_instance_count, &max_instance_handle);

    ClipRenderThreadInputBufferEntry *added_clips = nullptr;
    size_t added_clip_count = 0;
    ClipHandle max_clip_handle = 0;
    clip_buffer_manager.drain_additions_input_buffer(&added_clips, &added_clip_count, &max_clip_handle);

    SkinBindingRenderThreadInputBufferEntry *added_skin_bindings = nullptr;
    size_t added_skin_binding_count = 0;
    SkinBindingHandle max_skin_binding_handle = 0;
    skin_binding_buffer_manager.drain_additions_input_buffer(&added_skin_bindings, &added_skin_binding_count, &max_skin_binding_handle);

    SkeletonRenderThreadInputBufferEntry *added_skeletons = nullptr;
    size_t added_skeleton_count = 0;
    SkeletonHandle max_skeleton_handle = 0;
    skeleton_buffer_manager.drain_additions_input_buffer(&added_skeletons, &added_skeleton_count, &max_skeleton_handle);

    store_descriptions(skeletons, added_skeletons, added_skeleton_count, max_skeleton_handle);
    store_descriptions(skin_bindings, added_skin_bindings, added_skin_binding_count, max_skin_binding_handle);
    store_descriptions(clips, added_clips, added_clip_count, max_clip_handle);

    if (added_instance_count > 0 && max_instance_handle >= instances.size())
    {
        instances.resize(max_instance_handle + 1);
    }
    
    for (size_t i = 0; i < added_instance_count; ++i)
    {
        AnimationInstance instance;
        uint32_t joint_count = skeletons[added_instances[i].skeleton]->joint_count;

        auto range = skinning_allocator.alloc(joint_count);
        if (range)
        {
            instance.skeleton = added_instances[i].skeleton;
            instance.skin_binding = added_instances[i].skin_binding;
            instance.joint_model_matrices.resize(joint_count);
            instance.skinning_matrices.resize(joint_count, matrix_identity_float4x4);
            instance.skinning_range = *range;
            instance.dirty_frames = Config::MAX_FRAMES_IN_FLIGHT;
        }

        instances[added_instances[i].handle] = std::move(instance);
    }

    for (size_t i = 0; i < playback_update_count; ++i)
    {
        AnimationInstance& context = instances[playback_updates[i].handle];

        switch (playback_updates[i].type)
        {
            case PlaybackUpdateType::Play:
                context.clip = playback_updates[i].clip;
                context.current_time = 0.0f;
                context.loops = playback_updates[i].loop;
                context.is_playing = true;
                break;
            case PlaybackUpdateType::Stop:
                context.is_playing = false;
                break;
            case PlaybackUpdateType::SetPlaybackSpeed:
                context.playback_speed = playback_updates[i].playback_speed;
                break;
        }
    }

    for (size_t i = 0; i < removed_instance_count; ++i)
    {
        AnimationInstance& instance = instances[removed_instances[i]];
        if (instance.skeleton != INVALID_SKELETON_HANDLE)
        {
            skinning_allocator.free(instance.skinning_range);
            instance.skeleton = INVALID_SKELETON_HANDLE;
        }
    }

    delete[] removed_instances;
    delete[] playback_updates;
    delete[] added_instances;
}

void AnimationSystem::sample_track(
    const BakedJointTrack& track, 
    float time, 
    simd_float3& out_translation,
    simd_quatf& out_rotation,
    simd_float3& out_scale)
{
    const std::vector<BakedKeyframe>& keys = track.keyframes;
    
    auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const BakedKeyframe& k) 
    { 
        return t < k.time; 
    });

    size_t i1 = std::clamp<size_t>(it - keys.begin(), 1, keys.size() - 1);
    const BakedKeyframe& k0 = keys[i1 - 1];
    const BakedKeyframe& k1 = keys[i1];

    float t;

    if (k1.time - k0.time > 0.0f)
    {
        t = (time - k0.time) / (k1.time - k0.time);
    }
    else
    {
        t = 0.0f;
    }

    out_translation = simd_mix(k0.translation, k1.translation, t);
    out_rotation = quaternion_nlerp(k0.rotation, k1.rotation, t);
    out_scale = simd_mix(k0.scale, k1.scale, t);
}

void AnimationSystem::evaluate_joint(
    AnimationInstance& instance,
    const AnimationClipDescription& clip,
    const SkeletonDescription& skeleton,
    const SkinBindingDescription& binding,
    uint32_t joint_index)
{
    simd_float3 translation;
    simd_quatf rotation;
    simd_float3 scale;

    if (clip.joint_tracks[joint_index].keyframes.empty())
    {
        translation = skeleton.rest_translations[joint_index];
        rotation = skeleton.rest_rotations[joint_index];
        scale = skeleton.rest_scales[joint_index];
    }
    else
    {
        sample_track(
            clip.joint_tracks[joint_index], 
            instance.current_time, 
            translation,
            rotation,
            scale);
    }


    matrix_float4x4 local_matrix = matrix4x4_trs(translation, rotation, scale);

    uint32_t joint_parent = skeleton.parent_indices[joint_index];

    if (joint_parent == NO_JOINT_PARENT)
    {
        instance.joint_model_matrices[joint_index] = local_matrix;
    }
    else
    {
        instance.joint_model_matrices[joint_index] = 
            simd_mul(
                instance.joint_model_matrices[joint_parent], 
                local_matrix);
    }

    instance.skinning_matrices[joint_index] = 
        simd_mul(
            instance.joint_model_matrices[joint_index], 
            binding.inverse_bind_matrices[joint_index]);
}

bool animation_loaded(const AnimationInstance& instance)
{
    return instance.skeleton != INVALID_SKELETON_HANDLE 
        && instance.skin_binding != INVALID_SKIN_BINDING_HANDLE 
        && instance.clip != INVALID_CLIP_HANDLE;
}

float AnimationSystem::get_current_time(const AnimationInstanceHandle instance) const
{
    return instances[instance].current_time;
}

bool AnimationSystem::is_playing(const AnimationInstanceHandle instance) const
{
    return instances[instance].is_playing;
}

void AnimationSystem::update(float delta_time)
{
    for (AnimationInstance& instance : instances)
    {
        if (!animation_loaded(instance) || !instance.is_playing) continue;

        const AnimationClipDescription& clip = *clips[instance.clip];
        const SkeletonDescription& skeleton = *skeletons[instance.skeleton];
        const SkinBindingDescription& binding = *skin_bindings[instance.skin_binding];

        instance.current_time += delta_time * instance.playback_speed;

        if (instance.loops)
        {
            instance.current_time = std::fmod(instance.current_time, clip.duration);
        }
        else if (instance.current_time >= clip.duration)
        {
            instance.current_time = clip.duration;
            instance.is_playing = false;
        }

        for (uint32_t i = 0; i < skeleton.joint_count; ++i)
        {
            evaluate_joint(instance, clip, skeleton, binding, i);
        }

        instance.dirty_frames = Config::MAX_FRAMES_IN_FLIGHT;
    }
}

void AnimationSystem::update_skinning_buffer(uint8_t buffer_index)
{
    matrix_float4x4 *buffer_data = static_cast<matrix_float4x4*>(skinning_buffers[buffer_index]->contents());

    for (AnimationInstance& instance : instances)
    {
        if (instance.skeleton == INVALID_SKELETON_HANDLE || instance.dirty_frames == 0)
        {
            continue;
        }

        memcpy(
            buffer_data + instance.skinning_range.start,
            instance.skinning_matrices.data(),
            instance.skinning_matrices.size() * sizeof(matrix_float4x4));

        instance.dirty_frames--;
    }
}

MTL::Buffer *AnimationSystem::get_skinning_buffer(uint8_t buffer_index) const
{
    return skinning_buffers[buffer_index];
}

NS::UInteger AnimationSystem::get_skinning_buffer_offset(AnimationInstanceHandle instance) const
{
    return instances[instance].skinning_range.start * sizeof(matrix_float4x4);
}
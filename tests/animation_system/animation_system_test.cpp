/**
 * @file animation_system_test.cpp
 * @brief
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "core_systems/animation_system.hpp"
#include "animation_system_fixture.hpp"
#include <atomic>
#include <thread>

TEST_CASE("adding and removing instances recycles handles", "[animation]")
{
    AnimationSystem sys(nullptr);
    SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());

    auto a = sys.add_instance(skeleton, INVALID_SKIN_BINDING_HANDLE);
    (void)sys.add_instance(skeleton, INVALID_SKIN_BINDING_HANDLE);

    sys.remove_instance(a);

    auto c = sys.add_instance(skeleton, INVALID_SKIN_BINDING_HANDLE);
    REQUIRE(c == a);
}

TEST_CASE("one shot animation stops correctly", "[animation][playback]")
{
    AnimationSystem sys(nullptr);
    SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());
    SkinBindingHandle binding = sys.add_skin_binding(create_skin_binding(skeleton));
    AnimationInstanceHandle instance = sys.add_instance(skeleton, binding);

    AnimationClipDescription clip_description = { .skeleton = skeleton, .duration = 5.0f };
    clip_description.joint_tracks.resize(1);
    ClipHandle clip = sys.add_clip(clip_description);

    sys.play(instance, clip, false);
    sys.drain_input_buffers();

    sys.update(5.001f);

    REQUIRE_THAT(sys.get_current_time(instance), Catch::Matchers::WithinAbs(5.0f, 0.0001f));
    REQUIRE_FALSE(sys.is_playing(instance));
}

TEST_CASE("looping animation wraps time using mod", "[animation][playback]")
{
    AnimationSystem sys(nullptr);
    SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());
    SkinBindingHandle binding = sys.add_skin_binding(create_skin_binding(skeleton));
    AnimationInstanceHandle instance = sys.add_instance(skeleton, binding);

    AnimationClipDescription clip_description = { .skeleton = skeleton, .duration = 5.0f };
    clip_description.joint_tracks.resize(1);
    ClipHandle clip = sys.add_clip(clip_description);

    sys.play(instance, clip, true);
    sys.drain_input_buffers();
    sys.update(5.001f);

    REQUIRE_THAT(sys.get_current_time(instance), Catch::Matchers::WithinAbs(0.001f, 0.0001f));
    REQUIRE(sys.is_playing(instance));
}

TEST_CASE("playback speed scales time advancement correctly", "[animation][playback]")
{
    AnimationSystem sys(nullptr);
    SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());
    SkinBindingHandle binding = sys.add_skin_binding(create_skin_binding(skeleton));
    AnimationInstanceHandle instance = sys.add_instance(skeleton, binding);

    AnimationClipDescription clip_description = { .skeleton = skeleton, .duration = 5.0f };
    clip_description.joint_tracks.resize(1);
    ClipHandle clip = sys.add_clip(clip_description);

    sys.play(instance, clip, false);
    sys.set_playback_speed(instance, 0.5f);
    sys.drain_input_buffers();
    sys.update(1.0f);

    REQUIRE_THAT(sys.get_current_time(instance), Catch::Matchers::WithinAbs(0.5f, 0.0001f));
}

TEST_CASE("skinning buffer offset should align to allocator start index", "[animation][memory]")
{
    AnimationSystem sys(nullptr);
    SkeletonDescription skeleton_description = create_dummy_skeleton();
    skeleton_description.joint_count = 10;
    SkeletonHandle skeleton = sys.add_skeleton(skeleton_description);

    (void)sys.add_instance(skeleton, INVALID_SKIN_BINDING_HANDLE);
    auto b = sys.add_instance(skeleton, INVALID_SKIN_BINDING_HANDLE);
    sys.drain_input_buffers();

    REQUIRE(sys.get_skinning_buffer_offset(b) == 10 * sizeof(matrix_float4x4));
}

TEST_CASE("loading thread can add animations while the render thread drains and updates", "[animation][threading]")
{
    constexpr uint32_t COUNT = 200;
    AnimationSystem sys(nullptr);
    std::vector<AnimationInstanceHandle> instances(COUNT);
    std::atomic<bool> loading_done = false;

    std::thread loader([&]()
    {
        for (uint32_t i = 0; i < COUNT; ++i)
        {
            SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());
            SkinBindingHandle binding = sys.add_skin_binding(create_skin_binding(skeleton));
            AnimationInstanceHandle instance = sys.add_instance(skeleton, binding);

            AnimationClipDescription clip_description = { .skeleton = skeleton, .duration = 1.0f };
            clip_description.joint_tracks.resize(1);
            ClipHandle clip = sys.add_clip(clip_description);

            sys.play(instance, clip, true);
            instances[i] = instance;
        }
        loading_done = true;
    });

    while (!loading_done)
    {
        sys.drain_input_buffers();
        sys.update(0.016f);
    }
    loader.join();
    sys.drain_input_buffers();

    for (AnimationInstanceHandle instance : instances)
    {
        REQUIRE(sys.is_playing(instance));
    }
}


static const matrix_float4x4 &skinning_matrix(AnimationSystem &sys, AnimationInstanceHandle instance, uint8_t buffer_index)
{
    MTL::Buffer *buffer = sys.get_skinning_buffer(buffer_index);
    uint8_t *contents = static_cast<uint8_t*>(buffer->contents());
    return *reinterpret_cast<matrix_float4x4*>(contents + sys.get_skinning_buffer_offset(instance));
}

TEST_CASE("new instances write their bind pose to every skinning buffer", "[animation][memory]")
{
    MTL::Device *device = MTL::CreateSystemDefaultDevice();
    AnimationSystem sys(device);

    for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
    {
        memset(sys.get_skinning_buffer(i)->contents(), 0xFF, sys.get_skinning_buffer(i)->length());
    }

    SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());
    SkinBindingHandle binding = sys.add_skin_binding(create_skin_binding(skeleton));
    AnimationInstanceHandle instance = sys.add_instance(skeleton, binding);
    sys.drain_input_buffers();

    for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
    {
        sys.update(0.016f);
        sys.update_skinning_buffer(i);
    }

    for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
    {
        REQUIRE(simd_equal(skinning_matrix(sys, instance, i), matrix_identity_float4x4));
    }

    device->release();
}

TEST_CASE("a finished one shot clip writes its final pose to every skinning buffer", "[animation][memory]")
{
    MTL::Device *device = MTL::CreateSystemDefaultDevice();
    AnimationSystem sys(device);

    SkeletonHandle skeleton = sys.add_skeleton(create_dummy_skeleton());
    SkinBindingHandle binding = sys.add_skin_binding(create_skin_binding(skeleton));
    AnimationInstanceHandle instance = sys.add_instance(skeleton, binding);

    simd_quatf identity = simd_quaternion(simd_make_float4(0.0f, 0.0f, 0.0f, 1.0f));
    AnimationClipDescription clip_description = { .skeleton = skeleton, .duration = 1.0f };
    clip_description.joint_tracks.resize(1);
    clip_description.joint_tracks[0].keyframes = {
        { 0.0f, simd_make_float3(0.0f, 0.0f, 0.0f), identity, simd_make_float3(1.0f, 1.0f, 1.0f) },
        { 1.0f, simd_make_float3(2.0f, 0.0f, 0.0f), identity, simd_make_float3(1.0f, 1.0f, 1.0f) },
    };
    ClipHandle clip = sys.add_clip(clip_description);

    sys.play(instance, clip, false);
    sys.drain_input_buffers();

    const float frame_times[] = { 0.5f, 0.6f, 0.016f, 0.016f };
    for (uint8_t frame = 0; frame < 4; ++frame)
    {
        sys.update(frame_times[frame]);
        sys.update_skinning_buffer(frame % Config::MAX_FRAMES_IN_FLIGHT);
    }

    REQUIRE_FALSE(sys.is_playing(instance));
    for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
    {
        REQUIRE_THAT(skinning_matrix(sys, instance, i).columns[3].x, Catch::Matchers::WithinAbs(2.0f, 0.0001f));
    }

    device->release();
}

TEST_CASE("instances that do not fit in the skinning buffer get no skinning space", "[animation][memory]")
{
    MTL::Device *device = MTL::CreateSystemDefaultDevice();
    AnimationSystem sys(device);

    SkeletonDescription full_skeleton;
    full_skeleton.joint_count = Config::MAX_TOTAL_BONES;
    full_skeleton.parent_indices.assign(Config::MAX_TOTAL_BONES, NO_JOINT_PARENT);
    full_skeleton.rest_translations.assign(Config::MAX_TOTAL_BONES, simd_make_float3(0.0f, 0.0f, 0.0f));
    full_skeleton.rest_rotations.assign(Config::MAX_TOTAL_BONES, simd_quaternion(simd_make_float4(0.0f, 0.0f, 0.0f, 1.0f)));
    full_skeleton.rest_scales.assign(Config::MAX_TOTAL_BONES, simd_make_float3(1.0f, 1.0f, 1.0f));

    SkinBindingDescription full_binding;
    full_binding.inverse_bind_matrices.assign(Config::MAX_TOTAL_BONES, matrix_identity_float4x4);

    SkeletonHandle skeleton = sys.add_skeleton(full_skeleton);
    full_binding.skeleton = skeleton;
    SkinBindingHandle binding = sys.add_skin_binding(full_binding);

    AnimationInstanceHandle fits = sys.add_instance(skeleton, binding);
    AnimationInstanceHandle does_not_fit = sys.add_instance(skeleton, binding);
    sys.drain_input_buffers();

    for (uint8_t i = 0; i < Config::MAX_FRAMES_IN_FLIGHT; ++i)
    {
        sys.update(0.016f);
        sys.update_skinning_buffer(i);
    }

    sys.remove_instance(does_not_fit);
    sys.remove_instance(fits);
    sys.drain_input_buffers();

    AnimationInstanceHandle refit = sys.add_instance(skeleton, binding);
    sys.drain_input_buffers();

    REQUIRE(sys.get_skinning_buffer_offset(refit) == 0);

    device->release();
}

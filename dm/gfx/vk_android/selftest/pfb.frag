#version 450
// The texture pool reads' start-up check (vka_tex.c pfb_selftest): the store vka_spv_pool_fb puts before a pool read, written out by hand. Bit id & 31 of word id >> 5 of the
// bitmap at set 2 binding 0 (VKA_POOL_FB_SET, VKA_POOL_FB_BINDING) is set with an atomic OR when a load finds it clear, in a pixel shader as most of the game's pool reads are
layout(set = 2, binding = 0, std430) buffer Bitmap { uint w[]; } fb;
layout(push_constant) uniform P { uint id; } pc;
void main() {
    uint i = pc.id >> 5u, b = 1u << (pc.id & 31u);
    if ((fb.w[i] & b) == 0u) atomicOr(fb.w[i], b);
}

#version 450
// The texture pool reads' start-up check (vka_tex.c pfb_selftest): one triangle over the whole 1x1 render area, no inputs
void main() { vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }

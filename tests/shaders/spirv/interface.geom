#version 450
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) in vec4 color[];
layout(location = 1) in vec2 uv[];
layout(location = 0) out vec4 result;
void main() {
  for (int i = 0; i < 3; ++i) {
    gl_Position = gl_in[1].gl_Position * 2.0;
    result = color[i] * 3.0;
    result.xy += uv[2] * 4.0;
    EmitVertex();
  }
}

#version 450
layout(location = 2) in vec4 position;
layout(location = 3) in dvec3 wide;
layout(location = 0) out vec4 color;
void main() {
  gl_Position = position * 2.0;
  gl_Position.y = -position.y;
  gl_PointSize = float(gl_VertexIndex) * 3.0;
  color = vec4(float(wide.y) * 4.0, float(wide.z) * 5.0, 0, 1);
}

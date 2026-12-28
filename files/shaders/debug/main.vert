#include "lib/pushconstants.glsl"

// Lines, points and faces of the debugging views, see MWRender::DebugView
layout(location=0) in vec3 inVertex;
layout(location=1) in vec4 inColor;

layout(location=0) out vec4 color;

out gl_PerVertex{ vec4 gl_Position; float gl_PointSize; };

void main()
{
    color = inColor;
    gl_Position = pc.projection * (pc.modelview * vec4(inVertex, 1.0));
    gl_PointSize = 1.0;
}

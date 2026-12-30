// Some effects read the normals of the world. They are drawn into a second image then, see Pipeline::createNormalsState.
layout(constant_id=25) const bool writeNormals=false;

layout(location=1) out vec4 outNormal;

void writeNormal(vec3 viewNormal)
{
    if (writeNormals)
        outNormal = vec4(viewNormal * 0.5 + 0.5, 1.0);
}

// Keeps the scale of the node, area effects of spells need it
mat4 billboardModelView(mat4 m)
{
    mat4 modelView = m;
    modelView[0].xyz = vec3(length(m[0].xyz), 0.0, 0.0);
    if (true)//spherical)
    {
        modelView[1].xyz = vec3(0.0, length(m[1].xyz), 0.0);
    }
    modelView[2].xyz = vec3(0.0, 0.0, length(m[2].xyz));
    return modelView;
}

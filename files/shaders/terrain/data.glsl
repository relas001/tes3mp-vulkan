struct Batch
{
    vec2 origin;
    /*int*/ float numVerts;
    float vertexScale;
};

// Where the textures of a layer are: the number of the array texture and the layer in it
struct Layer
{
    int diffuseArray;
    int diffuseLayer;
    int normalArray; // -1 without a normal map
    int normalLayer;
    int parallax;
    int specular;
};

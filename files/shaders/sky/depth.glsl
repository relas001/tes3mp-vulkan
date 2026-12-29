// The sky is drawn after the ground and the solid objects, but it is behind everything. An empty pixel has the depth 0,
// so this is right in front of it.
const float skyDepth = 1e-30;

import RojoRHI;

// The root block: what the C++ side pushes with `pushRoot`. Main.cpp declares StarterRoot with the same members, in
// the same order, and the two must match byte for byte.
struct StarterRoot
{
    rojoRHI::Addr values;
    uint count;
    // Padding is explicit: a root is a multiple of 16 bytes, and main.cpp's StarterRoot has the same word.
    uint pad;
};

// One thread for each element; a group is 64 threads wide.
[shader("compute")]
[numthreads(64, 1, 1)]
void square(uint3 thread : SV_DispatchThreadID)
{
    // Reads the block bound by pushRoot. There are no binding slots: the shader reaches the buffer through the Addr.
    StarterRoot root = rojoRHI::root<StarterRoot>();
    if (thread.x >= root.count)
    {
        return;
    }
    rojoRHI::store<uint>(root.values, thread.x, thread.x * thread.x);
}

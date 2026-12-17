/* Which OpenCL a program gets, and that it works: prints the first GPU's platform and adds two arrays with a kernel.
 * opencl.dll is loaded the way a program without the Khronos loader loads it. No OpenCL headers: the few constants
 * are here. */
#include <windows.h>
#include <stdio.h>

typedef int cl_int;
typedef unsigned int cl_uint;
typedef unsigned long long cl_ulong;

static HMODULE cl;
#define F(ret, name, args) ret (WINAPI *name) args = (void *)GetProcAddress( cl, #name ); \
    if (!name) { printf( "clinfo: no " #name "\n" ); return 1; }
#define CHECK(what) do { if (err) { printf( "clinfo: " what " failed: %d\n", err ); return 1; } } while (0)

int main(void)
{
    static const char *source =
        "kernel void add(global const int *a, global const int *b, global int *c)\n"
        "{ size_t i = get_global_id(0); c[i] = a[i] + b[i]; }\n";
    int a[256], b[256], c[256] = {0}, i;
    void *platforms[8], *device = NULL, *platform = NULL, *context, *queue, *program, *kernel, *mem[3];
    char text[256];
    cl_uint n = 0;
    cl_int err;
    size_t size = 256;

    setvbuf( stdout, NULL, _IONBF, 0 );
    if (!(cl = LoadLibraryA( "opencl.dll" ))) { printf( "clinfo: no opencl.dll: %lu\n", GetLastError() ); return 1; }
    F( cl_int, clGetPlatformIDs, (cl_uint, void **, cl_uint *) )
    F( cl_int, clGetPlatformInfo, (void *, cl_uint, size_t, void *, size_t *) )
    F( cl_int, clGetDeviceIDs, (void *, cl_ulong, cl_uint, void **, cl_uint *) )
    F( cl_int, clGetDeviceInfo, (void *, cl_uint, size_t, void *, size_t *) )
    F( void *, clCreateContext, (const void *, cl_uint, void *const *, void *, void *, cl_int *) )
    F( void *, clCreateCommandQueue, (void *, void *, cl_ulong, cl_int *) )
    F( void *, clCreateProgramWithSource, (void *, cl_uint, const char **, const size_t *, cl_int *) )
    F( cl_int, clBuildProgram, (void *, cl_uint, void *const *, const char *, void *, void *) )
    F( void *, clCreateKernel, (void *, const char *, cl_int *) )
    F( void *, clCreateBuffer, (void *, cl_ulong, size_t, void *, cl_int *) )
    F( cl_int, clSetKernelArg, (void *, cl_uint, size_t, const void *) )
    F( cl_int, clEnqueueNDRangeKernel, (void *, void *, cl_uint, const size_t *, const size_t *, const size_t *, cl_uint, void *, void *) )
    F( cl_int, clEnqueueReadBuffer, (void *, void *, cl_uint, size_t, size_t, void *, cl_uint, void *, void *) )

    err = clGetPlatformIDs( 8, platforms, &n );
    CHECK( "clGetPlatformIDs" );
    for (i = 0; i < (int)n && !device; i++)
        if (!clGetDeviceIDs( platforms[i], 4 /* CL_DEVICE_TYPE_GPU */, 1, &device, NULL )) platform = platforms[i];
        else device = NULL;
    if (!device) { printf( "clinfo: no GPU in %u platforms\n", n ); return 1; }
    clGetPlatformInfo( platform, 0x0902 /* CL_PLATFORM_NAME */, sizeof(text), text, NULL );
    printf( "platform: %s\n", text );
    clGetPlatformInfo( platform, 0x0901 /* CL_PLATFORM_VERSION */, sizeof(text), text, NULL );
    printf( "version: %s\n", text );
    clGetDeviceInfo( device, 0x102b /* CL_DEVICE_NAME */, sizeof(text), text, NULL );
    printf( "device: %s\n", text );

    for (i = 0; i < 256; i++) { a[i] = i; b[i] = 1000 * i; }
    context = clCreateContext( NULL, 1, &device, NULL, NULL, &err ); CHECK( "clCreateContext" );
    queue = clCreateCommandQueue( context, device, 0, &err ); CHECK( "clCreateCommandQueue" );
    program = clCreateProgramWithSource( context, 1, &source, NULL, &err ); CHECK( "clCreateProgramWithSource" );
    err = clBuildProgram( program, 1, &device, "", NULL, NULL ); CHECK( "clBuildProgram" );
    kernel = clCreateKernel( program, "add", &err ); CHECK( "clCreateKernel" );
    mem[0] = clCreateBuffer( context, 0x24 /* read only, copied */, sizeof(a), a, &err ); CHECK( "clCreateBuffer" );
    mem[1] = clCreateBuffer( context, 0x24, sizeof(b), b, &err ); CHECK( "clCreateBuffer" );
    mem[2] = clCreateBuffer( context, 2 /* write only */, sizeof(c), NULL, &err ); CHECK( "clCreateBuffer" );
    for (i = 0; i < 3; i++) { err = clSetKernelArg( kernel, i, sizeof(mem[i]), &mem[i] ); CHECK( "clSetKernelArg" ); }
    err = clEnqueueNDRangeKernel( queue, kernel, 1, NULL, &size, NULL, 0, NULL, NULL ); CHECK( "clEnqueueNDRangeKernel" );
    err = clEnqueueReadBuffer( queue, mem[2], 1, 0, sizeof(c), c, 0, NULL, NULL ); CHECK( "clEnqueueReadBuffer" );
    for (i = 0; i < 256; i++)
        if (c[i] != 1001 * i) { printf( "clinfo: c[%d] is %d\n", i, c[i] ); return 1; }
    printf( "kernel: ok\n" );
    return 0;
}

// A block that puts a value on the x87 stack, writes to its own page and then stores the value.
// The write abandons the block and runs the instruction again; the value must survive that.
#include <windows.h>
#include <stdio.h>

static float in = 33.5f, out;
static unsigned char* page;

static unsigned char* put(unsigned char* p, const void* bytes, size_t size) {
  CopyMemory(p, bytes, size);
  return p + size;
}

#define PUT(...)                                 \
  do {                                           \
    const unsigned char bytes[] = {__VA_ARGS__}; \
    p = put(p, bytes, sizeof(bytes));            \
  } while (0)

// With a REX.W prefix in 64-bit code
#define PUT_WIDE(...)         \
  do {                        \
    if (sizeof(void*) == 8) { \
      PUT(0x48);              \
    }                         \
    PUT(__VA_ARGS__);         \
  } while (0)

// Each address goes through a register, so that the same bytes work in 32-bit and 64-bit code.
static unsigned char* load_address(unsigned char* p, const void* address) {
  if (sizeof(void*) == 8) {
    PUT(0x48);
  }
  PUT(0xb8); // mov eax/rax, address
  return put(p, &address, sizeof(address));
}

static int run(const char* name, int kind) {
  const float want = kind == 1 ? 34.5f : 33.5f;
  page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
  if (!page) {
    return 1;
  }
  unsigned char* p = page;
  if (kind == 4) {
    PUT(0x57); // push edi, before the fld: a push stores the stack
  }
  p = load_address(p, &in);
  PUT(0xd9, 0x00); // fld dword [eax]
  if (kind == 1) {
    PUT(0xd9, 0xe8, 0xde, 0xc1); // fld1; faddp
  }
  p = load_address(p, page + 2048);
  if (kind == 2) {
    PUT(0x57, 0x51); // push edi; push ecx
    if (sizeof(void*) == 8) {
      PUT(0x48);
    }
    PUT(0x89, 0xc7);             // mov edi, eax
    PUT(0xb9, 16, 0, 0, 0);      // mov ecx, 16
    PUT(0xf3, 0xaa, 0x59, 0x5f); // rep stosb; pop ecx; pop edi
  } else if (kind == 3) {
    // The stack is moved into the page. Without a marker at the pushf, the block starts again at an instruction before it.
    PUT_WIDE(0x89, 0xe2); // mov edx, esp
    PUT_WIDE(0x89, 0xc4); // mov esp, eax
    PUT(0x9c);            // pushf
    PUT_WIDE(0x89, 0xd4); // mov esp, edx
  } else if (kind == 4) {
    PUT_WIDE(0x89, 0xc7);        // mov edi, eax
    PUT(0x66, 0x0f, 0x76, 0xc9); // pcmpeqd xmm1, xmm1
    PUT(0x66, 0x0f, 0xf7, 0xc1); // maskmovdqu xmm0, xmm1
  } else {
    PUT(0xc6, 0x00, 0x42); // mov byte [eax], 0x42
  }
  p = load_address(p, &out);
  PUT(0xd9, 0x18); // fstp dword [eax]
  if (kind == 4) {
    PUT(0x5f); // pop edi
  }
  PUT(0xc3); // ret

  unsigned short status;
  out = -1.0f;
  __asm__ volatile("fninit");
  ((void (*)(void))page)();
  __asm__ volatile("fnstsw %0; fninit" : "=m"(status));
  VirtualFree(page, 0, MEM_RELEASE);

  const int top = (status >> 11) & 7;
  const int failed = out != want || top != 0;
  printf("%-15s want=%.1f got=%.1f top=%d %s\n", name, want, out, top, failed ? "FAILED" : "ok");
  fflush(stdout); // A later case can crash
  return failed;
}

int main(void) {
  return run("store", 0) + run("fld1, faddp", 1) + run("rep stosb", 2) + run("pushf", 3) + run("maskmovdqu", 4);
}

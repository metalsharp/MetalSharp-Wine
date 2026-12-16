/* archs: x86_64 */
/* datamap: maps DLLs as data, as programs do that check a file's signature or read its resources. The file then lies in
 * memory as it does on disk, where an address from its headers leads somewhere else than in the loaded DLL. Anything in
 * the process that takes the view for a loaded image reads the wrong places, and may crash.
 *   datamap [file...]   the files to map (default: every DLL in the system directory, and this program)
 * Prints "passed" or where it crashed; exits 0 on success. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static char current[MAX_PATH];

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep) {
  EXCEPTION_RECORD *rec = ep->ExceptionRecord;
  char module[MAX_PATH] = "?", text[2 * MAX_PATH + 100];
  HMODULE base = NULL;
  DWORD n;

  if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
  GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     rec->ExceptionAddress, &base);
  GetModuleFileNameA(base, module, sizeof(module));
  n = sprintf(text, "failed: access violation in %s+%#llx while %s was mapped as data\n", module,
              (unsigned long long)((char *)rec->ExceptionAddress - (char *)base), current);
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, &n, NULL);
  TerminateProcess(GetCurrentProcess(), 1);
  return EXCEPTION_CONTINUE_SEARCH;
}

static int map(const char *path) {
  HANDLE file, section = NULL;
  void *view = NULL;

  lstrcpynA(current, path, sizeof(current));
  file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
  if (file != INVALID_HANDLE_VALUE) section = CreateFileMappingA(file, NULL, PAGE_READONLY, 0, 0, NULL);
  if (section) view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0);
  if (view) UnmapViewOfFile(view);
  if (section) CloseHandle(section);
  if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  return view != NULL;
}

int main(int argc, char **argv) {
  char dir[MAX_PATH], path[2 * MAX_PATH];
  WIN32_FIND_DATAA data;
  HANDLE find;
  int count = 0;

  setvbuf(stdout, NULL, _IONBF, 0);
  AddVectoredExceptionHandler(1, handler);
  for (int i = 1; i < argc; i++) {
    if (map(argv[i])) count++;
    else printf("could not map %s (%lu)\n", argv[i], GetLastError());
  }
  if (argc < 2) {
    GetModuleFileNameA(NULL, path, sizeof(path));
    count += map(path);
    GetSystemDirectoryA(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\*.dll", dir);
    if ((find = FindFirstFileA(path, &data)) != INVALID_HANDLE_VALUE) {
      do {
        snprintf(path, sizeof(path), "%s\\%s", dir, data.cFileName);
        count += map(path);
      } while (FindNextFileA(find, &data));
      FindClose(find);
    }
  }
  printf(count ? "passed: %d files mapped\n" : "failed: no file could be mapped\n", count);
  return !count;
}

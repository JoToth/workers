#include <dlfcn.h>
#include <link.h>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    void* handle = dlopen("libWorkers.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::cerr << dlerror() << '\n';
        return 2;
    }
    link_map* map = nullptr;
    std::error_code ec;
    const bool matches = dlinfo(handle, RTLD_DI_LINKMAP, &map) == 0 && map && map->l_name &&
        std::filesystem::equivalent(map->l_name, argv[1], ec) && !ec;
    const int close_status = dlclose(handle);
    if (!matches) std::cerr << "dlopen resolved a different library\n";
    return matches && close_status == 0 ? 0 : 3;
}

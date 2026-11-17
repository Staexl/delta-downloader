#include "../src/delta.h"
#include <wchar.h>
int wmain(int argc, wchar_t **argv) {
    if (argc != 3 || !dd_init(argv[1])) return 1;
    DDSettings settings;
    dd_get_settings(&settings);
    wcsncpy(settings.download_dir, argv[2], DD_PATH_LEN - 1);
    settings.download_dir[DD_PATH_LEN - 1] = 0;
    dd_set_settings(&settings);
    dd_shutdown();
    return 0;
}

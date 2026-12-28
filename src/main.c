#include "lhiew/types.h"
#include "lhiew/cli.h"
#include "lhiew/config.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <stdio.h>

int main(int argc, char *argv[]) {
    if (cli_requested(argc, argv))
        return cli_main(argc, argv);
    viewerStartupOptions opts;
    char error[256] = {0};
    if (!config_parse_viewer_args(argc, argv, &opts, error, sizeof(error))) {
        fprintf(stderr, "lhiew: %s\n", error);
        return 2;
    }
    enable_raw_mode();
    size_t rows, cols;
    if (get_window_size(&rows, &cols) == -1)
        die_safely("getWindowSize");
    init_editor(rows, cols);
    if (!config_apply_startup(&opts, error, sizeof(error))) {
        fprintf(stderr, "lhiew: %s\n", error);
        return 2;
    }
    while (1) {
        editor_refresh_screen();
        editor_process_keypress();
    }
}

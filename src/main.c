#include "lhiew/types.h"
#include "lhiew/cli.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

int main(int argc, char *argv[]) {
    if (cli_requested(argc, argv))
        return cli_main(argc, argv);
    enable_raw_mode();
    size_t rows, cols;
    if (get_window_size(&rows, &cols) == -1)
        die_safely("getWindowSize");
    init_editor(rows, cols);
    if (argc >= 2) {
        open_file_to_view(argv[1]);
        switch_mode();
    }
    while (1) {
        editor_refresh_screen();
        editor_process_keypress();
    }
}

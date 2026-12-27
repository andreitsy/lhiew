#pragma once

/* Nonzero unless the arguments open the viewer: it needs a terminal and either
   no argument or an existing file. */
int cli_requested(int argc, char *argv[]);
/* Run one command and return the exit status: 0 on success, 1 when a search
   finds nothing, 2 on an error, which is reported on stderr. */
int cli_main(int argc, char *argv[]);

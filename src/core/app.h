/*
 * PSP Store - application lifecycle.
 */
#ifndef PSPSTORE_APP_H
#define PSPSTORE_APP_H

/* Initialise modules, run the main loop and shut down cleanly.
   argc/argv come from the PSP entry point; argv[0] is used to locate the
   Memory Stick directory the EBOOT was launched from. */
int app_run(int argc, char **argv);

#endif /* PSPSTORE_APP_H */
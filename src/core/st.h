/* Shared definitions for the portable core. */
#ifndef ST_H
#define ST_H

#include <stddef.h>
#include <stdint.h>

/* Error codes returned by core functions (0 = OK). */
enum {
    ST_OK = 0,
    ST_EIO = -1,       /* network or file error */
    ST_ECLOSED = -2,   /* the other side closed the connection */
    ST_ETIMEOUT = -3,  /* nothing arrived in time */
    ST_EPROTO = -4,    /* the other side sent something we can't accept */
    ST_ENOMEM = -5,
    ST_EPEER = -6,     /* the other side is not the device we expected */
    ST_ECONFIG = -7,   /* setup problem: folder not shared, etc. */
    ST_ECANCEL = -8    /* the user asked to stop */
};

/* Implemented by the app (Mac: stdout; 3DS: screen and log file). */
void st_log(const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

#endif

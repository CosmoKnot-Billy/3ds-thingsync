/* A tiny mDNS responder: answers "who is <name>.local?" on the LAN with
 * our IPv4 address, so people can open the web page as http://ThingSync.local
 * instead of typing an IP address. Answers A (and ANY) questions only. */
#ifndef ST_MDNS_H
#define ST_MDNS_H

#define MDNS_NAME "thingsync" /* -> ThingSync.local (names are case-insensitive) */

/* Opens the mDNS socket. 0 or -1 (then the name just doesn't work). */
int mdns_start(void);
/* Answers any waiting questions. ip: our current address ("" = none). */
void mdns_poll(const char *ip);
void mdns_stop(void);

/* Builds the answer for a query packet if it asks for our name (for
 * tests). Returns its length, or 0 if the packet isn't asking for us. */
int mdns_answer(const unsigned char *q, int qlen, const char *ip, unsigned char *out, int cap);

#endif

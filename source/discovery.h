/* discovery.h - UDP presence endpoint for Input Redirection Client 3DS. */
#ifndef IR_DISCOVERY_H
#define IR_DISCOVERY_H

#include <stdbool.h>

#define IR_DISCOVERY_PORT 4952
#define IR_DISCOVERY_REQUEST  "IR3DS_DISCOVER_V1"
#define IR_DISCOVERY_RESPONSE "IR3DS_CLIENT_V1"

/* Call after socInit(). Returns false if the discovery socket could not be opened. */
bool discovery_init(void);
/* Call regularly from the main loop. Replies to valid discovery datagrams. */
void discovery_update(void);
void discovery_exit(void);

#endif

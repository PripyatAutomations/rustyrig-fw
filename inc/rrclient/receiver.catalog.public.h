#ifndef RRCLIENT_RECEIVER_CATALOG_PUBLIC_H
#define RRCLIENT_RECEIVER_CATALOG_PUBLIC_H
#include <stdbool.h>
bool rrclient_public_catalog_request(bool force);
void rrclient_public_catalog_init(void);
void rrclient_public_catalog_shutdown(void);
#endif

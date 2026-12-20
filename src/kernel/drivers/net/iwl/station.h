#ifndef IWL_STATION_H
#define IWL_STATION_H
#include "radio.h"
#include "transport.h"

bool iwl_station_start(struct iwl_transport *, struct iwl_scan *, const struct iwl_nvm *);
bool iwl_rescan(void);
#endif

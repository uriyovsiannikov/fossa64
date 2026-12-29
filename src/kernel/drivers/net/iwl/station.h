#ifndef IWL_STATION_H
#define IWL_STATION_H
#include "radio.h"
#include "transport.h"

#define IWL_MCC_UPDATE 0x01c8
#define IWL_MCC_CHUB 0x00c9

bool iwl_station_start(struct iwl_transport *, struct iwl_scan *, const struct iwl_nvm *);
bool iwl_rescan(unsigned int *last_cmd);
bool iwl_mcc_event(bool joined);
bool iwl_refresh_mcc(void);
#endif

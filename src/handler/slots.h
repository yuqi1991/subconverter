#ifndef SLOTS_H_INCLUDED
#define SLOTS_H_INCLUDED

#include <string>

#include "server/webserver.h"

std::string getSlotContent(RESPONSE_CALLBACK_ARGS);
std::string listSlots(RESPONSE_CALLBACK_ARGS);
std::string upsertSlot(RESPONSE_CALLBACK_ARGS);
std::string deleteSlot(RESPONSE_CALLBACK_ARGS);

#endif // SLOTS_H_INCLUDED

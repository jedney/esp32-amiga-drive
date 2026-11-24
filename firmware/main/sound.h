// sound.h - hook for drive sounds. drive_log.cpp calls soundEvent() synchronously, from whichever
// task the drive operation happened in, the moment the event is posted. It produces no output
// yet; it must stay cheap and non-blocking, because it runs inside the USB protocol task.
#pragma once
#include <stdint.h>

#include "EventLog.h"

// type: what happened; a, b: the event's first two fields (see evlog::Type), e.g. Seek a=from
// b=to, Motor b=on, Head a=head, ReadFlux a=cyl b=head.
void soundEvent(evlog::Type type, int32_t a, int32_t b);

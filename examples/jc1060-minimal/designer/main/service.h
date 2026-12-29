#pragma once
#include "layout.h"

namespace Jc::Design {
bool begin();
void retain();
void release();
void panelDone();
void radio(bool online, int64_t now);
void completed();
bool frame(uint16_t* pixels);
unsigned brightness();
bool changed();
unsigned sleepSeconds();
int hit(int x, int y);
void navigate(int page);
char* requestBuffer();
const char* readback();
Result save(size_t bytes);
}  // namespace Jc::Design

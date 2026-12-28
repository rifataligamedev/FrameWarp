// Offline camera test: no Streamline 1.x hook installation here; the three sl1hook.cpp entry points the add-on calls.
#include <cstdint>
void sl1_poll() {}
bool sl1_process() { return false; }
void sl1_shutdown() {}

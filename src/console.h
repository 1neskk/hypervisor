#ifndef CONSOLE_H
#define CONSOLE_H

void console_lock(void);

void console_unlock(void);

// Releases every level this CPU holds, before it halts.
void console_release(void);

#endif // CONSOLE_H

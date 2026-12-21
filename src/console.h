#ifndef CONSOLE_H
#define CONSOLE_H

// Takes the lock for this CPU, or one more level of it.
void console_lock(void);

// Gives back one level; the last one releases the lock.
void console_unlock(void);

// Releases every level this CPU holds, before it halts.
void console_release(void);

#endif // CONSOLE_H

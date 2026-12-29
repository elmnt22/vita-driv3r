/* sem_post for the PS Vita: a changed version of the function of that name in pthread-embedded
 * (https://github.com/vitasdk/pthread-embedded, version 63e1cd91), after that project's own later fix (commit 808fe17c06).
 * Changed on 28 December 2026 for the Driv3r port by @tbgports. GNU Lesser General Public License 2.1, like the library;
 * full text: licenses/pthread-embedded-COPYING.LIB.txt. No warranty.
 *
 * The change: the kernel's semaphore is signalled only when somebody waits, not on every call. A signal nobody waited for
 * let a later waiter pass without a post, and a thread waiting on a condition could then sleep for ever.
 * The program links the library without its own sem_post.o and this file in its place. */
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <psp2/kernel/threadmgr.h>
struct sem_t_ { int value; pthread_mutex_t lock; SceUID sem; };   /* the library's own layout */
int sem_post(sem_t *sem) {
    struct sem_t_ *s = (struct sem_t_ *)*sem;
    int e = EINVAL;
    if (s && !(e = pthread_mutex_lock(&s->lock))) {
        if (s->value >= 32767) e = ERANGE;
        else if (s->value++ < 0) sceKernelSignalSema(s->sem, 1);
        pthread_mutex_unlock(&s->lock);
    }
    if (e) { errno = e; return -1; }
    return 0;
}
